# DoorKing RS-232 USB Bridge Wire Protocol (`docs/PROTOCOL.md`)

This document specifies the device-side WebSocket wire contract (**DC-1 through DC-21** and **DC-27**) between the ESP32-P4 bridge firmware (`p4-eth` and `p4-wifi6`) and the DoorKing server (`/api/bridge/v1`), as well as the local **Provisioning Contract (PC-1 through PC-15 and PC-21)**.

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
     "firmware": "1.3.0",
     "board": "waveshare-esp32-p4-poe-eth",
     "boardVariant": "p4-eth",
     "chipRev": "3.1",
     "keySource": "nvs_sw",
     "link": "ethernet",
     "serialReady": true,
     "serialBaud": 19200,
     "claimCodeHash": "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08",
     "features": ["local_setup_page"]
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
- `"local_setup_page"`: included on all builds from Wave F3 (`GET /` embedded setup page, `PC-21`).
- `"wifi"`, `"ble"`: included only when `CONFIG_DKS_ENABLE_WIRELESS=y` (`p4-wifi6`); omitted on `p4-eth`.
- `"hw_ecdsa"`: included only when `keySource == "ecdsa_efuse"`.
- `"identify_led"`: included only when `CONFIG_DKS_EXT_LED_GPIO >= 0`.
- `"boot_button"`: included only when `CONFIG_DKS_EXT_BTN_GPIO >= 0`.
- Added in subsequent waves: `"admin"` (Wave F6), `"radio_at"` (when `CONFIG_DKS_RADIO_PROFILE_VERIFIED=y`), `"local_auth"` (Wave F10), `"console_auth"` (Wave F11), `"ota"` (Wave F12), and `"stick_update"` (conditional Wave F9).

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
- **Status in Wave F3:** Reserved (`"admin"` is not yet advertised in `hello.features`).
- **Wave F6 — remote admin:** Adds server-to-device `{"type":"admin","id":"<id>","op":"<op>",...}` requests and device-to-server `{"type":"admin_result","id":"<id>","ok":<bool>,...}` responses (Section 3.9 of the implementation plan), paced through `text_pacer.c` at priority tier 3 (`DC-12`) and advertised via `"admin"` in `hello.features` (`DC-6`). Extended in Wave F10 (`local_auth_grant`, `local_user_set`, `DC-23`) and Wave F12 (`ota_start`, `ota_status`, `ota_abort`, `DC-25`, `RC-26`).

---

## 5. Provisioning Contract (`PC-1` – `PC-15`, `PC-21`)

### `PC-1` — Provisioning Carriers (`UD-F5`, `UD-F14` – `UD-F16`, `UD-F20` – `UD-F22`, `UD-F24`)
All local provisioning carriers share one JSON operation contract (`info`, `identify`, `configure`):
- **LAN HTTP (port `80`, both `p4-eth` and `p4-wifi6`):** Serves the minimal embedded local setup page at `GET /` (`PC-21`), `GET /api/prov/info`, and unlinked `POST /api/prov/cmd` (no button press required, `UD-F5`). Once `linked == 1` (Wave F10), local HTTP writes require an authenticated Protocomm Security 2 session over `POST /api/prov/sec2/session` and `POST /api/prov/sec2/cmd` (`PC-16`, `PC-17`, `PC-20`).
- **Dedicated USB-C CH343P UART0 (`GPIO37/38`, both `p4-eth` and `p4-wifi6`):** Accepts NDJSON lines (`{...}`) inside the console at `115200 8N1` with no provisioning window and no local sign-in required (`CC-4`; physical access grants full local access, `UD-F12`). Supports both interactive human console use and browser **Web Serial** provisioning in `web-ui/` (`UD-F24`).
- **BLE (`p4-wifi6` / `CONFIG_DKS_ENABLE_WIRELESS=y` ONLY; compiled out completely on `p4-eth`):** Always on and open for first-time setup before first link (`linked == 0`). Once `linked == 1` (Wave F10), BLE is off while connected to the server and starts automatically after `600 s` offline, on console `ble start` (`CC-13`), or on an optional external button offline short press (`CONFIG_DKS_EXT_BTN_GPIO >= 0`), requiring Protocomm Security 2 (`PC-18`, `PC-19`).

The **USB 2.0 High-Speed OTG** port (`4-pin MX1.25` on `p4-eth`, `Type-A` on `p4-wifi6`) is dedicated exclusively to hosting the `1A86:55D3` CH343 LoRa stick and never runs serial provisioning.

