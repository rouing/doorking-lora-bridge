# DoorKing RS-232 USB Bridge Wire Protocol (`docs/PROTOCOL.md`)

This document specifies the device-side WebSocket wire contract (**DC-1 through DC-21** and **DC-27**) between the ESP32-P4 bridge firmware (`p4-eth` and `p4-wifi6`) and the DoorKing server (`/api/bridge/v1`).

---

## 1. Endpoint, TLS, and Identity (`DC-1` – `DC-4`)

### `DC-1` — Endpoint and URL Validation (`UD-F8 = C`, `UD-F12`, `UD-F13`)
- **URL format:** `wss://<host>[:443]/api/bridge/v1` over port `443` using an HTTP/1.1 WebSocket upgrade with Mbed TLS CA-bundle verification enabled.
- **No compiled-in host allow-list (`UD-F12`):** `<host>` may be any valid ASCII hostname (`1..253` characters of `[A-Za-z0-9.-]`, no leading/trailing dot or hyphen).
- **Strict parser (`dks_url_parse_wss`):**
  - Scheme must be `wss://` (case-insensitive). `ws://` and `https://` are rejected.
  - Port must be omitted or explicitly `:443`. Any other port (such as `:8443`) is rejected.
  - Path must be `/api/bridge/v1` (exact case-sensitive match; no trailing slash, query string `?`, fragment `#`, userinfo `@`, whitespace, or control characters).
- **Default build URL (`UD-F13`):** `CONFIG_DKS_DEFAULT_SERVER_URL` is `""` in tracked files. When empty, a fresh or reset bridge does not dial until `serverUrl` is configured locally. Console `reset-settings` (`CC-14`) restores `serverUrl` to `CONFIG_DKS_DEFAULT_SERVER_URL`.

### `DC-2` — Device Identity Key (`UD-F9`, `UD-F23`)
Each bridge authenticates with an ECDSA P-256 key pair via PSA Crypto on ESP-IDF v6.1.1. The public key travels on the wire as a base64-encoded 91-byte SubjectPublicKeyInfo (SPKI) DER structure. At boot, firmware inspects eFuse (`esp_efuse_find_purpose(ESP_EFUSE_KEY_PURPOSE_ECDSA_KEY_P256, &blk)`) to select the key source:
- **Locked production (`keySource: "ecdsa_efuse"`):** Hardware-sealed P-256 private key in `BLOCK_KEY5` (`ESP_EFUSE_KEY_PURPOSE_ECDSA_KEY_P256`), used via the ESP32-P4 hardware ECDSA peripheral (`PSA_KEY_LIFETIME_ESP_ECDSA_VOLATILE`). The 65-byte uncompressed SEC1 public key is exported via `psa_export_public_key` (`SOC_ECDSA_SUPPORT_EXPORT_PUBKEY == 1`) and wrapped into 91-byte SPKI DER. The private key cannot be read by software and survives `reset-settings` and `factory-reset`.
- **Unlocked bench (`keySource: "nvs_sw"`):** When no `ECDSA_KEY_P256` eFuse block is present, firmware generates a P-256 key pair from the hardware RNG and stores the 32-byte private scalar in NVS namespace `bridge_id` (0 eFuses burned). The key survives `reset-settings` and is replaced only on `factory-reset`, NVS erase, or key corruption.
- **NVS encryption dispatch:** Locked production units with Flash Encryption enabled initialize NVS via the encrypted `nvs_keys` partition (`nvs_flash_secure_init()`), while unlocked bench units use plain `nvs_flash_init_partition("nvs")`.

### `DC-3` — Device ID (`deviceId`)
- `deviceId` is the first 8 bytes of ` SHA-256(SPKI_DER) `, encoded as 16 lowercase hexadecimal characters (`^[0-9a-f]{16}$`).
- Printed on the dedicated USB-C UART0 console (`GPIO37/38`) at boot as `Bridge ID: xxxx-xxxx-xxxx-xxxx`.
- The mDNS instance name and (on `p4-wifi6`) BLE advertising name are `DKS-Bridge-<last 4 hex chars, uppercase>`.