### `PC-2` — BLE GATT & Link Security (`p4-wifi6` / `CONFIG_DKS_ENABLE_WIRELESS=y` ONLY)
- **Compiled out on `p4-eth`:** `prov_ble.c` is excluded from the build when `CONFIG_DKS_ENABLE_WIRELESS` is not set.
- **NimBLE over Hosted VHCI (`p4-wifi6`):** NimBLE runs host-only (`CONFIG_BT_CONTROLLER_DISABLED=y`, `CONFIG_ESP_HOSTED_HOST_FEAT_BT=y`, `# CONFIG_BT_NIMBLE_TRANSPORT_UART is not set`) over `espressif/esp_hosted` 3.1.0 VHCI (`esp_hosted_bt_host_stack_setup()`, or `esp_hosted_connect_to_slave()` followed by `esp_hosted_bt_controller_init()` / `esp_hosted_bt_controller_enable()`) to the onboard `ESP32-C5-MINI-1U` over 4-bit SDIO slot 1.
- **Advertising name:** `DKS-Bridge-XXXX` (last 4 uppercase hex characters of `deviceId`).
- **GATT Service UUID:** `d9a40000-7b3c-4f2e-9a1d-6c8e5f102b00`.
- **Info Characteristic (`d9a40001-7b3c-4f2e-9a1d-6c8e5f102b00`, Read):**
  - Returns the `info` JSON object (`PC-5`), excluding `claimCode` (`UD-F27 = B`).
  - Built once per BLE connection and cached (`gatt_info_access_cb`) so ATT Read Blob requests at small MTUs cannot read a torn payload across concurrent state updates.
- **Control Characteristic (`d9a40002-7b3c-4f2e-9a1d-6c8e5f102b00`, Write + Notify):**
  - **Encrypted writes required (`AD-24`):** Uses `BLE_GATT_CHR_F_WRITE_ENC` with LE Secure Connections, Just Works (`ble_hs_cfg.sm_sc = 1`, `sm_bonding = 0`, `sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT`), no bonding.
  - When `linked == 0`, accepts `\n`-delimited JSON commands (`info`, `identify`, `configure`). Once `linked == 1` (Wave F10), requires Protocomm Security 2 framing (`PC-18`).
- **Framing, MTU, and disconnect-on-failure:**
  - Preferred ATT MTU `517`; incoming chunks are reassembled up to `2,048` bytes; outgoing notifications are split into chunks of `mtu - 3` bytes.
  - If sending any notification fails, the bridge immediately terminates the BLE connection rather than silently truncating the reply.

### `PC-3` — Dedicated USB-C CH343P UART0 & DTR/RTS Non-Reset Rule (`UD-F20`, `UD-F24`)
- **Port:** Dedicated **USB-C CH343P UART0** (`GPIO37` TX / `GPIO38` RX) at `115200 8N1` on both `p4-eth` and `p4-wifi6` (no external 3.3 V UART adapter needed), shared with the human console (`Section 3.8` of the plan).
- **NDJSON framing:** Any input line whose first non-blank character is `{` is parsed as a JSON provisioning command (`info`, `identify`, `configure`) without echoing the input line (protecting `wifiPass` from appearing in clear on the serial line). The response is emitted as a single JSON line terminated by `\n`.
- **DTR/RTS non-reset open rule (`Round 4 C-10`):**
  - On both Waveshare ESP32-P4 boards, the CH343P's `DTR` and `RTS` pins drive the auto-download reset circuit: `RTS` connects to `EN` (chip reset) and `DTR` connects to `GPIO35` (shared with Ethernet RMII `TXD1`).
  - Asserting `RTS` when opening the serial port resets the ESP32-P4 (dropping any active gate session), and holding `DTR` asserted while `RTS` is released pulls `GPIO35` low and corrupts Ethernet transmit traffic.
  - Every serial client and terminal command must keep **both `DTR` and `RTS` de-asserted** (`false` / low) immediately upon opening the port and for the entire session, with hardware flow control disabled:
    - **Web Serial (`web-ui/`):** `await port.setSignals({ dataTerminalReady: false, requestToSend: false })` immediately after `await port.open({ baudRate: 115200 })`.
    - **Terminal (`picocom`):** `picocom -b 115200 --noreset --lower-dtr --lower-rts /dev/ttyACM0`.
    - **Raw POSIX (`stty`):** `stty -F /dev/ttyACM0 115200 cs8 -cstopb -parenb -crtscts -hupcl raw -echo`.

### `PC-4` — LAN HTTP Endpoints and mDNS (`UD-F20`, `UD-F24`)
- **HTTP port `80`:** Serves `GET /` (minimal embedded setup page, `PC-21`), `GET /api/prov/info`, and `POST /api/prov/cmd` (plus `POST /api/prov/sec2/session` and `POST /api/prov/sec2/cmd` in Wave F10) under the request validation rules of `PC-14`.
- **mDNS discovery:**
  - Instance name: `DKS-Bridge-XXXX` (last 4 uppercase hex chars of `deviceId`).
  - Services published on port `80`: `_http._tcp` (for `http://<hostname>.local/`) and `_dks-bridge._tcp`.
  - `_dks-bridge._tcp` TXT records consist of **exactly three keys**:
    - `id=<16 lowercase hex deviceId>`
    - `fw=<firmware version>`
    - `variant=<p4-eth|p4-wifi6>`
  - No `state`, `prov`, or `bv` TXT keys are published; live state is read from `info` (`PC-5`).