### `DC-4` — Upgrade Headers and HTTP Refusal Back-Off
Every WebSocket upgrade request includes:
```http
Authorization: DKS-Bridge <deviceId>\r\n
User-Agent: dks-bridge/<version>
```
`dks_proto_build_auth_header` terminates the `Authorization` header line with `\r\n` because ESP-IDF's `transport_ws.c` copies custom headers verbatim and appends only the closing blank line.

When an upgrade attempt fails before `101 Switching Protocols`, the bridge waits before reconnecting:

| HTTP Status / Failure | Reconnect Back-Off | Persisted Across Software Restart (`AD-23`) |
|---|---|---|
| `400 Bad Request` | `5 min` (`300 s`) | No |
| `403 Forbidden`, `404 Not Found` | `30 min` (`1,800 s`) | Yes (`>= 30 min`, bound to `serverUrl`) |
| `3xx` (any HTTP redirect) | `30 min` (`1,800 s`) | Yes (`>= 30 min`, bound to `serverUrl`) |
| `429 Too Many Requests`, `503 Service Unavailable` | `60 s` | No |
| Any other HTTP status or network/TLS failure | Exponential `1 s -> 60 s` with jitter | No |

Waits of 30 minutes or longer are saved in `RTC_NOINIT_ATTR` for the current `serverUrl` and cleared on power-on reset, `reset-settings`, or `factory-reset`.

---

## 2. Handshake, Authentication, and Metadata (`DC-5` – `DC-9`, `DC-15`, `DC-20`, `DC-27`)

### `DC-5` — Challenge / Auth Proof and Connection Guard (`conn_guard.c`)
1. **Server `challenge`:** Immediately after upgrading to WebSocket (`101 Switching Protocols`), the server sends:
   ```json
   {"type":"challenge","v":1,"nonce":"<43-char base64url>","serverTime":"2026-12-14T18:30:00Z"}
   ```
2. **Device `auth`:** Within `10 s`, the bridge responds with:
   ```json
   {
     "type": "auth",
     "v": 1,
     "deviceId": "0123456789abcdef",
     "publicKey": "<base64 of 91-byte SPKI DER>",
     "signature": "<base64 of ASN.1 DER ECDSA-SHA256 signature>"
   }
   ```
3. **Signed text (`dks_url_signed_host`):** The device signs the UTF-8 byte sequence:
   ```text
   dks-bridge-auth-v1\n<host>\n<deviceId>\n<nonce>
   ```
    using ECDSA-P256 with SHA-256 (`PSA_ALG_ECDSA(PSA_ALG_SHA_256)`), converting the 64-byte `(r || s)` PSA output to canonical ASN.1 DER before base64 encoding. `<host>` is the lowercase hostname extracted from `serverUrl` with no `:443` port and no trailing dot (for example, `bridge.example.test`).
4. **Strict ordering (`conn_guard.c`):**
   - The bridge answers only the **first** `challenge` on a connection; a second `challenge` is rejected and closes the connection.
   - The bridge ignores any `welcome` received before `auth` has been sent on that connection.
   - The bridge sends **no** other frames (`hello`, `status`, `error`, or binary data) before receiving a valid `welcome`.
   - `serverTime` from `challenge` is applied only **after** `welcome` is accepted.

### `DC-6` & `DC-27` — `welcome`, `hello`, `state`, and Hardware Metadata
1. **Server `welcome` and `state`:**
   ```json
   {"type":"welcome","v":1,"state":"pending","pingSec":30}
   ```
   `state` is `"pending"`, `"unassigned"`, or `"assigned"`. Later state transitions arrive as `{"type":"state","state":"unassigned"|"assigned"}`.