### `PC-5` — `info` Operation and Reply Schema (`UD-F5`, `UD-F12`, `UD-F13`, `UD-F20` – `UD-F24`, `UD-F27 = B`)
Request on BLE, UART0, or `POST /api/prov/cmd`: `{"op":"info"}` (or `GET /api/prov/info` on LAN HTTP).

```json
{
  "ok": true,
  "deviceId": "0123456789abcdef",
  "firmware": "1.3.0",
  "boardVariant": "p4-eth",
  "chipRev": "3.1",
  "keySource": "nvs_sw",
  "configured": true,
  "linked": false,
  "sec2Required": false,
  "identifying": false,
  "bleReason": null,
  "claimCode": "ABCD-EFGH",
  "features": ["local_setup_page"],
  "network": {
    "link": "ethernet",
    "ipv4Mode": "dhcp",
    "hostname": "dks-bridge-cdef"
  },
  "server": {
    "url": "wss://bridge.example.test/api/bridge/v1",
    "stage": "connected",
    "state": "pending"
  },
  "serialReady": true
}
```

| Field | Type / Values | Rule |
|---|---|---|
| `ok` | `true` | Always `true` on success |
| `deviceId` | 16-char lowercase hex | Derived from SPKI DER SHA-256 (`DC-3`) |
| `firmware` | `string` | Firmware version from `version.txt` |
| `boardVariant` | `"p4-eth"` \| `"p4-wifi6"` | Compiled hardware target variant (`DC-27`) |
| `chipRev` | `string` (e.g. `"3.1"`) | ESP32-P4 silicon wafer revision `<major>.<minor>` |
| `keySource` | `"ecdsa_efuse"` \| `"nvs_sw"` | Active P-256 identity key backing store (`DC-2`) |
| `configured` | `boolean` | Explicit NVS flag (`PC-11`); `false` on fresh/reset unit, `true` after first `configure` |
| `linked` | `boolean` | `false` (`0`) before first server link; `true` (`1`) after `local_user_set` is persisted (Wave F10, `PC-16`) |
| `sec2Required` | `boolean` | Mirrors `linked` on LAN HTTP and BLE (`false` while unlinked, `true` once linked) |
| `identifying` | `boolean` | `true` while an `identify` timer is active (`PC-6`, `DC-16`) |
| `bleReason` | `"unlinked"` \| `"offline"` \| `"manual"` \| `null` | Why BLE is currently active on `p4-wifi6`: `"unlinked"` (first-time setup), `"offline"` (600 s offline auto-start), `"manual"` (`ble start` or external button), or `null` when BLE is off or on `p4-eth` |
| `claimCode` | `"XXXX-XXXX"` (optional) | Included **only when `linked == false`** on LAN HTTP (`GET /api/prov/info`, `POST /api/prov/cmd`) and USB-C UART0 (`DC-15`, `UD-F27 = B`). **Always omitted on BLE `info` and whenever `linked == true`.** |
| `features` | `string[]` | Active capability flags matching `hello.features` (`DC-6`, `DC-27`) |
| `network.link` | `"ethernet"` \| `"wifi"` \| `"none"` | Active local network interface |
| `network.ipv4Mode` | `"dhcp"` \| `"static"` | Ethernet IPv4 configuration mode |
| `network.hostname` | `string` (`1..32` chars `[a-z0-9-]`) | Configured local hostname |
| `server.url` | `string` | Configured `wss://` server URL, or `""` when unconfigured |
| `server.stage` | `"no_network"` \| `"dns"` \| `"tls"` \| `"upgrade"` \| `"auth"` \| `"connected"` | Current outbound WebSocket connection stage |
| `server.state` | `"pending"` \| `"unassigned"` \| `"assigned"` \| `"unknown"` | Last registration state reported by the server in `welcome` / `state` (`"unknown"` when not yet welcomed) |
| `serialReady` | `boolean` | `true` when the `1A86:55D3` USB LoRa stick is open |

Legacy fields `publicKeySpkiB64`, `state`, `server.selected`, `status.*` (`lastError`), `provOpen`, and `provRemainingS` are removed.