2. **Device `hello` (sent once per connection after `welcome`):**
   ```json
   {
     "type": "hello",
     "protocol": 1,
     "firmware": "1.2.0",
     "board": "waveshare-esp32-p4-poe-eth",
     "boardVariant": "p4-eth",
     "chipRev": "3.1",
     "keySource": "nvs_sw",
     "link": "ethernet",
     "serialReady": true,
     "serialBaud": 19200,
     "claimCodeHash": "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08",
     "features": []
   }
   ```
   *(Wave F10 adds `"linked": <bool>` and `"localUserGen": <uint32>` per `DC-26`.)*

| `hello` Field | Type / Values | Rule (`DC-6`, `DC-27`) |
|---|---|---|
| `protocol` | `1` | Wire protocol version |
| `firmware` | `string` (`<= 64` printable ASCII) | Firmware version from `version.txt` |
| `board` | `"waveshare-esp32-p4-poe-eth"` \| `"waveshare-esp32-p4-nano-wifi6-db"` | Hardware board identifier |
| `boardVariant` | `"p4-eth"` \| `"p4-wifi6"` | Compiled target variant; checked before network OTA (`RC-26`) |
| `chipRev` | `string` (e.g. `"3.0"`, `"3.1"`) | ESP32-P4 wafer revision `<major>.<minor>` from `esp_chip_info()` |
| `keySource` | `"ecdsa_efuse"` \| `"nvs_sw"` | Active P-256 identity key backing store (`DC-2`) |
| `link` | `"ethernet"` \| `"wifi"` | Active uplink (`"ethernet"` always on `p4-eth`) |
| `serialReady` | `boolean` | `true` when the USB LoRa stick (`1A86:55D3`) is enumerated and open |
| `serialBaud` | `19200` | Fixed RS-232 / USB serial baud rate (`DC-18`, `UD-F4 = A`) |
| `claimCodeHash` | 64-char lowercase hex (optional) | Included **only while `linked == 0`** (`DC-15`); omitted when `linked == 1` |
| `features` | `string[]` | Active capability flags compiled and wired on this unit |

**Dynamic `features` flags (`DC-6`, `DC-27`):**
- `"wifi"`, `"ble"`: included only when `CONFIG_DKS_ENABLE_WIRELESS=y` (`p4-wifi6`); omitted on `p4-eth`.
- `"hw_ecdsa"`: included only when `keySource == "ecdsa_efuse"`.
- `"identify_led"`: included only when `CONFIG_DKS_EXT_LED_GPIO >= 0`.
- `"boot_button"`: included only when `CONFIG_DKS_EXT_BTN_GPIO >= 0`.
- Added in subsequent waves: `"local_setup_page"` (Wave F3), `"admin"` (Wave F6), `"radio_at"` (when `CONFIG_DKS_RADIO_PROFILE_VERIFIED=y`), `"local_auth"` (Wave F10), `"console_auth"` (Wave F11), `"ota"` (Wave F12), and `"stick_update"` (conditional Wave F9).

**OTA Variant Safety (`DC-27`, `RC-26`, Wave F12):** Release manifests and `ota_start` commands carry `"boardVariant": "p4-eth" | "p4-wifi6"`. A bridge rejects any mismatched variant with `ota_variant_mismatch` before starting an HTTPS download or erasing flash.

### `DC-7` — WebSocket Close Codes and Back-Off
`esp_websocket_client` 1.8.0 runs with `propagate_control_frames = true`. Because the client fires the `CLOSE` frame event before populating `close_status_code`, firmware reads the 16-bit big-endian close code directly from the first 2 bytes of the `CLOSE` frame payload:

| Close Code | Meaning | Reconnect Back-Off | Side Effects / Persistence |
|---|---|---|---|
| `1000` | Normal closure | `1 s` | — |
| `1001`, `1012` | Going away / service restart | `2–10 s` (jittered) | — |
| `1008`, `1009`, `1013` | Policy violation / message too big / try again later | `60 s` | — |
| `4001` | Authentication failed | `5 min` (`300 s`) | — |
| `4002` | Protocol / schema error | `30 s` | — |
| `4003` | Device revoked | `1 h` (`3,600 s`) | Persisted in `RTC_NOINIT_ATTR` across software restarts (`AD-23`) |
| `4004` | Claim code lockout / unlinked close | `5 min` (`300 s`) | Regenerates the `RTC_NOINIT_ATTR` Local Claim Code (`DC-15`, `UD-F27 = B`) |
| `4009` | Superseded by newer connection | `60 s` | — |
| Any other code | Unexpected close | Exponential `1 s -> 60 s` with jitter | — |

### `DC-8` — Single Connection per Identity
The server maintains at most one active connection per `deviceId`, closing any superseded socket with `4009`. The bridge replies to WebSocket `PING` frames automatically.

### `DC-9` — Keepalive
The bridge sends a WebSocket `PING` every `20 s` and disconnects if no traffic arrives within `max(60, 2 * pingSec)` seconds.

### `DC-15` — Local Claim Code (`UD-F22`, `UD-F27 = B`)
Because `GPIO35` (`BOOT`) is shared with Ethernet RMII `TXD1` on both Waveshare ESP32-P4 boards, first-time proof of local possession uses a Local Claim Code instead of a mandatory physical button:
1. **Format and entropy:** 40 bits (5 bytes from `esp_fill_random`) encoded as 8 Crockford Base32 characters (`0123456789ABCDEFGHJKMNPQRSTVWXYZ`, excluding `I`, `L`, `O`, `U`) in canonical uppercase hyphenated form: `XXXX-XXXX` (9 ASCII bytes).
2. **`RTC_NOINIT_ATTR` persistence (`UD-F27 = B`):** While `linked == 0`, the claim code is stored in `RTC_NOINIT_ATTR` memory with a magic value and CRC-32 so it survives software restarts (including the 1.2 s restart after `configure` and the 15-minute offline recovery restart). It is regenerated on power-on reset, `reset-settings`, `factory-reset`, or when the server closes the pending socket with `4004` after 5 failed claim attempts. It is never written to flash/NVS and never logged to `log_ring`.
3. **Local disclosure (`UD-F27 = B`):** While `linked == 0`, `Claim Code: XXXX-XXXX` is printed to USB-C UART0 at boot and on `claim-code`, included in unlinked LAN HTTP and UART0 `info` replies (`PC-5`), and shown on the embedded `GET /` setup page (`PC-21`). **BLE `info` always omits `claimCode`** so the code cannot be read over the air by an unauthenticated bystander.
4. **Wire hash (`claimCodeHash`):** The plaintext claim code never crosses the server WebSocket. While `linked == 0`, `hello` (`DC-6`, `DC-27`) sends only the 64-character lowercase hex digest:
   ```text
   claimCodeHash = sha256("dks-claim-v1\n" + deviceId + "\n" + claimCode)
   ```
   where `deviceId` is the 16 lowercase hex characters and `claimCode` is the 9-byte canonical `XXXX-XXXX` string (with hyphen). When `linked == 1`, `claimCodeHash` is omitted from `hello`.
5. **Zeroization on link:** When `linked` transitions `0 -> 1` (Wave F10 `local_user_set`), firmware immediately wipes the claim code and invalidates the `RTC_NOINIT_ATTR` record (`dks_claim_code_zeroize()`).
6. **Optional external button (`CONFIG_DKS_EXT_BTN_GPIO >= 0`, default `-1`):** If an installer wires an external button on a valid header GPIO, `hello.features` includes `"boot_button"`, a short press wakes reconnect back-off (`s_kick_sem`), and the bridge sends `{"type":"button","press":"short"}` after `welcome` (retaining 120 s button-claim compatibility). When `-1`, `button` is never sent.