### `PC-6` — `identify` Operation (`UD-F5`, `UD-F14`, `UD-F22`)
- **Request:** `{"op":"identify","seconds":5}` (`seconds` optional integer `1..60`, default `5`).
- **Reply:** `{"ok":true,"op":"identify","seconds":5}`.
- **Behavior:** Requires no button press on LAN (`UD-F5`); once `linked == 1` (Wave F10), requires a Protocomm Security 2 session on LAN HTTP and BLE. Logs an identify notice on USB-C UART0, sets `identifying: true` in `info` (`PC-5`) and `GET /` (`PC-21`) for `seconds`, and blinks the optional external LED only when `CONFIG_DKS_EXT_LED_GPIO >= 0`.
- `identify` always succeeds even when no external LED is wired (there is no `identify_unsupported` error code; clients inspect `"identify_led"` in `features` to decide whether to show a Blink control).

### `PC-7` — `configure` Operation and Carrier Field Matrix (`UD-F4 = A`, `UD-F5`, `UD-F12`, `UD-F14`, `UD-F21`)
- **Request:** `{"op":"configure", ...}` (all configuration fields optional, at least one valid field or no-op).
- **Refusal rule:** Any unknown field, any field not permitted on the active carrier, or any Wi-Fi field (`wifiSsid`, `wifiPass`, `wifiClear`) on `p4-eth` (`!CONFIG_DKS_ENABLE_WIRELESS`) is rejected with `{"ok":false,"error":"field_not_allowed","field":"<name>"}` and nothing is applied.

| Field | BLE (`p4-wifi6` only, unlinked / Sec2) | LAN HTTP (plain, unlinked only) | LAN HTTP (Security 2, linked, Wave F10) | USB-C UART0 | Server (`config_set`, Wave F6) |
|---|---|---|---|---|---|
| `serverUrl` (`DC-1` form, any valid host, `UD-F12`) | Yes | Yes (`UD-F5`) | Yes | Yes (also `server set <url>`) | Yes (`RC-7`, 300 s auto-revert trial) |
| `wifiSsid`, `wifiPass` | Yes (`p4-wifi6` only) | **No** (`field_not_allowed`; Wi-Fi passwords never travel over plain LAN HTTP) | **Yes (`p4-wifi6` only)** (AES-256-GCM encrypted, `PC-17`; `field_not_allowed` on `p4-eth`) | Yes (`p4-wifi6` only; `field_not_allowed` on `p4-eth`) | **No** (`LS-5`) |
| `wifiClear: true` (clears both; Wi-Fi driver uses `WIFI_STORAGE_RAM`) | Yes (`p4-wifi6` only) | **No** (`field_not_allowed`) | Yes (`p4-wifi6` only; `field_not_allowed` on `p4-eth`) | Yes (`p4-wifi6` only; `field_not_allowed` on `p4-eth`) | **No** (`LS-5`) |
| `ethUseStatic`, `ethIp`, `ethNetmask`, `ethGateway`, `ethDns` | Yes | Yes | Yes | Yes | Yes (`RC-7`, 300 s trial) |
| `hostname` (`1..32` chars of `[a-z0-9-]`, no leading/trailing `-`) | Yes | Yes | Yes | Yes | Yes (`RC-7`, 300 s trial) |
| `baudRate` | **Removed** | **Removed** | **Removed** | **Removed** (fixed `19200`, `UD-F4 = A`) | **Removed** (fixed `19200`, `UD-F4 = A`) |

- **Field validation rules:**
  - `serverUrl`: Must satisfy `dks_url_parse_wss` (`DC-1`). Invalid URL -> `invalid_server_url`.
  - `hostname`: `1..32` lowercase ASCII `[a-z0-9-]` (case-normalized to lowercase, no leading or trailing `-`). Invalid -> `invalid_hostname`.
  - `ethUseStatic`: `boolean`. When `true`, `ethIp`, `ethNetmask`, and `ethGateway` (plus optional `ethDns`) must be valid unicast IPv4 dotted quads with a contiguous netmask and gateway on the same subnet (`dks_ipv4_validate_static`). Invalid -> `invalid_ipv4`.
  - `wifiSsid` / `wifiPass` (`p4-wifi6` only on allowed carriers): `wifiSsid` `1..32` bytes; `wifiPass` `""` (open network) or `8..63` printable ASCII characters. Invalid -> `invalid_wifi`.
- **Success reply:**
  ```json
  {"ok":true,"op":"configure","configured":true,"restart":true}
  ```
- **Restart gate (`AD-38`, Task F3.10):**
  - Any `configure` that changes network settings, Wi-Fi, `hostname`, or `serverUrl` schedules a software restart after `1.2 s` (`"restart": true`) through `dks_restart()`. Because the Local Claim Code is stored in `RTC_NOINIT_ATTR` (`DC-15`, `UD-F27 = B`), it survives this restart unchanged.
  - If a board session currently holds the serial port, a restarting `configure` is refused on every carrier with `session_open` (or `busy` if an RCT or pending restart is active) and nothing is saved.
  - Between an accepted restarting `configure` and the reboot 1.2 s later, new board sessions are refused with `session_ack` `busy` (`"reason":"restarting"`, `DC-11`).