### `DC-20` — Handshake and Coalesced `101` + Frame Delivery
ESP-IDF v6.1.1's `transport_ws.c` (`:782-790`) delivers WebSocket payload bytes that arrive in the same TLS record as the HTTP `101 Switching Protocols` headers and rejects duplicate `Sec-WebSocket-Accept` headers (`:328-334`). The server still writes `challenge` in a separate write after `101`, and both the upgrade request and `101` response headers must fit within `CONFIG_WS_BUFFER_SIZE` (`1,024` bytes).

---

## 3. Framing, Sessions, Flow Control, and Pacing (`DC-10` – `DC-12`)

### `DC-10` — Frame Types and Size Limits (`UD-F8 = C`)
- **Binary frames:** Carry raw Series 30 RS-232 serial bytes in both directions.
  - Device -> server: at most `1,024` bytes per binary frame, flushed within `20 ms`. Nagle stays enabled on `esp_websocket_client` 1.8.0's internal transport (`UD-F8 = C`).
  - Server -> device: at most `1,024` bytes per binary frame.
- **Text frames:** UTF-8 JSON up to `4,096` bytes. Messages with unknown `type` values are ignored.

### `DC-11` — Sessions, Integer IDs, Open Order, and Close Drain
- **Integer session IDs:** `id` is a JSON integer (`1..2147483647` from the server; held as `uint32_t` in firmware, where `0`, negative numbers, floats, strings, and values `>= 2^32` are rejected and logged once per connection).
- **Opening a session (`{"type":"session","state":"open","id":<int>}`):**
  The bridge executes these steps in strict order (`session_seq.c`):
  1. Acquire the `SESSION` serial owner token;
  2. Discard all buffered bytes in both directions (TX ring buffer and USB serial RX);
  3. Queue `{"type":"session_ack","id":<int>,"state":"open"}`;
  4. Begin forwarding serial bytes between the WebSocket and the USB LoRa stick.
  `session_ack` is never sent before step 2 has completed.
- **Busy refusal (`state: "busy"`):** If the serial port cannot be acquired (for example, during a Radio Command Transaction in Wave F5), the bridge does not open a session and replies:
  ```json
  {"type":"session_ack","id":42,"state":"busy","reason":"radio_command"}
  ```
  Supported `reason` values from Wave F5 are `"radio_command"`, `"radio_update_mode"`, and `"restarting"` (plus `"stick_update"`, `"stick_replug_needed"`, and `"radio_unconfirmed"` reserved for conditional Wave F9).
- **Closing a session and 4,000 ms drain bound (`{"type":"session","state":"closed","id":<int>}`, `close_drain.c`):**
  - The bridge writes already-received server bytes to USB serial, discards incoming serial bytes, releases `SESSION`, and replies `{"type":"session_ack","id":<int>,"state":"closed"}`.
  - **Bounded drain:** Drain takes at most `4,000 ms` from receipt of `closed` and aborts immediately on the first USB serial write timeout after `closed`. Any remaining unwritten bytes are discarded, added to `dropped`, reported as `{"type":"error","code":"serial_write_timeout"}`, and followed immediately by `session_ack` `closed`.
- **Disconnect cleanup:** On WebSocket disconnect, the TX ring buffer is cleared immediately and `SESSION` is released (without interrupting a local console RCT). Any session terminated by disconnect, close-drain truncation, or write timeout blocks new RCTs for `60 s`. Outside an active session, incoming USB serial bytes are discarded and counted.

### `DC-12` — Credits and Unified Outgoing Text Pacer (`UD-F7 = B`)
- **Credit messages (`credit_pacer.c`):**
  ```json
  {"type":"credit","id":42,"written":1024}
  ```
  - `written` is the cumulative `uint32` count of bytes written to USB serial during session `id` (wrapping modulo `2^32`).
  - While unwritten bytes remain in the session buffer, a credit is scheduled every `200 ms` on an exact deadline timer.
  - When unwritten bytes reach `0`, a credit is emitted immediately if at least `100 ms` have elapsed since the previous credit, or at `last_credit_ms + 100 ms` otherwise.
  - The bridge buffers at least `16,384` unwritten bytes.