### `PC-8` — Local Access and Triggers (`UD-F5`, `UD-F14`, `UD-F16`, `UD-F21`, `UD-F22`)
- **No button-press window:** LAN HTTP writes, embedded `GET /` setup, and USB-C UART0 commands require no button press (`UD-F5`, `UD-F22`).
- **Unlinked possession proof:** Proof of local possession while `linked == 0` is the `RTC_NOINIT_ATTR` Local Claim Code (`DC-15`) or USB-C console `login` (`AD-41`, Wave F11).
- **Bluetooth lifecycle (`p4-wifi6` only, `PC-19`):** Always on when `linked == 0`; when `linked == 1` (Wave F10), off while connected to the server and started after `600 s` offline, on console `ble start` (`CC-13`), or on an optional `CONFIG_DKS_EXT_BTN_GPIO` offline press. Compiled out on `p4-eth`.
- **Post-link authentication (Wave F10):** Once `linked == 1`, all LAN HTTP and BLE writes require a Protocomm Security 2 session (`PC-16` – `PC-20`, `INV-30`).

### `PC-9` — Local Resets (`UD-F4 = A`, `UD-F13` – `UD-F15`, `UD-F22`, `UD-F23`)
Because `GPIO35` (`BOOT`) is shared with Ethernet RMII `TXD1`, the primary local reset paths are the USB-C UART0 console commands **`reset-settings`** and **`factory-reset`** (`CC-14`, Wave F5), mirrored by optional 5 s / 15 s external button holds only when `CONFIG_DKS_EXT_BTN_GPIO >= 0`:
- **`reset-settings`:** Erases NVS namespace `bridge_cfg` (clearing `configured`, `linked`, break-glass local user credentials, clock floor, trial state, and persisted backoff wait), restores `serverUrl` to `CONFIG_DKS_DEFAULT_SERVER_URL` (`""` by default), clears the `RTC_NOINIT_ATTR` record, rotates to a fresh Local Claim Code on next boot, and returns the bridge to open first-time setup while keeping the P-256 device identity key.
- **`factory-reset`:** Performs `reset-settings` and also erases NVS namespace `bridge_id`. On unlocked bench units (`keySource == "nvs_sw"`), a new P-256 keypair is generated on next boot; on locked production units (`keySource == "ecdsa_efuse"`), the hardware-sealed key in `BLOCK_KEY5` is permanent in eFuse and cannot be erased.
- **RAM-only Wi-Fi driver storage (`p4-wifi6`, Task F3.4):** `sdkconfig.defaults.wifi6` keeps `# CONFIG_WIFI_RMT_NVS_ENABLED is not set` and `main/wifi_mgr.c` sets `wifi_init_config_t.nvs_enable = 0` and calls `esp_wifi_set_storage(WIFI_STORAGE_RAM)` immediately after `esp_wifi_init()`, ensuring no Wi-Fi credentials are written to flash by the driver on either the ESP32-P4 host or the ESP32-C5 SDIO slave.

### `PC-10` — Private Key Non-Exportability (`INV-15`, `INV-35`)
The device private key is never readable or exportable over any provisioning carrier, console command, or server message. On locked production units (`keySource == "ecdsa_efuse"`), `BLOCK_KEY5` is additionally hardware read-protected in eFuse.

### `PC-11` — `configured` Device State Flag (`UD-F13`, `UD-F22`)
`configured` is an explicit boolean flag stored in NVS namespace `bridge_cfg`. A fresh or `reset-settings` bridge reports `"configured": false` and dials `CONFIG_DKS_DEFAULT_SERVER_URL` if non-empty, or does not dial when `CONFIG_DKS_DEFAULT_SERVER_URL` is `""` (`UD-F13`). The first successful `configure` operation sets `configured = true`. The server's registration state is reported separately in `server.state` (`PC-5`).

### `PC-12` — Release Build Outputs (`UD-F20`, `DC-27`, `RC-26`)
Per release, `tools/release.sh` builds both `p4-eth` and `p4-wifi6` and writes all artifacts into a single flat `dist/<version>/` directory:
- `dks-bridge-p4-eth-ota.bin` and `dks-bridge-p4-eth-merged.bin`
- `dks-bridge-p4-wifi6-ota.bin` and `dks-bridge-p4-wifi6-merged.bin`
- `ota-manifest.json` (`{version, variants: {<variant>: {boardVariant, ota, merged, size, sha256, pqSig: null}}}`)
- `webtools-manifest-p4-eth.json` and `webtools-manifest-p4-wifi6.json` (`chipFamily: "ESP32-P4"`, offset `0`)
- `build-flags-p4-eth.txt`, `build-flags-p4-wifi6.txt`, and `SHA256SUMS`

### `PC-13` — Settled Provisioning Parameters (`UD-F5`, `UD-F20`, `UD-F22`, `UD-F24`)
- Dedicated USB-C CH343P UART0 (`GPIO37/38`) at `115200 8N1` with DTR/RTS de-asserted (`PC-3`).
- HTTP status codes, embedded `GET /`, and same-origin `Origin` rules (`PC-14`, `PC-21`).
- Canonical error codes (`PC-15`).
- No button-press provisioning window (`UD-F5`, `UD-F22`).
- mDNS `_http._tcp` + `_dks-bridge._tcp` with `id`, `fw`, and `variant` TXT keys (`PC-4`).
- Automatic `1.2 s` software restart after network/URL `configure` (`PC-7`).
- Zero CORS headers (`PC-14`).
- BLE `Info` characteristic returns cached `info` JSON without `claimCode` on `p4-wifi6` (`PC-2`, `PC-5`).

### `PC-14` — LAN HTTP Validation Rules (`AD-25`, `UD-F5`, `UD-F11`, `UD-F14`, `UD-F24`)
Implemented by `components/dks_core/src/http_check.c` and enforced by `main/prov_http.c` on every request before any route logic runs:
1. **`Host` header validation (DNS-rebinding defense):**
   - `Host` must be present and match either the bridge's current IPv4 literal (e.g. `192.0.2.10` or `192.0.2.10:80`) or `<hostname>.local` (e.g. `dks-bridge-cdef.local` or `dks-bridge-cdef.local:80`), case-insensitively.
   - `http_check.c` strips an optional `:80` port suffix and lowercases the host to form the *bare host*.
   - Any missing, empty, or non-matching `Host` header (including any port other than `:80`) returns **HTTP `403 Forbidden`** with `{"ok":false,"error":"host_not_allowed"}`.