- **Unified outgoing text pacer (`text_pacer.c`, `UD-F7 = B`):**
  - Every device-to-server text frame passes through a single token-bucket pacer at **8 messages/s, burst 16** (staying within the server's 10/s, burst 20 limit).
  - Queued text messages drain in strict priority order:
    1. **Tier 1 (Control):** `auth`, `hello`, `session_ack`
    2. **Tier 2 (Flow control):** `credit` (coalesced in place so only the newest `id` and cumulative `written` count are sent)
    3. **Tier 3 (Admin replies):** `admin_result`
    4. **Tier 4 (Telemetry & events):** `error`, `status`, `console_auth_start`, `console_gate_assign`, `ota_progress`, `ota_result`, and optional `button`

---

## 4. Telemetry, Errors, Serial Rules, Clock, and Remote Admin (`DC-13`, `DC-14`, `DC-16` – `DC-19`, `DC-21`)

### `DC-13` — Status and `RTC_NOINIT_ATTR` Radio State (`UD-F4 = A`, `UD-F6 = B`)
Sent every `60 s` and on state changes, throttled to at most once every `10 s` (except the immediate status after `usb_disconnected` in `DC-14`):
```json
{
  "type": "status",
  "serialReady": true,
  "link": "ethernet",
  "uptimeS": 3600,
  "rxBytes": 18432,
  "txBytes": 9216,
  "dropped": 0,
  "serialBaud": 19200,
  "radio": "ok"
}
```
- `wifiRssi` (integer dBm) is included only on `p4-wifi6` when Wi-Fi is the active link, and omitted on `p4-eth` or when Wi-Fi is inactive.
- `serialBaud` is always `19200`.
- *(Wave F10 adds `"linked": <bool>` and `"localUserGen": <uint32>` per `DC-26`.)*
- **`radio` state (`radio_state.c`, `UD-F6 = B`):**
  - `"ok"`: The LoRa stick is expected to be in transparent stream mode at 19200 8N1.
  - `"busy"`: A Radio Command Transaction (RCT) currently holds the serial port.
  - `"unknown"`: The stick's mode cannot be guaranteed (after an RCT with unconfirmed entry/exit or silence, after forwarding `+++\r\n` inside a session, or after receiving `3F 3E` update-mode bytes). `"unknown"` is informational and does not block board sessions.
  - Reserved for conditional Wave F9: `"updating"` and `"replug_needed"`.
  - **Boot persistence (`UD-F6 = B`):** Stored in `RTC_NOINIT_ATTR` with magic and CRC-32 alongside `rct_in_progress`. Cleared to `"ok"` on power-on reset; restored across software resets, or set to `"unknown"` if the CRC is invalid or `rct_in_progress` was set during the reset.

### `DC-14` — Error and Data-Loss Reporting
```json
{"type":"error","code":"overflow"}
```
Valid `code` values: `"overflow"`, `"serial_unavailable"`, `"serial_write_timeout"`, `"usb_disconnected"`, `"radio_command_mode"`.
- Rate-limited to at most 1 message per second per `code`.
- **Zero silent byte drops:** Failed WebSocket binary sends, USB receive ring overflows, and server binary frames received outside an open session all increment `dropped` and emit `overflow`.
- **`usb_disconnected` latch:** Sent once per physical USB unplug. If the stick is unplugged while the WebSocket is not connected, the event is latched and sent immediately after the next `welcome`, followed at once by a `status` frame (bypassing the 10 s `status` throttle).
- **`radio_command_mode`:** Emitted only when `trigger_scan.c` detects the 5-byte sequence `+++\r\n` (`2B 2B 2B 0D 0A`) forwarded to the stick during an open session (including across chunk boundaries or timed-out writes; scanner state resets only on reconnect or USB unplug). Also transitions `radio` to `"unknown"`. Local RCT busy conditions never emit `radio_command_mode`; they report `serial_unavailable` or `session_ack` `busy`.

### `DC-16` — Identify (`UD-F22`)
- Server -> device: `{"type":"identify","seconds":1..60}`.
- Logs an identify notice on USB-C UART0, sets `identifying: true` for `seconds` in local `info` (`PC-5`) and `GET /` (`PC-21`), and blinks the optional external LED only when `CONFIG_DKS_EXT_LED_GPIO >= 0` (`"identify_led"` in `hello.features`).

### `DC-17` — What the Device Writes to the Stick (`UD-B7 = A`)
The bridge never parses Series 30 protocol bytes and never writes to the USB stick unprompted. It writes only:
1. Bytes received from the server in binary frames while holding `SESSION`;
2. Inside an explicit Radio Command Transaction (Wave F5): `+++\r\n` after the quiet-line check, grammar-checked AT commands only after the stick's entry reply is confirmed as the sole data since `+++\r\n`, and `AT+EXIT\r\n` once (never after a silent step);
3. *(Reserved for conditional Wave F9)* Verified stick firmware image blocks while holding `STICK` after receiving the exact ready sequence `3F 3E 01 0A`.

If `+++\r\n` is forwarded during a board session, the bridge reports `radio_command_mode` (`DC-14`) and never sends `AT+EXIT\r\n` on its own (`UD-B7 = A`).

### `DC-18` — Serial Host Rules (`UD-F4 = A`, `UD-F20`)
- Hosted on the ESP32-P4 **USB 2.0 High-Speed OTG** port (`4-pin MX1.25` on `p4-eth`, `Type-A` female port on `p4-wifi6`), completely separate from the dedicated USB-C CH343P UART0 console (`GPIO37/38`).
- Opens only USB VID:PID `CONFIG_DKS_USB_VID`:`CONFIG_DKS_USB_PID` (default `1A86:55D3`). Other USB devices are logged and ignored.
- **Fixed 19200 8N1 (`UD-F4 = A`):** Serial line coding is fixed at `19200` baud, 8 data bits, no parity, 1 stop bit (`8N1`). All 9600-baud and dynamic baud-change commands/settings are removed. Both `hello` and `status` report `"serialBaud": 19200`.

### `DC-19` — Certificate Clock Floor (`UD-B12 = C`, Wave F7)
- The bridge does not block on SNTP before connecting.
- TLS verification checks certificate expiration (`notAfter`) and ignores `notBefore` ("not yet valid").
- Starting in Wave F7 (`clock_floor.c`), the system clock initializes at boot to `max(build_epoch, saved_floor)`. After `welcome`, `serverTime` advances the clock by at most 7 days per 24 hours of uptime, never past the day before the verified server certificate's `notAfter` date, and writes the floor to NVS at most once per 24 hours. Console `reset-settings` (`CC-14`) and `factory-reset` clear the saved floor.

### `DC-21` — Remote Administration (**Wave F6 — remote admin**)
- **Status in Wave F2:** Reserved (`"admin"` is not yet advertised in `hello.features`).
- **Wave F6 — remote admin:** Adds server-to-device `{"type":"admin","id":"<id>","op":"<op>",...}` requests and device-to-server `{"type":"admin_result","id":"<id>","ok":<bool>,...}` responses (Section 3.9 of the implementation plan), paced through `text_pacer.c` at priority tier 3 (`DC-12`) and advertised via `"admin"` in `hello.features` (`DC-6`). Extended in Wave F10 (`local_auth_grant`, `local_user_set`, `DC-23`) and Wave F12 (`ota_start`, `ota_status`, `ota_abort`, `DC-25`, `RC-26`).