2. **Same-origin `Origin` rule (`AD-25` updated for `GET /`, `Round 4 G-14`):**
   - `Origin` is **allowed** when **absent** (native clients such as Android, Windows, or `curl`) **OR** when it is a case-insensitive exact match to `http://<bare host>` or `http://<bare host>:80` (allowing same-origin `fetch()` calls from the bridge's own `GET /` page whether visited as `http://192.0.2.10/` or `http://192.0.2.10:80/`).
   - Any other `Origin` (including `https://<bare host>`, `http://<bare host>:8080`, `Origin: null`, or any external origin) returns **HTTP `403 Forbidden`** with `{"ok":false,"error":"origin_not_allowed"}`.
3. **Zero CORS headers:**
   - The bridge never emits `Access-Control-Allow-Origin` or any other `Access-Control-*` header on any response.
4. **`GET /` (Minimal Embedded Setup Page, `PC-21`):**
   - Validates `Host` and absent-or-same-origin `Origin`.
   - Returns **HTTP `200 OK`** with `Content-Type: text/html; charset=utf-8`, `Cache-Control: no-store`, `X-Content-Type-Options: nosniff`, `Referrer-Policy: no-referrer`, and the build-time SHA-256 hash-based `Content-Security-Policy` header (`PC-21`, `INV-36`).
5. **`GET /api/prov/info`:**
   - Validates `Host` and absent-or-same-origin `Origin`.
   - Returns **HTTP `200 OK`** with `Content-Type: application/json`, `Cache-Control: no-store`, and the `info` JSON body (`PC-5`).
6. **`POST /api/prov/cmd`:**
   - Validates `Host` and absent-or-same-origin `Origin`.
   - Requires header `X-DKS-Bridge: 1`; if missing or not `"1"`, returns **HTTP `403 Forbidden`** with `{"ok":false,"error":"missing_header"}` (blocks cross-site HTML form POSTs).
   - Requires `Content-Type: application/json` (optional parameters such as `; charset=utf-8` allowed); otherwise returns **HTTP `415 Unsupported Media Type`** with `{"ok":false,"error":"unsupported_media_type"}`.
   - Request body must be `1..1,024` bytes; a body exceeding `1,024` bytes returns **HTTP `413 Content Too Large`** with `{"ok":false,"error":"request_too_large"}`.
   - While `linked == 0`, executes `info`, `identify`, or `configure` (`PC-5` – `PC-7`). Once `linked == 1` (Wave F10), plain `POST /api/prov/cmd` returns **HTTP `401 Unauthorized`** with `{"ok":false,"error":"auth_required"}`.
7. **HTTP methods and JSON error handlers:**
   - `OPTIONS` and other unsupported HTTP methods return **HTTP `405 Method Not Allowed`**; unknown URI paths return **HTTP `404 Not Found`**.
   - `main/prov_http.c` registers a custom JSON error handler via `httpd_register_err_handler` for every ESP-IDF `esp_http_server` error code (`400`, `404`, `405`, `408`, `411`, `413`, `414`, `431`, `500`, `501`, `505`) so server-generated errors always return `Content-Type: application/json` and `Cache-Control: no-store` with `{"ok":false,"error":"<code>"}`.

### `PC-15` — Canonical Provisioning Error Codes (`Round 4 G-12 / G-7`)
All provisioning carriers return errors in the shape `{"ok":false,"error":"<code>"}` (with `"field":"<name>"` included on `field_not_allowed`):

| Error Code | HTTP Status (on LAN HTTP) | Meaning |
|---|---|---|
| `invalid_json` | `400 Bad Request` | Malformed JSON body or missing/non-object root |
| `unknown_op` | `400 Bad Request` | Missing `"op"` or value other than `"info"`, `"identify"`, `"configure"` |
| `field_not_allowed` | `400 Bad Request` | Unknown field, field forbidden on this carrier (e.g. `wifiPass` on plain HTTP), or Wi-Fi field on `p4-eth` (includes `"field":"<name>"`) |
| `invalid_server_url` | `400 Bad Request` | `serverUrl` failed `DC-1` validation (`wss://<host>[:443]/api/bridge/v1`) |
| `invalid_hostname` | `400 Bad Request` | `hostname` is not `1..32` characters of `[a-z0-9-]` or starts/ends with `-` |
| `invalid_ipv4` | `400 Bad Request` | Static Ethernet IPv4 address, netmask, gateway, or DNS failed validation |
| `invalid_wifi` | `400 Bad Request` | `wifiSsid` (`1..32` bytes) or `wifiPass` (`""` or `8..63` printable ASCII) invalid |
| `save_failed` | `500 Internal Server Error` | NVS write or commit failed |
| `request_too_large` | `413 Content Too Large` | Request body exceeds carrier limit (`1,024` bytes on plain HTTP / `2,048` on BLE / `4,096` on `sec2`) |
| `internal_error` | `500 Internal Server Error` | Unexpected internal error or server-generated `5xx` |
| `session_open` | `409 Conflict` | Restarting `configure` refused because a gate session holds the serial port |
| `busy` | `409 Conflict` | Restarting `configure` refused because an RCT or pending restart is active (or another operator holds an active Security 2 session in Wave F10) |
| `auth_required` | `401 Unauthorized` | Plain write attempted when `linked == 1` (Security 2 session required) |
| `auth_locked_out` | `429 Too Many Requests` | Security 2 transport is in failed-attempt backoff or 60 s lockout (Wave F10, `PC-20`) |
| `sec2_auth_failed` | `401 Unauthorized` | Security 2 `Cmd1` proof verification failed (wrong secret or expired grant, Wave F10, `PC-17`) |
| `sec2_session_expired` | `401 Unauthorized` | Security 2 session missing, closed, or past its 300 s idle timeout (Wave F10, `PC-17`, `PC-20`) |
| `sec2_invalid_payload` | `400 Bad Request` | Security 2 handshake parse failure, `/sec2/cmd` payload `<= 16` bytes, or AES-256-GCM tag verification failure (Wave F10, `PC-17`, `PC-18`) |
| `host_not_allowed` | `403 Forbidden` | HTTP `Host` header does not match the bridge's IPv4 address or `<hostname>.local` (`PC-14`) |
| `origin_not_allowed` | `403 Forbidden` | HTTP `Origin` header is present and does not match `http://<bare host>` (`PC-14`, `AD-25`) |
| `missing_header` | `403 Forbidden` | HTTP `POST` is missing `X-DKS-Bridge: 1` (`PC-14`) |
| `unsupported_media_type` | `415 Unsupported Media Type` | HTTP `POST` `Content-Type` is not `application/json` (or `application/octet-stream` on `/api/prov/sec2/*`) |

Legacy error codes `server_host_not_allowed`, `provisioning_window_closed`, `identify_unsupported`, `sec2_session_failed`, and `sec2_rate_limited` do not exist.

*(Note: `PC-16` through `PC-20` specify post-link Protocomm Security 2 session management, BLE Security 2 framing, and `p4-wifi6` 10-minute offline Bluetooth recovery, which are implemented in Wave F10.)*

### `PC-21` — Minimal Embedded Local Setup Page (`GET /`, `UD-F24`, `AD-49`, `INV-36`, `SEC-18`, `SEC-19`)
1. **Self-contained embedded asset:**
   - Stored in `main/setup_page.html` and embedded into flash via `EMBED_TXTFILES` in `main/CMakeLists.txt`.
   - Served at `GET /` (`http://<bridge-ip>/` or `http://<hostname>.local/`). Makes zero external network requests (no external scripts, stylesheets, images, or fonts).
2. **Response headers and build-time SHA-256 Content-Security-Policy (`INV-36`, `Round 4 C-3 / G-8`):**
   - `Content-Type: text/html; charset=utf-8`
   - `Cache-Control: no-store`
   - `X-Content-Type-Options: nosniff`
   - `Referrer-Policy: no-referrer`
   - `Content-Security-Policy: default-src 'none'; script-src 'sha256-<script hash>'; style-src 'sha256-<style hash>'; connect-src 'self'; img-src 'none'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'`
   - Zero `Access-Control-*` headers (`PC-14`).
   - **Build-time CSP generation and static lint (`tools/gen_setup_csp.py`):** `main/setup_page.html` contains **at most one** `<script>` element and **at most one** `<style>` element. Before `setup_page.html` is embedded, `tools/gen_setup_csp.py` computes the base64-encoded SHA-256 digests of the exact UTF-8 bytes inside `<script>...</script>` and `<style>...</style>` and emits `setup_page_csp.h` containing the complete `Content-Security-Policy` header value (`'unsafe-inline'` and `'unsafe-eval'` are never used). The build fails if `setup_page.html` contains more than one `<script>` or `<style>`, any external `src=` or `href=`, any inline event handler (`on*=`), any `style=` attribute, any `javascript:` URL, or any occurrence of `innerHTML`, `outerHTML`, `insertAdjacentHTML`, `document.write`, `eval(`, or `new Function`. Dynamic UI state changes use CSS classes or `element.style.<prop>` via the CSSOM.
3. **`?serverUrl=` query-string handoff (`Round 4 C-3 / G-8`):**
   - The DoorKing web app opens the setup page via top-level navigation to `http://<bridge-ip-or-host>/?serverUrl=<encodeURIComponent(bridgeUrl)>` (avoiding browser Mixed Content blocks cleanly across Chrome, Safari, iOS Safari, and Firefox).
   - On load, the page script:
     1. Reads `new URLSearchParams(window.location.search).get("serverUrl")`.
     2. Immediately strips the query string from the address bar via `window.history.replaceState(null, "", window.location.pathname)`.
     3. Ignores the parameter completely if `info.linked === true` (a linked bridge only changes settings inside a Security 2 session).
     4. Validates the parameter against the exact `DC-1` pattern `^wss:\/\/[A-Za-z0-9.-]{1,253}(:443)?\/api\/bridge\/v1$` (with hostname label checks: no leading/trailing dot or hyphen). If invalid, ignores the value and displays `The link carried an invalid server address.` via `.textContent`.
     5. If valid, pre-populates only the server URL input's `.value` and renders the target hostname next to it via `.textContent`.
     6. **Never auto-submits:** the operator must explicitly click the Save button to apply the configuration.
4. **Untrusted string rendering safety:**
   - Because any host on the LAN can write `serverUrl` or `hostname` while the bridge is unlinked (`UD-F5`), the setup page treats every string returned by `/api/prov/info` (`deviceId`, `claimCode`, `boardVariant`, `chipRev`, `firmware`, `network.hostname`, `server.url`, `server.stage`, `server.state`) as untrusted input and writes them strictly via `.textContent` or input `.value`.
5. **Unlinked mode (`linked == false`, Wave F3):**
   - Fetches `GET /api/prov/info` on load.
   - Displays `deviceId`, the unlinked `claimCode` (`XXXX-XXXX`, with copy buttons), `boardVariant`, `chipRev`, `firmware`, network status, and server connection stage.
   - Submits `serverUrl`, `hostname`, and Ethernet IPv4 DHCP/static settings via same-origin `POST /api/prov/cmd` with `Content-Type: application/json` and `X-DKS-Bridge: 1`, and offers an Identify button (`{"op":"identify","seconds":5}`).
   - **Never renders or submits Wi-Fi credentials over plain HTTP** (`PC-7`, `INV-14`).
   - *(In Wave F10, when `info.linked === true`, the page renders a local Security 2 sign-in form and runs pure-JS SHA-512 + AES-256-GCM + 3072-bit `BigInt` SRP6a over `POST /api/prov/sec2/session` and `POST /api/prov/sec2/cmd` without relying on `window.crypto.subtle`.)*
6. **Strict scope ceiling (`FW-1`, `LS-1`, `INV-36`):**
   - The local HTTP server exposes **only** provisioning. There is **no** local firmware/OTA upload, **no** AT-command HTTP endpoint, **no** local log viewer, **no** `/api/reboot` or `/api/factory-reset` HTTP endpoint, and **no** Wi-Fi SoftAP fallback.
