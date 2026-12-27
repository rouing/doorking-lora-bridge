# DoorKing RS-232 USB Bridge Wire Protocol (`docs/PROTOCOL.md`)

This document specifies the device-side WebSocket wire contract (**DC-1 through DC-21**, **DC-23** through **DC-27**, with **DC-22** reserved) between the ESP32-P4 bridge firmware (`p4-eth` and `p4-wifi6`, `v1.10.0`) and the DoorKing server (`/api/bridge/v1`), the local **Provisioning Contract (PC-1 through PC-21)**, the **Serial Console Contract (CC-1 through CC-9**, **CC-11 through CC-14**, with **CC-10** reserved), **Radio Command Transactions (RCT) & `RC-9` AT Grammar**, and the **Remote Administration Contract (RC-1 through RC-14**, **RC-22** through **RC-26**, with **RC-15 through RC-21** reserved). See [`docs/BENCH.md`](BENCH.md) for the hardware verification checklist (`B-1` through `B-39`).

---

## 1. Endpoint, TLS, and Identity (`DC-1` – `DC-4`)

### `DC-1` — Endpoint and URL Validation (`UD-F8 = C`, `UD-F12`, `UD-F13`)
- **URL format:** `wss://<host>[:443]/api/bridge/v1` over port `443` using an HTTP/1.1 WebSocket upgrade with Mbed TLS CA-bundle verification enabled.
- **No compiled-in host allow-list (`UD-F12`):** `<host>` may contain ASCII letters, digits, hyphens, and dots. Leading dots, consecutive dots, and leading or trailing hyphens are rejected; a single trailing FQDN dot is allowed.
- **Strict parser (`dks_url_parse_wss`):**
  - The bridge adds the exact `wss://` scheme and `/api/bridge/v1` path when dialing. Neither is accepted in the provisioned `serverHost` field.
  - Port must be omitted or explicitly `:443`. Any other port (such as `:8443`) is rejected.
  - Path must be `/api/bridge/v1` (exact case-sensitive match; no trailing slash, query string `?`, fragment `#`, userinfo `@`, whitespace, or control characters).
- **Host-only provisioning:** `serverHost` accepts a bare host of up to 127 ASCII bytes before removing a trailing FQDN dot, with optional `:443` (131 bytes total). The bridge stores it only as `server_host`. The old URL setting is not read or migrated: use app-only USB-C flashing and reprovision the host for this transition, never OTA.
- **Default build host (`UD-F13`):** `CONFIG_DKS_DEFAULT_SERVER_HOST` is empty by default. A fresh or reset bridge does not dial until `serverHost` is configured locally unless a default host was compiled in.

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
| `403 Forbidden`, `404 Not Found` | `30 min` (`1,800 s`) | Yes (`>= 30 min`, bound to the dialed URL) |
| `3xx` (any HTTP redirect) | `30 min` (`1,800 s`) | Yes (`>= 30 min`, bound to the dialed URL) |
| `429 Too Many Requests`, `503 Service Unavailable` | `60 s` | No |
| Any other HTTP status or network/TLS failure | Exponential `1 s -> 60 s` with jitter | No |

Waits of 30 minutes or longer are saved in `RTC_NOINIT_ATTR` for the current dialed URL and cleared on power-on reset, `reset-settings`, or `factory-reset`.

---

## 2. Handshake, Authentication, and Metadata (`DC-5` – `DC-9`, `DC-15`, `DC-20`, `DC-27`)

### `DC-5` — Challenge / Auth Proof and Connection Guard (`conn_guard.c`)
1. **Server `challenge`:** Immediately after upgrading to WebSocket (`101 Switching Protocols`), the server sends:
   ```json
   {"type":"challenge","v":1,"nonce":"<43-char base64url>","serverTime":"2026-12-14T18:30:00.000Z"}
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
    using ECDSA-P256 with SHA-256 (`PSA_ALG_ECDSA(PSA_ALG_SHA_256)`), converting the 64-byte `(r || s)` PSA output to canonical ASN.1 DER before base64 encoding. `<host>` is the lowercase hostname without `:443` or a trailing dot (for example, `bridge.example.test`).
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
     "firmware": "1.8.0",
     "board": "waveshare-esp32-p4-poe-eth",
     "boardVariant": "p4-eth",
     "chipRev": "3.1",
     "keySource": "nvs_sw",
     "link": "ethernet",
     "serialReady": true,
     "serialBaud": 19200,
     "linked": false,
     "localUserGen": 0,
     "claimCodeHash": "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08",
     "features": ["local_setup_page", "admin", "local_auth"]
   }
   ```

| `hello` Field | Type / Values | Rule (`DC-6`, `DC-27`) |
|---|---|---|
| `protocol` | `1` | Wire protocol version |
| `firmware` | `string` (`<= 64` printable ASCII) | Firmware version from `version.txt` (`1.8.0`) |
| `board` | `"waveshare-esp32-p4-poe-eth"` \| `"waveshare-esp32-p4-nano-wifi6-db"` | Hardware board identifier |
| `boardVariant` | `"p4-eth"` \| `"p4-wifi6"` | Compiled target variant; checked before network OTA (`RC-26`) |
| `chipRev` | `string` (e.g. `"3.0"`, `"3.1"`) | ESP32-P4 wafer revision `<major>.<minor>` from `esp_chip_info()` |
| `keySource` | `"ecdsa_efuse"` \| `"nvs_sw"` | Active P-256 identity key backing store (`DC-2`) |
| `link` | `"ethernet"` \| `"wifi"` | Active uplink (`"ethernet"` always on `p4-eth`) |
| `serialReady` | `boolean` | `true` when the USB LoRa stick (`1A86:55D3`) is enumerated and open |
| `serialBaud` | `19200` | Fixed RS-232 / USB serial baud rate (`DC-18`, `UD-F4 = A`) |
| `linked` | `boolean` | `false` while unlinked; `true` once linked (`DC-26`, Wave F10) |
| `localUserGen` | `uint32` | Break-glass local user credential generation (`0` while unlinked, `DC-26`, Wave F10) |
| `claimCodeHash` | 64-char lowercase hex (optional) | Included **only while `linked == false`** (`DC-15`); omitted when `linked == true` |
| `features` | `string[]` | Active capability flags compiled and wired on this unit |

**Dynamic `features` flags (`DC-6`, `DC-27`):**
- `"local_setup_page"`: included on all builds (`GET /` embedded setup page, `PC-21`).
- `"admin"`: included on all builds (`DC-21`, `RC-1`–`RC-14`).
- `"wifi"`, `"ble"`: included only when `CONFIG_DKS_ENABLE_WIRELESS=y` (`p4-wifi6`); omitted on `p4-eth`.
- `"hw_ecdsa"`: included only when `keySource == "ecdsa_efuse"`.
- `"identify_led"`: included only when `CONFIG_DKS_EXT_LED_GPIO >= 0`.
- `"boot_button"`: included only when `CONFIG_DKS_EXT_BTN_GPIO >= 0`.
- `"radio_at"`: included only when `dks_at_profile_validate(dks_at_profile_default())` passes (`s_default_profile.verified = true` with measured replies and `bench_id` after bench check `B-2`).
- `"local_auth"`: included from Wave F10 (`v1.8.0`, Protocomm Security 2 local sign-in & break-glass local user, `DC-23`, `DC-26`, `RC-22`, `RC-23`).
- Added in subsequent waves: `"console_auth"` (Wave F11), `"ota"` (Wave F12), and `"stick_update"` (reserved; Wave F9 dropped).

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
  Supported `reason` values from Wave F5 are `"radio_command"`, `"radio_update_mode"`, and `"restarting"` (plus `"stick_update"`, `"stick_replug_needed"`, and `"radio_unconfirmed"` reserved; Wave F9 dropped). `reason` is omitted when none of the listed values applies.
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

## 4. Telemetry, Errors, Serial Rules, Clock, and Remote Admin (`DC-13`, `DC-14`, `DC-16` – `DC-19`, `DC-21`, `DC-23`, `DC-26`, and Reserved `DC-22`)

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
  "radio": "ok",
  "linked": false,
  "localUserGen": 0
}
```
- `wifiRssi` (integer dBm) is included only on `p4-wifi6` when Wi-Fi is the active link, and omitted on `p4-eth` or when Wi-Fi is inactive.
- `serialBaud` is always `19200`.
- `linked` (`boolean`) and `localUserGen` (`uint32`) report the current local-auth link state (`false` and `0` until Wave F10 `DC-26`).
- **`radio` state (`radio_state.c`, `UD-F6 = B`):**
  - `"ok"`: The LoRa stick is expected to be in transparent stream mode at 19200 8N1.
  - `"busy"`: A Radio Command Transaction (RCT) currently holds the serial port.
  - `"unknown"`: The stick's mode cannot be guaranteed (after an RCT with unconfirmed entry/exit or silence, after forwarding `+++\r\n` inside a session, or after receiving `3F 3E` update-mode bytes). `"unknown"` is informational and does not block board sessions.
  - Reserved (Wave F9 dropped): `"updating"` and `"replug_needed"`.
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
3. *(Reserved; Wave F9 dropped)* Verified stick firmware image blocks while holding `STICK` after receiving the exact ready sequence `3F 3E 01 0A`.

If `+++\r\n` is forwarded during a board session, the bridge reports `radio_command_mode` (`DC-14`) and never sends `AT+EXIT\r\n` on its own (`UD-B7 = A`).

### `DC-18` — Serial Host Rules (`UD-F4 = A`, `UD-F20`)
- Hosted on the ESP32-P4 **USB 2.0 High-Speed OTG** port (`4-pin MX1.25` on `p4-eth`, `Type-A` female port on `p4-wifi6`), completely separate from the dedicated USB-C CH343P UART0 console (`GPIO37/38`).
- Opens only USB VID:PID `CONFIG_DKS_USB_VID`:`CONFIG_DKS_USB_PID` (default `1A86:55D3`). Other USB devices are logged and ignored.
- **Fixed 19200 8N1 (`UD-F4 = A`):** Serial line coding is fixed at `19200` baud, 8 data bits, no parity, 1 stop bit (`8N1`). All 9600-baud and dynamic baud-change commands/settings are removed. Both `hello` and `status` report `"serialBaud": 19200`.

### `DC-19` — Certificate Clock Floor (`UD-B12 = C`)
- The bridge does not block on SNTP before connecting.
- TLS verification (`dks_crt_bundle_attach` / `dks_crt_verify_cb` in `main/clock_trust.c` with `CONFIG_MBEDTLS_HAVE_TIME_DATE=y`) checks certificate expiration (`notAfter`) while clearing `MBEDTLS_X509_BADCERT_FUTURE | MBEDTLS_X509_BADCRL_FUTURE` ("not yet valid") before calling `esp_crt_verify_callback` and leaving the ESP-IDF v6.1.1 cross-signed CA callback intact.
- At depth `0`, the verify callback records the leaf certificate's `valid_to` (`leaf_not_after`) for the current connection.
- At boot (`clock_trust_boot()` before `ws_bridge_init()`), the system clock initializes to `max(DKS_BUILD_EPOCH, clk_floor)` where `DKS_BUILD_EPOCH` is the `git log -1 --format=%ct` commit timestamp of `HEAD` and `clk_floor` is stored as an `i64` NVS key in `bridge_cfg`.
- After `welcome` (`clock_trust_on_welcome()`, `components/dks_core/src/clock_floor.c`), `serverTime` advances the clock to `min(serverTime, now + 7 days, leaf_not_after - 1 day)` only when later than `now` and at most once per 24 hours of uptime, and writes `clk_floor` to NVS at most once per 24 hours of uptime (never backwards and never later than `leaf_not_after - 1 day`).
- Console `reset-settings` (`CC-14`) and `factory-reset` erase `bridge_cfg`, clearing `clk_floor`.

### `DC-21` — Remote Administration (**Wave F6**, `RC-1` – `RC-14`)
- **Envelope & pacing (`AD-19`, `AD-28`):** Server-to-device `{"type":"admin","id":<int 1..2147483647>,"op":"<op>",...}` requests and device-to-server `{"type":"admin_result","id":<same>,"ok":<bool>,...}` responses (Section 8, `RC-1`–`RC-14`). Responses pass through `text_pacer.c` at priority tier 3 (`DC-12`), and `"admin"` is advertised in `hello.features` (`DC-6`).
- **Extensions (`RC-14`):** Extended in Wave F10 (`local_auth_grant`, `local_user_set`, `RC-22`, `RC-23`) and Wave F12 (`ota_start`, `ota_status`, `ota_abort`, `RC-24`–`RC-26`). Builds before those waves answer `unknown_op`.

### `DC-22` — Stick Firmware Update *(Reserved — Wave F9 Dropped 2026-12-27)*
- **Status:** **Reserved; Wave F9 dropped (`2026-12-27`).** Static analysis proved the Waveshare GD32F103 bootloader erases app flash upon entering update mode and never emits `3F 3E 01 0A` unprompted (`INV-20`, `UD-F3`). Sticks must be updated on a computer away from the gate (`B-22`), `"stick_update"` is omitted from `hello.features`, and `DC-22` (the `admin` operations `stick_update_info`, `stick_update_begin`, `stick_update_data`, `stick_update_cancel` and the unsolicited device-to-server `{"type":"stick_update",...}` event specified in `RC-15`–`RC-21`) remains reserved.

### `DC-23` — Local-Auth and Break-Glass Admin Messages (`AD-39`, `UD-F14`, `UD-F15`, Wave F10)
- Carried inside the `admin` / `admin_result` envelope (`RC-1`, `RC-22`, `RC-23`) and paced through `text_pacer.c` (`DC-12`, priority tier 3).
- **`local_auth_grant` (`RC-22`):** Server pushes a single-use, RAM-only SRP6a salt and 384-byte verifier with `grantId` and `ttlS` (`30..600` s, default `300` s). Cleared on first successful Security 2 handshake (`SETUP_OK`), TTL expiry, or WebSocket disconnect/reconnect.
- **`local_user_set` (`RC-23`):** Server pushes `{username, saltB64, verifierB64, generation}` on first `welcome` (`unassigned` or `assigned`) and re-rolls it on reconnect after an offline event/reveal. Persisted atomically in NVS `bridge_cfg` alongside `linked = 1`, zeroizing the RAM/RTC Local Claim Code (`DC-15`).

### `DC-24` — Console Device-Code Sign-In and Gate Assignment Messages (`AD-41`, `UD-F19`, Wave F11)
- `hello.features` includes `"console_auth"` when UART0 `login` (`CC-11`, `CC-12`) is compiled in.
- **Device -> server** (paced through `text_pacer.c`, priority tier 4, `DC-12`):
  - `{"type":"console_auth_start","id":<uint32>}` — sent when the operator runs `login` on UART0 (`CC-11`). Allowed in `pending`, `unassigned`, and `assigned` server states (`welcome` active).
  - `{"type":"console_gate_assign","id":<uint32>,"gatePhone":"<phone>"}` — sent after the operator selects a gate from the ANSI/numeric menu (`CC-12`).
- **Server -> device:**
  - `{"type":"console_auth_challenge","id":<uint32>,"code":"XXXX-XXXX","url":"https://<host>/approve","expiresInS":300}`.
  - `{"type":"console_auth_result","id":<uint32>,"status":"approved"|"denied"|"expired","user"?:"<displayName>","gates"?:[{"phone":"...","name":"...","assigned":<bool>},...]}` (on a `pending` unlinked bridge, approval also claims the bridge to the approving user and pushes `local_user_set`).
  - `{"type":"console_gate_assign_result","id":<uint32>,"ok":<bool>,"error"?:"<code>"}` — server re-checks `gate-admin` permission, updates assignment, and writes an audit log entry with the operator's identity.
- Only one console sign-in flow may be active at a time; unsolicited or mismatched `id` messages are ignored. No account password is ever typed at or sent to the bridge (`INV-29`).

### `DC-25` — Network HTTPS OTA Progress, Result & Rollback (`AD-42`, `RC-24`–`RC-26`, `INV-32`, Wave F12)
- `hello.features` includes `"ota"` when network OTA support is compiled in.
- **Same-host HTTPS pull (no URL on wire, no redirects):** `ota_start` (`RC-24`) carries only `releaseId` (`^[A-Za-z0-9_-]{1,64}$`), `version`, `boardVariant`, `sha256`, `size`, `otaToken`, and optional `pqSig`. The device builds `https://<serverHost>/api/bridge/v1/ota/<releaseId>` itself and sends `Authorization: Bearer <otaToken>`. Any `3xx` HTTP response is refused with `ota_redirect_refused`.
- **288-byte header & digest verification:** Before calling `esp_ota_begin()`, the device buffers at least the first `288` bytes of the response body and verifies `esp_app_desc_t` (`magic_word == 0xABCD5432` at offset `32` and `project_name == "dks-bridge-<boardVariant>"` at offset `80`). After streaming `size` bytes, it verifies the exact byte count and SHA-256 (`ota_sha256_mismatch`), then the ESP-IDF image format (`ota_verify_failed`). Builds configured to require signed updates also verify the RSA-3072 signature in this step (`ota_verify_failed`); the default build configuration does not enable this.
- **Device -> server `ota_progress`:** `{"type":"ota_progress","releaseId":"<id>","bytesWritten":<n>,"totalBytes":<n>,"percent":0..100}`, emitted through `text_pacer.c` whenever `percent` advances by `>= 10` percentage points or `>= 2 s` have elapsed since the previous frame (whichever comes first), plus a final `100%` frame.
- **Device -> server `ota_result`:** `{"type":"ota_result","releaseId":"<id>","ok":true,"version":"<ver>"}` before rebooting into `ESP_OTA_IMG_PENDING_VERIFY`, or `{"type":"ota_result","releaseId":"<id>","ok":false,"error":"<RC-13 ota_* code>"}` on failure or `ota_abort`.
- **Automatic rollback (`INV-32`):** A newly booted OTA image remains in `ESP_OTA_IMG_PENDING_VERIFY` until `welcome` is received. If it crashes or trips the Task Watchdog before `welcome`, the bootloader rolls back on reset; if it runs for `30` minutes without reaching `welcome`, firmware calls `esp_ota_mark_app_invalid_rollback_and_reboot()`.

### `DC-26` — Link State and Break-Glass Generation in `hello` and `status` (`AD-39`, `UD-F14`, `UD-F15`, Wave F10)
- Both `hello` (`DC-6`) and `status` (`DC-13`) carry `"linked": <bool>` (`bridge_cfg/linked == 1`) and `"localUserGen": <uint32>` (`0` when no break-glass credential has been persisted yet).
- `hello.features` includes `"local_auth"` when Protocomm Security 2 and `RC-22`/`RC-23` are compiled in.
- On every `welcome`, the server compares `hello.localUserGen` against its recorded generation and pushes `local_user_set` (`RC-23`) when they differ or when `localUserGen == 0`.
- When `linked == true`, `claimCodeHash` is omitted from `hello` (`DC-15`, `DC-27`).

---

## 5. Provisioning Contract (`PC-1` – `PC-21`)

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
  - **Unlinked write compatibility:** Unlinked GATT writes intentionally omit `BLE_GATT_CHR_F_WRITE_ENC` (using `BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_NOTIFY`) because Windows Chrome Web Bluetooth fails unbonded Just Works OS pairing with `Authentication failed`. NimBLE enables LE Secure Connections only with Just Works and no bonding (`ble_hs_cfg.sm_sc = 1`, `ble_hs_cfg.sm_sc_only = 1`, `ble_hs_cfg.sm_bonding = 0`, `ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT`).
  - **Post-link security:** When `linked == 0`, Control accepts `\n`-delimited JSON commands (`info`, `identify`, `configure`, `ota_begin`, `ota_finish`, `ota_abort`). Once `linked == 1` (Wave F10), plain JSON is rejected and every command must use Protocomm Security 2 (SRP6a 3072-bit + AES-256-GCM) framing (`PC-18`), which encrypts and authenticates commands end to end.
  - **Confidential initial Wi-Fi setup:** Operators who require radio confidentiality for initial Wi-Fi setup should use **USB-C UART0** (`PC-3`). Plain LAN HTTP rejects Wi-Fi fields (`field_not_allowed`); LAN Wi-Fi changes are only permitted inside a signed-in Security 2 session.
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
  "firmware": "1.7.0",
  "boardVariant": "p4-eth",
  "chipRev": "3.1",
  "keySource": "nvs_sw",
  "configured": true,
  "linked": false,
  "sec2Required": false,
  "identifying": false,
  "bleReason": null,
  "claimCode": "ABCD-EFGH",
  "features": ["local_setup_page", "admin"],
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
| `server.host` | `string` | Configured host with optional `:443`, or `""` when unconfigured |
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
| `serverHost` (bare host with optional `:443`, `DC-1`) | Yes | Yes (`UD-F5`) | Yes | Yes (also `server set <host>`) | Yes (`RC-7`, 300 s auto-revert trial) |
| `wifiSsid`, `wifiPass` | Yes (`p4-wifi6` only) | **No** (`field_not_allowed`; Wi-Fi passwords never travel over plain LAN HTTP) | **Yes (`p4-wifi6` only)** (AES-256-GCM encrypted, `PC-17`; `field_not_allowed` on `p4-eth`) | Yes (`p4-wifi6` only; `field_not_allowed` on `p4-eth`) | **No** (`LS-5`) |
| `wifiClear: true` (clears both; Wi-Fi driver uses `WIFI_STORAGE_RAM`) | Yes (`p4-wifi6` only) | **No** (`field_not_allowed`) | Yes (`p4-wifi6` only; `field_not_allowed` on `p4-eth`) | Yes (`p4-wifi6` only; `field_not_allowed` on `p4-eth`) | **No** (`LS-5`) |
| `ethUseStatic`, `ethIp`, `ethNetmask`, `ethGateway`, `ethDns` | Yes | Yes | Yes | Yes | Yes (`RC-7`, 300 s trial) |
| `hostname` (`1..32` chars of `[a-z0-9-]`, no leading/trailing `-`) | Yes | Yes | Yes | Yes | Yes (`RC-7`, 300 s trial) |
| `baudRate` | **Removed** | **Removed** | **Removed** | **Removed** (fixed `19200`, `UD-F4 = A`) | **Removed** (fixed `19200`, `UD-F4 = A`) |

- **Field validation rules:**
  - `serverHost`: Must satisfy `DC-1` host-only validation. Invalid host -> `invalid_server_host`.
  - `hostname`: `1..32` lowercase ASCII `[a-z0-9-]` (case-normalized to lowercase, no leading or trailing `-`). Invalid -> `invalid_hostname`.
  - `ethUseStatic`: `boolean`. When `true`, `ethIp`, `ethNetmask`, and `ethGateway` (plus optional `ethDns`) must be valid unicast IPv4 dotted quads with a contiguous netmask and gateway on the same subnet (`dks_ipv4_validate_static`). Invalid -> `invalid_ipv4`.
  - `wifiSsid` / `wifiPass` (`p4-wifi6` only on allowed carriers): `wifiSsid` `1..32` bytes; `wifiPass` `""` (open network) or `8..63` printable ASCII characters. Invalid -> `invalid_wifi`.
- **Success reply:**
  ```json
  {"ok":true,"op":"configure","configured":true,"restart":true}
  ```
- **Restart gate (`AD-38`, Task F3.10):**
  - Any `configure` that changes network settings, Wi-Fi, `hostname`, or `serverHost` schedules a software restart after `1.2 s` (`"restart": true`). The Local Claim Code survives this restart unchanged.
  - If a board session currently holds the serial port, a restarting `configure` is refused on every carrier with `session_open` (or `busy` if an RCT or pending restart is active) and nothing is saved.
  - Between an accepted restarting `configure` and the reboot 1.2 s later, new board sessions are refused with `session_ack` `busy` (`"reason":"restarting"`, `DC-11`).

### `PC-8` — Local Access and Triggers (`UD-F5`, `UD-F14`, `UD-F16`, `UD-F21`, `UD-F22`)
- **No button-press window:** LAN HTTP writes, embedded `GET /` setup, and USB-C UART0 commands require no button press (`UD-F5`, `UD-F22`).
- **Unlinked possession proof:** Proof of local possession while `linked == 0` is the `RTC_NOINIT_ATTR` Local Claim Code (`DC-15`) or USB-C console `login` (`AD-41`, Wave F11).
- **Bluetooth lifecycle (`p4-wifi6` only, `PC-19`):** Always on when `linked == 0`; when `linked == 1` (Wave F10), off while connected to the server and started after `600 s` offline, on console `ble start` (`CC-13`), or on an optional `CONFIG_DKS_EXT_BTN_GPIO` offline press. Compiled out on `p4-eth`.
- **Post-link authentication (Wave F10):** Once `linked == 1`, all LAN HTTP and BLE writes require a Protocomm Security 2 session (`PC-16` – `PC-20`, `INV-30`).

### `PC-9` — Local Resets (`UD-F4 = A`, `UD-F13` – `UD-F15`, `UD-F22`, `UD-F23`)
Because `GPIO35` (`BOOT`) is shared with Ethernet RMII `TXD1`, the primary local reset paths are the USB-C UART0 console commands **`reset-settings`** and **`factory-reset`** (`CC-14`, Wave F5), mirrored by optional 5 s / 15 s external button holds only when `CONFIG_DKS_EXT_BTN_GPIO >= 0`:
- **`reset-settings`:** Erases NVS namespace `bridge_cfg`, restores the server host to `CONFIG_DKS_DEFAULT_SERVER_HOST` (empty by default), clears the persisted backoff wait, rotates the Local Claim Code on next boot, and returns to open first-time setup while keeping the device identity key.
- **`factory-reset`:** Performs `reset-settings` and also erases NVS namespace `bridge_id`. On unlocked bench units (`keySource == "nvs_sw"`), a new P-256 keypair is generated on next boot; on locked production units (`keySource == "ecdsa_efuse"`), the hardware-sealed key in `BLOCK_KEY5` is permanent in eFuse and cannot be erased.
- **RAM-only Wi-Fi driver storage (`p4-wifi6`, Task F3.4):** `sdkconfig.defaults.wifi6` keeps `# CONFIG_WIFI_RMT_NVS_ENABLED is not set` and `main/wifi_mgr.c` sets `wifi_init_config_t.nvs_enable = 0` and calls `esp_wifi_set_storage(WIFI_STORAGE_RAM)` immediately after `esp_wifi_init()`, ensuring no Wi-Fi credentials are written to flash by the driver on either the ESP32-P4 host or the ESP32-C5 SDIO slave.

### `PC-10` — Private Key Non-Exportability (`INV-15`, `INV-35`)
The device private key is never readable or exportable over any provisioning carrier, console command, or server message. On locked production units (`keySource == "ecdsa_efuse"`), `BLOCK_KEY5` is additionally hardware read-protected in eFuse.

### `PC-11` — `configured` Device State Flag (`UD-F13`, `UD-F22`)
`configured` is an explicit boolean flag stored in NVS namespace `bridge_cfg`. A fresh or `reset-settings` bridge reports `"configured": false` and only dials if `CONFIG_DKS_DEFAULT_SERVER_HOST` is set (`UD-F13`). The first successful `configure` operation sets `configured = true`. The server's registration state is reported separately in `server.state` (`PC-5`).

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
| `invalid_server_host` | `400 Bad Request` | `serverHost` failed `DC-1` validation (`<host>[:443]`, no scheme or path) |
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

### `PC-16` — `linked` State Transitions and `info` Fields (`AD-39`, `INV-30`, `UD-F14`, `UD-F22`, Wave F10)
- NVS flag `bridge_cfg/linked` (`uint8_t`, default `0` = never linked / first-time setup; `1` = linked).
- **Transition `0 -> 1`:** Occurs **only** when a `local_user_set` (`RC-23`) has been persisted successfully; in the same step the RAM/`RTC_NOINIT_ATTR` Local Claim Code (`DC-15`) is zeroized (`dks_claim_code_zeroize()`). A `welcome` alone never sets `linked`, so `linked == 1` always implies a stored break-glass verifier. If the connection drops between the first `welcome` and `local_user_set`, the bridge remains in first-time setup and the server sends `local_user_set` on the next `welcome` (`localUserGen == 0` in `hello`, `DC-26`).
- **Transition `1 -> 0`:** Occurs only on console `reset-settings` / `factory-reset` (`CC-14`; or optional external button 5 s / 15 s holds when `CONFIG_DKS_EXT_BTN_GPIO >= 0`) or a full flash erase.
- **`info` fields (`PC-5`):** Always includes `"linked": <bool>` and `"sec2Required": <bool>` (`sec2Required == linked` on LAN HTTP and BLE), and includes `"claimCode"` **only** when `linked == false` (never on BLE).

### `PC-17` — LAN HTTP Protocomm Security 2 Endpoints (`AD-39`, `UD-F14`, `UD-F21`, `UD-F24`, Wave F10)
- Built on ESP-IDF v6.1.1 `protocomm` (`CONFIG_ESP_PROTOCOMM_SUPPORT_SECURITY_VERSION_2=y`; v0/v1 disabled). `protocomm_httpd_start()` is **not** called; `main/prov_http.c` registers its own handlers and invokes `protocomm_open_session()`, `protocomm_req_handle()`, and `protocomm_close_session()` on a LAN `protocomm_t` with no transport started.
- **Handler validation order:** `PC-14` (`Host`, absent-or-same-origin `Origin`, `X-DKS-Bridge: 1`, 4,096-byte body limit) -> lockout check (`auth_locked_out`, `PC-20`, before any SRP6a work) -> `Content-Type: application/octet-stream` check (else HTTP `415 unsupported_media_type`) -> `session=<u32>` cookie resolution -> `protocomm_req_handle()` -> reply with `Content-Type: application/octet-stream` and `Cache-Control: no-store`. Refusals return the JSON error body of `PC-15`.
- **Endpoints:**
  - `POST /api/prov/sec2/session`: SRP6a (`ESP_NG_3072` 3072-bit safe prime, SHA-512) 2-round handshake (`SessionData` / `Sec2Payload`: `S2SessionCmd0` -> `S2SessionResp0` -> `S2SessionCmd1` -> `S2SessionResp1`, patch version 1 with 8-byte random prefix + 32-bit incrementing GCM nonce counter).
  - `POST /api/prov/sec2/cmd`: Raw AES-256-GCM ciphertext + 16-byte tag carrying the JSON op contract (`info`, `identify`, `configure`, including `wifiSsid`, `wifiPass`, `wifiClear` on `p4-wifi6` only) and returning the encrypted JSON reply.
- **Post-link gating:** Once `linked == 1`, plain `POST /api/prov/cmd` returns HTTP `401` `{"ok":false,"error":"auth_required"}`. `GET /` and `GET /api/prov/info` remain readable without authentication (never exposing secrets or `claimCode`).
- **HTTP session binding (`Set-Cookie: session=<id>; HttpOnly; SameSite=Strict; Path=/api/prov/sec2`):**
  - **Fresh `Cmd0` rotation & busy guard:** A `Cmd0` starts a clean session with a new random ID and `Set-Cookie`. However, if an authenticated session is within its `300 s` idle timeout and the incoming `Cmd0` does not carry that session's cookie, the device answers HTTP `409` `busy` and leaves the active session untouched.
  - **Failed `Cmd1`:** Calls `protocomm_close_session()`, counts a LAN transport failure (`PC-20`), and answers HTTP `401` `sec2_auth_failed` with `Set-Cookie: session=; Max-Age=0; HttpOnly; SameSite=Strict; Path=/api/prov/sec2`.
  - **Expiry:** A `/sec2/cmd` without the current cookie or past the `300 s` idle timeout closes the session and answers HTTP `401` `sec2_session_expired` with the clearing cookie.
  - **Length guard (`> 16` bytes):** `/sec2/cmd` requires `inlen > 16` (at least 1 plaintext byte + 16-byte GCM tag) before `protocomm_req_handle()`, else HTTP `400` `sec2_invalid_payload`.
  - **Single flight & discard-on-error:** Clients send one `/sec2/cmd` at a time, never retry a `/sec2/cmd`, and discard the session key on any error; the device serializes `/sec2/cmd` per instance and closes the session on any decrypt or handler error.

### `PC-18` — BLE Protocomm Security 2 Framing (`p4-wifi6` / `CONFIG_DKS_ENABLE_WIRELESS=y` ONLY, Wave F10)
- Compiled out completely on `p4-eth`.
- On `p4-wifi6`, NimBLE GATT (`d9a40000-...`, `PC-2`) routes post-link Control writes into a dedicated BLE `protocomm_t` instance via `protocomm_open_session(pc_ble, conn_handle)` / `protocomm_req_handle()` / `protocomm_close_session()` (without calling `protocomm_ble_start()`).
- Once `linked == 1`, plain JSON writes to Control (`d9a40002-...`) are rejected with `auth_required`. Control accepts framed binary messages `[1-byte channel: 0x01=sec2/session, 0x02=sec2/cmd][2-byte BE length][payload]`, reassembled up to `2,048` bytes (handling 384-byte `S2SessionCmd0` over MTU 517 or ATT prepared writes).
- Channel `0x02` payloads `<= 16` bytes are refused with `sec2_invalid_payload` before `protocomm_req_handle()`. Single-flight and discard-on-error rules (`PC-17`) apply identically, and decrypted `0x02` payloads dispatch to `prov_mgr_handle_json(DKS_CARRIER_BLE_SEC2, ...)` (allowing `wifiSsid`, `wifiPass`, `wifiClear`).

### `PC-19` — Bluetooth Availability Lifecycle (`p4-wifi6` ONLY, `UD-F16`, `UD-F26 = B`, Wave F10)
- Compiled out completely on `p4-eth`.
- **Unlinked (`linked == 0`):** NimBLE (host-only over Hosted VHCI to `ESP32-C5-MINI-1U`) is on from boot, advertising `DKS-Bridge-XXXX` for first-time setup (`bleReason: "unlinked"`).
- **Linked (`linked == 1`):** Bluetooth is **off** while connected to the server (`welcome`).
  - **10-minute offline auto-start:** After `600 s` continuously without an authenticated `welcome`, Bluetooth starts automatically (`bleReason: "offline"`, Security 2 required).
  - **Manual offline start:** When offline, console `ble start` (`CC-13`; or optional external button short press when `CONFIG_DKS_EXT_BTN_GPIO >= 0`) starts Bluetooth immediately (`bleReason: "manual"`, Security 2 required).
  - **Auto-stop on reconnect:** On `welcome`, Bluetooth stops once any active BLE Security 2 session closes or after a `30 s` grace window.
- **Persistent host & advertising/connection gating (`UD-F26 = B`):** The Hosted BT controller and NimBLE host initialize once at boot and stay initialized; "off" calls `ble_gap_adv_stop()` and `ble_gap_terminate()` on any open connection, and "on" calls `ble_gap_adv_start()`.

### `PC-20` — Security 2 Idle Timeout, Credential Precedence & Brute-Force Backoff (`AD-39`, `UD-F14`, `UD-F15`, Wave F10)
- **300 s idle timeout:** Firmware tracks last activity per `protocomm_t` instance and calls `protocomm_close_session()` after `300 s` of inactivity (`sec2_session_expired`).
- **Dual credentials:** When online with an active `local_auth_grant` (`RC-22`), Security 2 uses the RAM-only single-use grant (cleared on first `SETUP_OK`, TTL expiry, or WS disconnect/reconnect). Otherwise, when a break-glass user is stored (`RC-23`), Security 2 uses the persisted NVS verifier. Credential swaps use `protocomm_unset_security` + `protocomm_set_security` under one mutex with one pending slot per instance (applied immediately when idle, deferred until session close/timeout when busy).
- **Per-transport failed-attempt backoff & lockout:** LAN HTTP and (`p4-wifi6`) BLE GATT count consecutive `Cmd1` failures independently (`PROTOCOMM_SECURITY_SESSION_EVENT` is not used). Exponential backoff (`1 s, 2 s, 4 s, 8 s, 16 s, 30 s`) and a `60 s` lockout (`auth_locked_out`) after `5` consecutive failures on that transport are checked before any request reaches `protocomm`; a successful handshake resets that transport's failure counter.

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
3. **`?serverHost=` query-string handoff (`Round 4 C-3 / G-8`):**
   - The DoorKing web app opens the setup page via top-level navigation to `http://<bridge-ip-or-host>/?serverHost=<encodeURIComponent(bridgeHost)>`.
   - On load, the page script:
     1. Reads the `serverHost` query parameter.
     2. Immediately strips the query string from the address bar via `window.history.replaceState(null, "", window.location.pathname)`.
     3. Ignores the parameter completely if `info.linked === true` (a linked bridge only changes settings inside a Security 2 session).
     4. Validates the host against `DC-1`. If invalid, ignores the value and displays `The link carried an invalid server address.`
     5. If valid, pre-populates the server host input and displays the target host via `.textContent`.
     6. **Never auto-submits:** the operator must explicitly click the Save button to apply the configuration.
4. **Untrusted string rendering safety:**
   - Because any host on the LAN can write `serverHost` or `hostname` while the bridge is unlinked (`UD-F5`), the setup page treats every string returned by `/api/prov/info` as untrusted and writes it strictly via `.textContent` or input `.value`.
5. **Unlinked and linked modes (`linked == false` vs `linked == true`):**
   - **Unlinked (`linked == false`):** Displays info including the unlinked `claimCode` (`XXXX-XXXX`). Submits `serverHost`, `hostname`, and Ethernet IPv4 DHCP/static settings via same-origin `POST /api/prov/cmd` (`X-DKS-Bridge: 1`). **Never renders or submits Wi-Fi credentials over plain HTTP** (`PC-7`, `INV-14`).
   - **Linked (`linked == true`, Wave F10):** Renders a local Security 2 sign-in form (username + server-issued one-time grant or offline break-glass secret) and runs the full 2-round Protocomm Security 2 handshake (`POST /api/prov/sec2/session`) and encrypted ops (`POST /api/prov/sec2/cmd`) using **pure-JS SHA-512 + AES-256-GCM (`patch_ver = 1` nonce counter) + native `BigInt` 3072-bit SRP6a (`ESP_NG_3072`) + `crypto.getRandomValues()`** without relying on `window.crypto.subtle` (unavailable on plain `http://` LAN IPs and `.local` hosts). Enforces single-flight `/sec2/cmd` requests and discard-on-error (`PC-17`). Once signed in, supports `info`, `identify`, and `configure` (including Wi-Fi fields when `features` includes `"wifi"`, hidden on `p4-eth`).
6. **Strict scope ceiling (`FW-1`, `LS-1`, `INV-36`):**
   - The local HTTP server exposes **only** provisioning. There is **no** local firmware/OTA upload, **no** AT-command HTTP endpoint, **no** local log viewer, **no** `/api/reboot` or `/api/factory-reset` HTTP endpoint, and **no** Wi-Fi SoftAP fallback.

---

## 6. Serial Console Contract (`CC-1` – `CC-9`, `CC-13`, `CC-14`)

### `CC-1` — Dedicated USB-C CH343P UART0 Port & DTR/RTS Rule (`UD-F20`, `UD-F24`, `PC-3`)
- **Port:** Dedicated **USB-C CH343P UART0** (`GPIO37` TX / `GPIO38` RX) at `115200 8N1` on both `p4-eth` and `p4-wifi6`. This port is physically and electrically separate from the ESP32-P4 USB 2.0 High-Speed OTG host port that connects to the `1A86:55D3` LoRa stick, and requires no external 3.3 V UART header adapter.
- **Multiplexed surface (`AD-18`):** Carries the boot log, the `Bridge ID:` and unlinked `Claim Code:` startup banner (`DC-3`, `DC-15`), the interactive human command line (`main/console.c`), and browser **Web Serial** NDJSON provisioning (`CC-4`).
- **DTR/RTS non-reset open rule (`Round 4 C-10`, `PC-3`):**
  - On both Waveshare ESP32-P4 boards, the CH343P's `RTS` line drives `EN` (chip reset) and `DTR` drives `GPIO35` (shared with Ethernet RMII `TXD1`).
  - Asserting `RTS` on port open resets the ESP32-P4 (dropping any active gate session), and holding `DTR` asserted while `RTS` is released pulls `GPIO35` low and corrupts Ethernet transmit traffic.
  - Every terminal and Web Serial client must de-assert **both `DTR` and `RTS`** (`false` / low) immediately upon opening the port and keep hardware flow control disabled:
    - **Terminal (`picocom`):** `picocom -b 115200 --noreset --lower-dtr --lower-rts /dev/ttyACM0`
    - **Raw POSIX (`stty`):** `stty -F /dev/ttyACM0 115200 cs8 -cstopb -parenb -crtscts -hupcl raw -echo`
    - **Web Serial (`web-ui/`):** `await port.setSignals({ dataTerminalReady: false, requestToSend: false })` immediately after `await port.open({ baudRate: 115200 })`.

### `CC-2` — Line Discipline (`AD-18`, `Round 2 R4-18`)
- **Echo suppression on `{` (NDJSON) and password prompts:**
  - Normal human command characters are echoed as typed, with Backspace (`0x08` or `0x7F`) editing the current line buffer.
  - Echo is completely suppressed during password entry (`setup-wifi`, `CC-7`) and on any line whose **first non-blank character is `{`** (`CC-4`). Because an NDJSON `configure` line can carry `wifiPass`, echoing it would expose the password in clear on UART0. The line reader holds back echoing leading spaces/tabs until the first non-blank character arrives: if that character is `{`, nothing on the line is echoed; otherwise, the held-back spaces and the character are echoed.
- **Line termination and length limit:**
  - CR (`\r`) or LF (`\n`) ends a line (CRLF pairs are coalesced so the trailing LF does not trigger an empty prompt).
  - Human command lines are limited to **at most `256` characters**; any human line exceeding `256` characters is discarded on line end and answered with `error: line_too_long`. (NDJSON lines starting with `{` accept up to `2,048` bytes before returning `{"ok":false,"error":"request_too_large"}`.)
- **Prompt and parsing:**
  - After each human command's output, the console prints the prompt `dks> `.
  - Command names are case-insensitive; tokens are separated by ASCII spaces (`console_parse.c`).

### `CC-3` — Shared Output Mutex, 5 ms Log Hook Wait, and Dialog Holdback (`AD-37`)
- **Single-line output mutex:** Log lines (`log_ring_vprintf` in `main/log_ring.c`) and console output share one mutex (`s_out_mutex`), held for at most one line at a time with no other locks taken inside it. Log lines and console output never interleave mid-line.
- **5 ms log-hook wait bound (`AD-37`):** When any task logs via `ESP_LOG*`, the log hook always records the formatted line into the 16 KiB RAM `log_ring` buffer and waits **at most `5 ms`** to acquire the UART0 output mutex. If the mutex is busy after `5 ms`, the hook skips UART0 output and increments the held-back log line counter (`diag_get_log_held_count()`). No logging task (including the USB host driver or WebSocket task) is ever blocked for more than `5 ms` by console output.
- **Interactive dialog holdback (`AD-37`):** Interactive dialogs (`setup-wifi` on `p4-wifi6`, `reset-settings` and `factory-reset` confirmations, `radio at` / `radio recover`, and `login` in Wave F11) never hold the output mutex while waiting for operator input or serial replies. Instead, they set the dialog-active flag (`log_ring_set_dialog_active(true)`); while set, all log lines go strictly to `log_ring` and increment the dialog's held-line counter. When the dialog finishes, the console clears the flag and prints `(N log lines held)` if `N > 0`.
- **`log on|off`:** `log off` stops live log output on UART0 while the 16 KiB `log_ring` continues recording every line; `log on` re-enables live UART0 log printing.

### `CC-4` — Web Serial NDJSON (`UD-F24`, `PC-3`)
- Any line whose first non-blank character is `{` is dispatched directly to `prov_mgr_handle_json(DKS_CARRIER_UART, ...)` (`info`, `identify`, `configure` with the UART0 field matrix of `PC-7`; no provisioning window and no local sign-in required).
- The response is emitted as a single JSON line terminated by `\n`, with no input echo and no `dks> ` prompt.
- Automated clients — including browser **Web Serial** in `web-ui/` connected directly to the board's USB-C CH343P UART0 port — ignore lines that do not begin with `{`.

### `CC-5` — Presence, Sessions, and Restart Gate (`AD-38`, `UD-F22`)
- **No provisioning window:** Physical access to USB-C UART0 is always active (`UD-F12`).
- **Active board session refusal (`session_open`):** Commands that restart the bridge (`restart`, `net dhcp`, `net static ...`, `net hostname ...`, `wifi off`, `setup-wifi`, `server set ...`, `server clear`, `reset-settings`, `factory-reset`) and every `radio` command except bare `radio` are refused while a board session holds the serial port (`SESSION`):
  ```text
  error: session_open: A board session is open; try again when it ends.
  ```
- **Active RCT / pending-restart refusal (`busy`, `AD-38`):** Commands that restart the bridge are also refused while a Radio Command Transaction (`RCT`) or a pending restart holds the gate:
  ```text
  error: busy: A radio command is running; try again in a few seconds.
  ```
  Nothing is written to NVS when a command is refused.
- *(Reserved; Wave F9 dropped)* While a stick firmware update holds `STICK`, restarting and `radio` commands are refused with `error: stick_update_active: A stick firmware update is running; try again when it ends.` (during the update) or `error: stick_replug_needed: Unplug the stick and plug it back in without pressing KEY.` (during the replug hold). `stick` and `stick cancel` remain accepted.

### `CC-6` — Command Table and `p4-eth` vs `p4-wifi6` Wireless Hiding (`UD-F4 = A`, `UD-F20` – `UD-F23`, `CC-13`, `CC-14`)

| Command | Availability | Effect and Reply |
|---|---|---|
| `help` | Both (`p4-eth`, `p4-wifi6`) | Lists commands available on this compiled board variant |
| `id` | Both | Prints `Bridge ID: xxxx-xxxx-xxxx-xxxx` |
| `claim-code` | Both | Prints active `RTC_NOINIT_ATTR` Crockford Base32 `XXXX-XXXX` claim code while `linked == 0`, or linked notice when `linked == 1` (`CC-13`) |
| `status` | Both | Prints firmware, `boardVariant`, `chipRev`, `keySource`, `linked`, uptime, reset reason, identity-init reason (`D-6`), active link, IPv4 mode/address, server host/stage/state, serial ready and fixed `19200` baud, USB VID:PID, `radio` state, profile verified flag, internal/PSRAM heap minimums, crash summary if present (`AD-26`, auto-erased after display), and held-back log line count (`AD-37`) |
| `net` | Both | Shows Ethernet IPv4 mode (`dhcp` or `static`), static IPv4 parameters, and `hostname` |
| `net dhcp` | Both | Saves DHCP mode; prints `Saved. Restarting in 2 s.` and restarts via `dks_restart()` |
| `net static <ip> <netmask> [<gateway> [<dns>]]` | Both | Validates static IPv4 values (`dks_ipv4_validate_static`); saves; prints `Saved. Restarting in 2 s.` and restarts |
| `net hostname <name>` | Both | Validates `1..32` chars of `[a-z0-9-]`; saves; prints `Saved. Restarting in 2 s.` and restarts |
| `wifi` | `p4-wifi6` only | Shows configured SSID, `password set: yes/no`, and RSSI when connected (compiled out and hidden when `!CONFIG_DKS_ENABLE_WIRELESS`) |
| `wifi off` | `p4-wifi6` only | Clears Wi-Fi credentials in `bridge_cfg` (driver holds no flash copy, `WIFI_STORAGE_RAM`); restarts (hidden on `p4-eth`) |
| `setup-wifi` | `p4-wifi6` only | Interactive dual-band 2.4/5 GHz scan and RAM-only test join (`CC-7`; hidden on `p4-eth`) |
| `ble start` | `p4-wifi6` only | Starts BLE immediately when `linked == 1` and offline, Security 2 required (`CC-13`; hidden on `p4-eth`) |
| `server` | Both | Prints configured server host or `(not configured)` |
| `server set <host[:443]>` | Both | Stages the `DC-1` server host. Save and restart to apply. |
| `server clear` | Both | Stages replacing the server host with `CONFIG_DKS_DEFAULT_SERVER_HOST` (empty by default). Save and restart to apply. |
| `radio` | Both | Prints `radio` state (`ok`, `busy`, `unknown`), fixed serial speed (`19200`), and `profile: verified\|unverified` |
| `radio at <cmd> [<cmd> ...]` | Both | Runs one Radio Command Transaction (RCT) with `1..8` grammar-checked commands fitting the `20,000 ms` budget (`CC-8`, `RC-9`) |
| `radio recover` | Both | Runs one RCT with `0` commands (`+++\r\n` entry + `AT+EXIT\r\n` exit) to recover from `"unknown"` / `radio_command_mode` |
| `reset-settings` [`--yes`] | Both | Replaces 5 s BOOT hold: checks restart gate, confirms `RESET`, erases `bridge_cfg`, clears `RTC_NOINIT_ATTR` state, preserves identity key, restarts (`CC-14`) |
| `factory-reset` [`--yes`] | Both | Replaces 15 s BOOT hold: checks restart gate, confirms `FACTORY-RESET`, erases `bridge_cfg` + `bridge_id` (warns if `ecdsa_efuse` is immutable), clears `RTC_NOINIT_ATTR` state, restarts (`CC-14`) |
| `restart` | Both | Checks restart gate (`AD-38`); prints `Restarting.` and reboots |
| `log on\|off` | Both | Enables or disables live log output on UART0 (`CC-3`) |
| `login` *(Wave F11, `UD-F19`)* | Both | Device-code sign-in over the server WebSocket (`CC-11`), followed by the ANSI VT100 arrow-key gate picker menu (`CC-12`) |
| `stick` / `stick cancel` *(reserved; Wave F9 dropped)* | Both | Shows or cancels a local LoRa stick firmware update (`CC-10`, `RC-16`, `RC-18`) |

- **Compile-time wireless hiding on `p4-eth` (`UD-F21`):** `console_parse.c` takes `bool wireless_enabled` (`true` when `CONFIG_DKS_ENABLE_WIRELESS=y` on `p4-wifi6`, `false` on `p4-eth`), and `main/console.c` guards Wi-Fi and BLE command handlers with `#ifdef CONFIG_DKS_ENABLE_WIRELESS`. On `p4-eth`, `wifi`, `wifi off`, `setup-wifi`, and `ble start` are omitted from `help` and rejected with `error: unknown_command: ...`.
- **Removed legacy commands (`UD-F4 = A`, `UD-F12`):** `server use <1|2>`, `radio baud`, `--from`, `serial baud`, and `radio raw` are removed.
- **Error format:** Human console errors are printed as `error: <code>: <sentence>` using the canonical error codes of `PC-15` and `RC-13`.

### `CC-7` — `setup-wifi` Interactive Walkthrough (`p4-wifi6` / `CONFIG_DKS_ENABLE_WIRELESS=y` ONLY, `UD-F21`)
1. Prints `Scanning...` and performs a dual-band 2.4 GHz / 5 GHz scan via `esp_wifi_remote` + `esp_hosted` on the onboard `ESP32-C5-MINI-1U`, listing up to 20 networks sorted by RSSI:
   ```text
   <n>  <ssid>  <rssi> dBm  <auth>
   ```
   Non-printable SSID bytes are escaped as `\xNN`.
2. Prompts: `Choose a network [1-N], r = rescan, m = enter a name, q = quit:`
3. Prompts: `Password (hidden; leave empty for an open network):` with UART0 echo disabled. Accepts `8..63` printable ASCII characters, `64` hexadecimal digits, or empty for an open network.
4. Attempts a test join for up to `20 s` (`wifi_mgr_try_join`) while Ethernet remains up. Because the Wi-Fi driver runs with `WIFI_STORAGE_RAM` (Task F3.4), the test join never writes credentials to flash on either chip. If the test join fails, prompts: `Could not join: <reason>. Save anyway? [y/N]`.
5. On save, writes the SSID and password to NVS `bridge_cfg`, zeroizes the password buffer in RAM, prints `Saved WiFi "<ssid>". Restarting in 2 s.`, and reboots via `dks_restart()`.
- Every prompt times out after `60 s` with `Cancelled.`, and both the `60 s` input waits and `20 s` join wait are sliced into `<= 5 s` intervals to feed the 30 s Task Watchdog (`D-7`).

### `CC-8` — `radio` Console Output and Refusal Messages
When `s_default_profile` in `components/dks_core/src/at_profile.c` is verified and a Radio Command Transaction succeeds:
```text
Entering command mode... confirmed.
> AT+PWR=22
< OK
Leaving command mode... confirmed. Radio back in stream mode.
```
- Stick replies are printed verbatim (up to `256` bytes per command, or `1,024` bytes for `AT+HELP`).
- Refusal and failure lines follow exact canonical wording:
  - **Profile unverified (default `s_default_profile.verified = false`, `AD-17`):**
    `error: radio_profile_unverified: AT control is disabled until the radio's replies are verified on the bench.`
  - **Quiet-line pre-check failed (`Section 2.5`):**
    `error: radio_line_busy: The serial line is not quiet, or a board session was cut short less than a minute ago. Nothing was written. Try again in a minute.`
  - **Entry reply unconfirmed:**
    `error: radio_no_entry_reply: The radio did not confirm command mode; it may be in command mode now. Run 'radio recover'.`
  - **Bootloader update mode (`3F 3E` bytes seen):**
    `error: radio_update_mode: Radio stick is in firmware update mode; reflash it on a computer at 115200 8N1, then plug it back in.`
  - **Silence after an AT command (no `AT+EXIT` sent, `INV-12`):**
    `error: radio_no_reply: The radio stopped answering. Nothing more was written, and the radio may still be in command mode. Run 'radio recover'.`

### `CC-9` — Secrets Hygiene (`UD-F22`, `INV-15`, `INV-35`)
- Only `setup-wifi` (`p4-wifi6`) and NDJSON `configure` accept a Wi-Fi password; neither echoes it on UART0 or writes it to `log_ring`.
- NDJSON lines starting with `{` are never echoed (`CC-2`).
- No console command ever reads, prints, or exports the P-256 private key (`PC-10`).
- While `linked == 0`, the `RTC_NOINIT_ATTR` Local Claim Code (`XXXX-XXXX`) is written directly to UART0 (`DC-15`, `CC-13`) and is never written into the `log_ring` buffer returned by `logs_get` (`RC-12`).

### `CC-11` — `login` Device-Code Sign-In (`AD-41`, `INV-29`, `UD-F19`, Wave F11)
- Allowed whenever `welcome` is active (`pending`, `unassigned`, and `assigned` server states). On a `pending` (`linked == 0`) bridge, approving the code claims the bridge to the approving user and assigns a gate in one flow (`DC-24`).
- If `welcome` is not active (offline), `login` prints:
  ```text
  Offline: server sign-in unavailable (local settings still work without sign-in)
  ```
  and returns to `dks> `.
- When online, `login` enables the dialog-active holdback flag (`AD-37`, suspending live UART0 logs), sends `console_auth_start` (`DC-24`), and waits up to `15 s` in `<= 5 s` watchdog-safe slices for `console_auth_challenge`.
- On challenge, prints:
  ```text
  Approve sign-in in your DoorKing app or browser:
    URL:  https://<host>/approve
    Code: XXXX-XXXX
  Waiting for approval (300 s)... press Ctrl-C or Esc to cancel.
  ```
- Polls UART0 in `<= 5 s` watchdog-safe slices for `Ctrl-C` (`0x03`) or `Esc` (`0x1B`) to cancel locally while waiting for `console_auth_result`.
- On `denied` or `expired`, prints the status, clears the dialog-active flag (printing `(N log lines held)` if `N > 0`), and returns to `dks> `. On `approved`, prints `Signed in as <user>.` and enters the gate picker menu (`CC-12`). No account password is ever prompted for or typed at UART0 (`INV-29`).

### `CC-12` — ANSI VT100 Arrow-Key Gate Picker Menu (`AD-41`, `UD-F19`, Wave F11)
- Implemented in pure-C `components/dks_core/src/console_menu.c` over raw UART0 bytes (`uart_read_bytes`; ESP-IDF `linenoise` consumes arrow keys internally and is not used).
- Renders a GRUB-style menu using standard VT100 sequences (`ESC[7m` reverse-video highlight for the selected row, `ESC[0m` reset, `ESC[2J`/`ESC[H` redraw), showing each gate's index (`1..N`), name, phone, and `[current]` marker if already assigned.
- **Keys:** `ESC [ A` or `ESC O A` (Up), `ESC [ B` or `ESC O B` (Down), `CR`/`LF` (Enter to confirm), `Esc` / `q` / `Ctrl-C` (cancel), plus **numeric `1..N` + Enter fallback** for dumb terminals without ANSI arrow keys.
- **Lone `Esc` disambiguation (`R5-14`):** After an `ESC` byte (`0x1B`), the parser waits `80 ms` (`50..100 ms` window) for a following `[` or `O`. If none arrives within the timeout, `ESC` is treated as cancel; otherwise the CSI/SS3 sequence is parsed and unknown final bytes are ignored.
- On selection, sends `console_gate_assign` (`DC-24`), waits up to `15 s` in `<= 5 s` slices for `console_gate_assign_result`, prints `Assigned to "<name>" (<phone>). Audit logged.` (or `error: <code>`), clears the dialog-active flag, and prints `(N log lines held)` (`CC-3`).

### `CC-13` — `claim-code` and `ble start` Commands (`UD-F21`, `UD-F22`, `DC-15`, `PC-19`)
- **`claim-code`** (both `p4-eth` and `p4-wifi6`):
  - When `linked == 0`, prints `Claim Code: XXXX-XXXX` directly to UART0 (bypassing `log_ring`).
  - When `linked == 1`, prints `Bridge is already linked; claim code cleared. Run 'reset-settings' to unlink.`
- **`ble start`** (`p4-wifi6` / `CONFIG_DKS_ENABLE_WIRELESS=y` ONLY; compiled out and hidden on `p4-eth`):
  - When `linked == 1` and offline, starts NimBLE over Hosted VHCI immediately without waiting for the `600 s` offline timer (`PC-19`, Security 2 required) and prints `Bluetooth recovery started (Security 2 required).`
  - When `linked == 0`, prints `Bluetooth is already active for first-time setup.`
  - When `linked == 1` and connected to the server, prints `Connected to server; offline Bluetooth recovery is not needed.`

### `CC-14` — `reset-settings` and `factory-reset` Commands (`UD-F22`, `UD-F23`, `PC-9`, `INV-30`, `INV-35`)
Replace the legacy 5 s and 15 s BOOT button holds on Waveshare ESP32-P4 boards where `GPIO35` (`BOOT`) is shared with Ethernet RMII `TXD1`. Both commands check the restart gate first (`AD-38`, failing with `session_open` or `busy` before prompting or erasing NVS) and either prompt interactively with a `60 s` watchdog-safe timeout (`<= 5 s` slices) or accept `--yes` for scripted bench use:
- **`reset-settings` [`--yes`]:**
  - Interactive prompt: `Type RESET to erase settings (keeps identity key): `
  - On confirmation, erases NVS namespace `bridge_cfg`, restores the host to `CONFIG_DKS_DEFAULT_SERVER_HOST`, and generates a fresh Local Claim Code on next boot. Preserves the device identity key, prints `Settings erased. Restarting.`, and reboots.
- **`factory-reset` [`--yes`]:**
  - Interactive prompt: `Type FACTORY-RESET to erase settings and software identity key: `
  - On confirmation, erases NVS namespaces `bridge_cfg` and `bridge_id`, clears the `RTC_NOINIT_ATTR` record, and reboots via `dks_restart()`.
  - On unlocked bench units (`keySource == "nvs_sw"`), a new P-256 key pair and `deviceId` are generated on next boot (`generated_nvs_erased`).
  - **Locked production immutability warning (`keySource == "ecdsa_efuse"`, `INV-35`):** Because the hardware-sealed P-256 private key in eFuse `BLOCK_KEY5` cannot be erased or modified, `factory-reset` wipes all NVS settings and prints:
    ```text
    Warning: hardware ECDSA eFuse key in BLOCK_KEY5 is immutable; NVS settings erased, hardware identity unchanged. Restarting.
    ```

*(Note: `CC-10` is reserved; Wave F9 stick firmware updates dropped 2026-12-27.)*

---

## 7. Radio Command Transactions (RCT) & `RC-9` AT Grammar

### 7.1 Serial Owner Token (`AD-16`, `INV-11`)
- **Single owner state:** `main/usb_serial_host.c` maintains one owner enum `s_owner` with values **`NONE`**, **`SESSION`**, and **`RCT`** (plus `STICK` reserved; Wave F9 dropped) and a nonzero monotonic `uint32_t` token counter guarded by `s_dev_mutex` and spinlock `s_stats_lock`.
- **Non-blocking acquire and token-checked writes:**
  - `usb_serial_host_acquire(owner, &token)` attempts `s_dev_mutex` with `0` wait, returning `session_open` if `SESSION` owns the port or `busy` if no stick is ready, `RCT` owns the port, or `s_dev_mutex` is contended.
  - `usb_serial_host_write(token, data, len, timeout_ms)` verifies under `s_dev_mutex` that `token` matches the active owner token before performing a USB CDC-ACM bulk transfer.
  - `usb_serial_host_release(token)` invalidates the token under `s_stats_lock` without blocking; if a blocking USB write is currently in flight under `s_dev_mutex`, it sets `release_pending = true` so the writer finishes the transfer and clears ownership cleanly upon exit.
- **Lock-free USB RX callback (`AD-16`, `AD-37`, `D-53`):**
  - In `usb_host_cdc_acm`, RX callbacks and TX completions run on the same `cdc_acm_client_task`. `handle_rx` inspects `s_owner` under spinlock `s_stats_lock` only — never taking a blocking mutex and never calling `ESP_LOG*` — routing incoming bytes to the session ring when `s_owner == SESSION`, to the RCT receive buffer when `s_owner == RCT`, or discarding them when `s_owner == NONE`.
- **Mutual exclusion with board sessions (`DC-11`):**
  - If the server sends `{"type":"session","state":"open","id":<int>}` while `s_owner == RCT` (or while the stick is latched in update mode or a restart is pending), the bridge replies `{"type":"session_ack","id":<int>,"state":"busy","reason":"radio_command"|"radio_update_mode"|"restarting"}`.

### 7.2 Fail-Closed AT Profile Gate (`AD-17`)
- Stick reply strings (`entry_reply`, `already_in_at_reply`, `ok_reply`, `err_reply`, `exit_reply`), supported query names (`query_names`, `query_count`), `verified`, and `bench_id` live in `s_default_profile` in `components/dks_core/src/at_profile.c` (pre-populated from `USB-TO-LoRa-HF-B-V1_2.bin` analysis with `verified = false`, `bench_id = NULL` until bench check `B-2` confirms on hardware).
- Until bench check `B-2` confirms the stick's live replies at `19200 8N1` and sets `.verified = true` + `.bench_id`:
  - `"radio_at"` is omitted from `hello.features` (`DC-6`);
  - Every `radio at`, `radio recover`, `radio_at`, and `radio_recover` request fails closed in pre-check step 1 with `radio_profile_unverified` before acquiring the serial port or writing any byte.
- `dks_at_profile_validate()` rejects any profile where `verified` is false, `bench_id` is empty, `entry_reply` is empty or a partial prefix of `"+++\r\n"`, `already_in_at_reply` echoes `+++`, `ok_reply`/`err_reply`/`exit_reply` is empty, or `query_names`/`query_count` is invalid. Exact `"+++\r\n"` `entry_reply` (matching `USB-TO-LoRa-HF-B` V1.2) is accepted only when paired with a non-empty, non-echo `already_in_at_reply` (`"\r\nERROR\r\n"`) so `at_txn.c` can prove AT mode with a second `"+++\r\n"` probe before writing any `AT+...` bytes.

### 7.3 20,000 ms Time Budget (`Section 2.4`, `RC-4`)
Checked before acquiring the serial port or writing any byte:
- **Entry window:** `1,500 ms` max for the exact entry reply + `300 ms` post-reply silence = **`1,800 ms`** (plus **`1,800 ms`** — `1,500 ms` probe + `300 ms` silence — for the second `"+++\r\n"` confirm probe when `entry_reply == "+++\r\n"`).
- **Per-command window (`0..8` commands):**
  - Standard commands: **`1,000 ms`** max each.
  - Multi-line commands (`AT+VER`, `AT+HELP`): **`2,000 ms`** max each (completing after `200 ms` of trailing silence).
- **Exit window:** **`1,000 ms`** max for the exit reply + **`4,500 ms`** post-exit reboot settle (`4.0 s` GD32F103 bootloader TIM2 boot window + `500 ms` app/SX1262 startup margin) = **`5,500 ms`**.
- **Budget formula:**
  ```text
  7,300 ms [+ 1,800 ms if echo-confirm] + sum(cmd_max_ms[0..n-1]) <= 20,000 ms
  ```
  - Up to 8 one-second commands fit under both profiles (`15,300 ms` non-echo, `17,100 ms` echo-confirm).
  - Multi-line commands (`2,000 ms` each): up to 6 fit under a non-echo profile (`19,300 ms`; 7 rejected at index 6), and up to 5 fit under the default `"+++\r\n"` echo-confirm profile (`19,100 ms`; 6 rejected at index 5).
- **No mid-RCT cut:** Once started, no overall timer cuts an RCT mid-flight (so the Exit step is never skipped due to a global timeout), and the restart gate (`AD-38`, `INV-28`) defers timer/reset restarts until the RCT finishes.

### 7.4 Pre-Checks and Quiet-Line Rule (`Section 2.5`, `INV-12`)
Why pre-checks are mandatory: in stream mode, every byte written to the stick goes over the air to the gate DIN radio and into the Series 30 board. A Series 30 relay command is a single ASCII letter (`M`, `P`, `R`, or `T`) followed by 3 mask bytes (`packRelays`), requiring no handshake or master code. Every `AT+<X>...\r\n` command contains `T` followed by 3 bytes (for example, `AT+PWR=22\r\n` contains `T`, `+`, `P`, `W`), and if a prior session was cut short right after sending a relay letter (`M`/`P`/`R`/`T`), even `+++\r\n` (`2B 2B 2B 0D 0A`, where third byte `0x2B` has bit `0x20` = relay 0 set) could complete an unfinished relay command.

Every RCT evaluates these pre-checks in order before writing a single byte:
1. **Profile verified (`AD-17`):** `dks_at_profile_validate(dks_at_profile_default())` returns `true` (`s_default_profile.verified = true`, replies populated, and `bench_id` set), else `radio_profile_unverified`.
2. **Stick present:** USB serial device (`1A86:55D3`) is enumerated and open, else `serial_unavailable`.
3. **Grammar allow-list (`RC-9`):** All commands (`0` for `radio recover` / `radio_recover`, `1..8` for `radio at` / `radio_at`) pass `dks_at_grammar_check`, else `radio_command_rejected` (with `index`).
4. **20,000 ms budget (`Section 7.3`):** Total worst-case time `<= 20,000 ms`, else `radio_command_rejected` (with `index`).
5. **Not in bootloader update mode:** Stick is not flagged with `update_mode = true`, else `radio_update_mode`.
6. **Quiet-line pre-check (`radio_line_busy`):** All three quiet conditions must hold simultaneously:
   - **`10,000 ms` idle:** Zero bytes received from the stick and zero session bytes written to the stick in the last `10 s`.
   - **`60,000 ms` since any cut session:** No session has ended abnormally (WebSocket disconnect during an open session, close-drain truncation/dropped bytes, or `serial_write_timeout`) within the last `60 s`.
   - **`60,000 ms` since stick open:** The USB stick has been continuously open for at least `60 s` (after a bridge boot or USB re-attach, the bridge assumes a session could have been cut short just before the reset).
7. **Acquire owner token (`AD-16`):** `usb_serial_host_acquire(RCT, &token)` succeeds, else `session_open` (if `SESSION` holds the port) or `busy`.

### 7.5 RCT State Machine (`at_txn.c`, `INV-12`)
1. **Enter (`+++\r\n` -> Exact Entry Reply + `300 ms` Silence):**
   - Flush RX buffer, mark `rct_in_progress = true` in `RTC_NOINIT_ATTR` (`radio` reported as `"busy"` in live `status`), and write `+++\r\n` (`2B 2B 2B 0D 0A`, no guard time).
   - Collect RX bytes for up to `1,500 ms`.
   - **`3F 3E` Update-Mode Detection (`WF-1`):** Holding `KEY` during the 4 s boot window erases app flash and enters bootloader update mode at `115200 8N1`, so a `19200 8N1` bridge normally sees framing garbage or silence and returns `radio_no_entry_reply`. The `3F 3E` (`?>`) latch stays as a fail-closed safeguard: if received bytes start with `3F 3E`, firmware writes nothing more, sets `radio = "unknown"`, latches `update_mode = true` in `RTC_NOINIT_ATTR`, releases `RCT`, and returns `radio_update_mode`. All subsequent RCTs and E220 operations return `radio_update_mode` and all `session open` requests return `session_ack` `busy` (`"reason":"radio_update_mode"`). Unplugging and replugging clears only the bridge's software latch, not erased flash — recovery requires reflashing the stick on a computer at `115200 8N1`.
   - **Exact Entry Confirmation + `300 ms` Silence:** Entry succeeds (`state = IN_AT`) **only** when the bytes received within `1,500 ms` equal the profile's exact `entry_reply` (or exact `already_in_at_reply`) as the **first and only** bytes since `+++\r\n`, and **zero additional bytes** arrive during the `300 ms` silence window following the complete reply (even if the reply arrived split across multiple USB bulk IN packets). When `entry_reply` equals `"+++\r\n"` (real `USB-TO-LoRa-HF-B` V1.2 behavior) and the first probe matched `entry_reply` rather than `already_in_at_reply`, that first echo must also be followed by `300 ms` of silence before firmware writes `"+++\r\n"` a second time (never `AT+...`) and requires `already_in_at_reply` (`"\r\nERROR\r\n"`) + `300 ms` silence, rejecting queued trailing bytes and passive loopbacks before any AT command is sent.
   - **Unconfirmed Entry (`radio_no_entry_reply`):** If zero bytes arrive within `1,500 ms`, any unexpected byte arrives before or after the entry reply, only a partial reply arrives by `1,500 ms`, or any byte arrives during the `300 ms` silence window, firmware writes nothing more (never `AT+EXIT\r\n`), sets `radio = "unknown"`, releases `RCT`, and returns `radio_no_entry_reply`.
2. **Commands (`state == IN_AT` only):**
   - For each command `i` (`0..n-1`), write `<CMD>\r\n` and read up to `1,000 ms` (`2,000 ms` with `200 ms` trailing silence for `AT+VER` and `AT+HELP`), capturing up to `256` bytes (`1,024` bytes on the UART0 console for `AT+HELP`).
   - **Recognized reply (`OK` or profile error line):** Record `results[i] = {command, reply, ok}` and continue to the next command (or step 3 after the last command).
   - **Unrecognized non-empty reply:** Because the stick answered with bytes, it is still in AT command mode; record `ok = false` for command `i`, skip any remaining commands, and proceed immediately to step 3 (**Exit**).
   - **Silence-Without-Exit Safety Rule (`INV-12`, `Round 2 R4-3`):** If a command times out with **zero bytes received** (complete silence), the bridge cannot rule out that the command reset the stick or dropped it back into transparent stream mode. Because `AT+EXIT\r\n` contains `T`, `+`, `E`, `X` (`0x2B, 0x45, 0x58`, where `0x58` has bit `0x40` = relay 1 set), writing `AT+EXIT\r\n` into stream mode could actuate relay 1 on the gate board. Firmware **stops immediately without writing `AT+EXIT\r\n`**, sets `radio = "unknown"`, releases `RCT`, and returns `radio_no_reply` (along with the partial `results` collected up to the silent step).
3. **Exit (`AT+EXIT\r\n` + `4,500 ms` Settle):**
   - Write `AT+EXIT\r\n` once, wait up to `1,000 ms` for the profile's `exit_reply` (`"EXIT\n\r\nOK\r\n"`), and then wait `4,500 ms` while discarding RX bytes as the stick executes `NVIC_SystemReset()` and clears the GD32F103 bootloader's 4.0 s boot window back into stream mode.
   - **Exit reply confirmed:** `exitConfirmed = true`, `radio = "ok"`.
   - **No exit reply:** `exitConfirmed = false`, `radio = "unknown"`. Firmware **never** sends `AT+EXIT\r\n` a second time (if the stick already returned to stream mode, a second `AT+EXIT\r\n` would go over the air). Deliberate recovery is a new 0-command RCT (`radio recover` / `radio_recover`), which re-runs all pre-checks and confirms `+++\r\n` entry first.
4. **Release & Unplug Recovery:**
   - Every exit path clears `rct_in_progress` in `RTC_NOINIT_ATTR` and releases the `RCT` owner token.
   - If the USB stick is unplugged during any step, the RCT aborts with `usb_disconnected`; because unplugging power-cycles the bus-powered stick into stream mode, `update_mode` is cleared and `radio` resets to `"ok"`.

### 7.6 `RC-9` — AT Command Grammar Allow-List (`UD-F4 = A`, `at_grammar.c`)
Shared by UART0 console `radio at` (`CC-8`) and server `radio_at` (`RC-5`):
- **Normalization & character set:** Input is trimmed of leading/trailing spaces, converted to uppercase ASCII, and checked to be `1..48` characters of `[A-Z0-9+=?",]` with no `\r` or `\n`. Firmware appends `\r\n` when writing.
- **Strict allow-list forms (`Round 2 R4-9`):** A command is accepted **only** if it matches one of three forms:
  1. **Set form (`AT+<NAME>=<value>`):** `<NAME>` is in the table below and `<value>` is within its allowed range/literal.
  2. **Query form (`AT+<NAME>?`):** `<NAME>` is a settable parameter in the table below or `BAUD` (`AT+BAUD?`), and the verified profile (`at_profile.c`) marks that parameter as supporting queries (`U-18`).
  3. **Bare form (`AT+<NAME>`):** Allowed for **`AT+VER`** and **`AT+HELP`** only.
- Everything else — including any command listed by the stick's own `AT+HELP` that is not in the table below — is rejected before any byte is written with `radio_command_rejected` (and `index` on `radio_at`).

| Parameter (`<NAME>`) | Allowed Set Form (`AT+<NAME>=<value>`) | Query Form (`AT+<NAME>?`) | Notes |
|---|---|---|---|
| `SF` | `7..12` | Yes (when in profile) | LoRa spreading factor |
| `BW` | `0..2` | Yes (when in profile) | Bandwidth: `0` = 125 kHz, `1` = 250 kHz, `2` = 500 kHz |
| `CR` | `1..4` | Yes (when in profile) | Coding rate (`1` = 4/5 .. `4` = 4/8) |
| `PWR` | `10..22` | Yes (when in profile) | TX power in dBm |
| `NETID` | `0..255` | Yes (when in profile) | 1-byte (`uint8_t`) network ID (verified in `USB-TO-LoRa-HF-B-V1_2.bin`) |
| `LBT` | `0..1` | Yes (when in profile) | Listen-before-talk (`0` = off, `1` = on) |
| `MODE` | `1` only | Yes (when in profile) | `1` = transparent stream mode only (`2` packet / `3` relay refused) |
| `TXCH`, `RXCH` | `0..81` | Yes (when in profile) | TX and RX channel index (`850 + ch` MHz -> `850..931 MHz`; US ISM `52..78`) |
| `RSSI` | `0` only | Yes (when in profile) | `0` = off only (`1` would append hex `-rssi` bytes to the Series 30 stream) |
| `ADDR` | `0..65535` | Yes (when in profile) | Node address |
| `KEY` | `0` only | Yes (when in profile) | Must stay `0` — non-zero `AT+KEY` pads TX frames to 16-byte AES-128-CBC blocks and emits all padding bytes to UART on RX, corrupting Series 30 framing |
| `COMM` | `"8N1"` only | Yes (when in profile) | Framing fixed to `"8N1"` |
| `VER`, `HELP` | **Refused** (bare form `AT+VER` / `AT+HELP` only) | **Refused** | `2,000 ms` command budget each |
| `BAUD` | **Refused (`UD-F4 = A`)** | **Query-only (`AT+BAUD?`)** | Bridge is fixed at `19200 8N1`; changing stick baud would lose the stick |
| `EXIT`, `+++` | **Refused** | **Refused** | Owned exclusively by the RCT state machine |
| `ATE` | **Refused** | **Refused** | Toggles AT command echo; echo expectation is fixed by `at_profile.c` |
| `ALLP` | **Refused** | **Refused** | Composite parameter write that also changes baud and mode |
| `RESTORE` | **Refused** | **Refused** | Resets stick to factory `115200` baud, losing communication with the bridge |
| `REBOOT`, `PORT` | **Refused** | **Refused** | Resets stick or changes serial port routing outside the RCT state machine |

### 7.7 `RTC_NOINIT_ATTR` Radio State Record (`radio_state.c`, `UD-F6 = B`)
`components/dks_core/src/radio_state.c` and `main/radio_txn.c` persist the radio state record across software restarts in `RTC_NOINIT_ATTR` memory guarded by a magic constant and CRC-32:

| Event / Reset Type | `radio` State After Event | `rct_in_progress` | `update_mode` |
|---|---|---|---|
| **Power-on reset (`ESP_RST_POWERON`)** | `"ok"` | `false` | `false` |
| **Software / watchdog / panic reset** with valid CRC and `rct_in_progress == false` | Restores saved `"ok"` or `"unknown"` | `false` | Restores saved `update_mode` |
| **Software / watchdog / panic reset** with invalid CRC **or** `rct_in_progress == true` | `"unknown"` (reset interrupted an RCT) | `false` | Restores saved `update_mode` if CRC valid, else `false` |
| **RCT running** | Live `status` reports `"busy"` (`DC-13`) | `true` in RTC record | `false` |
| **RCT sees `3F 3E` on entry** | `"unknown"` | `false` | `true` (blocks sessions and RCTs until USB unplug) |
| **RCT unconfirmed entry / silence / unconfirmed exit, or session forwards `+++\r\n` (`DC-14`)** | `"unknown"` (informational; does not block board sessions) | `false` | `false` |
| **RCT confirmed `AT+EXIT\r\n` reply** | `"ok"` | `false` | `false` |
| **USB stick unplugged (`usb_disconnected`)** | `"ok"` (bus-powered stick power-cycles on unplug) | `false` | `false` |
| **Console `reset-settings` or `factory-reset` (`CC-14`)** | Cleared before reboot -> boots as `"ok"` | `false` | `false` |

### 7.8 Hardware & `KEY` Button Safety Notes (`UD-F4 = A`, `U-30`, `B-2`)
- **Pre-configure both radios to `19200 8N1` on a PC (`UD-F4 = A`):** The USB LoRa stick ships at `115200 8N1` and the gate DIN unit (`SX1262-LoRa-DTU-HF`) ships at `RS485 9600 8N1`. Both units must be configured on a PC to `19200 8N1` transparent stream mode (`AT+MODE=1`, `AT+COMM="8N1"`, `AT+RSSI=0`, `AT+KEY=0`) before installation. `9600` baud and raw AT console mode (`radio raw`) are not supported.
- **Far gate DTU is local-serial only:** The gate DTU never parses AT commands over RF; radio parameter changes require matching updates on the gate DTU on site.
- **USB LoRa stick `KEY` button:** Holding `KEY` during the **4 s boot window** immediately erases app flash and enters bootloader update mode at `115200 8N1` (so a `19200 8N1` bridge normally sees framing garbage or silence and returns `radio_no_entry_reply`; the `3F 3E` latch stays as a fail-closed safeguard). Holding `KEY` **`>= 1 s` while the app is running** factory-resets the stick to `115200 8N1`, losing communication with the `19200 8N1` bridge. Unplugging and replugging clears only the bridge's software latch, not erased flash; recovery from erased flash requires reflashing the stick on a computer at `115200 8N1`.
- **Gate DTU `KEY` button at the gate:** After boot, a **short tap** cycles the DTU between `RS485`, `RS232`, and `RS422`, and a **long hold** factory-resets the DTU to `RS485 9600 8N1`. Either action cuts RS-232 communication with the DoorKing gate board until reconfigured on site.
- **Stick firmware updates:** Stick firmware cannot be updated through the bridge; update the stick on a computer away from the gate (`DC-22` and `RC-15`–`RC-21` are reserved; Wave F9 dropped 2026-12-27).

---

## 8. Remote Administration Contract (`RC-1` – `RC-14`, `RC-22` – `RC-26`)

### `RC-1` — Envelope (`AD-19`)
- **Server request:** `{"type":"admin","id":<int 1..2147483647>,"op":"<op>", ...fields}`.
- **Device response (success):** `{"type":"admin_result","id":<same>,"ok":true, ...}`.
- **Device response (failure):** `{"type":"admin_result","id":<same>,"ok":false,"error":"<RC-13 code>"[, "field":"<name>"][, "index":<int>]}`.

### `RC-2` — Server State Gate
Every `admin` op requires the authenticated server state to be `unassigned` or `assigned`; otherwise the device replies `{"ok":false,"error":"not_registered"}`.

### `RC-3` — Concurrency and Session Rules (`AD-28`, `AD-38`)
- **Single in-flight request:** Only one `admin` request may be in flight at a time, guarded by an `in_flight` flag from acceptance until `admin_result` is handed to the outgoing text pacer. A second concurrent request receives `busy` immediately.
- **Session exclusivity:** While a board serial session is active, ops marked *No session* (`config_set`, `radio_at`, `radio_recover`, `restart`, and Wave F12 `ota_start`) are refused with `session_open`. Read-only ops (`status_get`, `config_get`, `logs_get`) continue to work during a session.
- **RCT & restart gate:** While a console-initiated RCT holds the serial port or a restart is pending, `config_set` and `restart` receive `busy` (`AD-38`). While any RCT is running, an incoming `session open` receives `session_ack` `busy` (`DC-11`).

### `RC-4` — Size and Timing Limits (`DC-10`)
- **Frame limit:** Both `admin` requests and `admin_result` responses are capped at **4,096 bytes**; the device trims variable text fields (`logs_get.text`, `radio_at` replies) so the serialized JSON fits within 4,096 bytes.
- **`radio_at` limits:** At most **8 commands** of at most **48 characters** each, with at most **256 bytes** of reply per command, fitting inside the **20,000 ms** RCT time budget (allowing at most five 2-second commands such as `AT+VER` and `AT+HELP` in one request under the default echo-confirm profile, or six under a non-echo profile; see Section 7.3).
- **Timeouts:** The device responds within **25 s**; the server timeout is **30 s**.

### `RC-5` — Operations Table

| Op | Request Fields | Result (`ok: true`) | No Session | Restarts |
|---|---|---|---|---|
| `status_get` | — | `RC-6` fields | No | No |
| `config_get` | — | `hostname`, `ethUseStatic`, `ethIp`, `ethNetmask`, `ethGateway`, `ethDns`, `serverHost`, `configured` (plus `wifiSsid`, `wifiPassSet` on wireless variants) | No | No |
| `config_set` | Any of `hostname`, `ethUseStatic`, `ethIp`, `ethNetmask`, `ethGateway`, `ethDns`, `serverHost` (`DC-1` form) | `{"restarting":true,"trial":true,"trialSeconds":300}` or `{"applied":true,"restarting":false,"trial":false}` | Yes | Yes |
| `radio_at` | `{"commands":["AT+...", ...]}` | `{"entered":true,"results":[{"command","reply","ok"}],"exitConfirmed":<bool>,"radio":"ok"\|"unknown"}` | Yes | No |
| `radio_recover` | — | `{"entered":true,"exitConfirmed":<bool>,"radio":"ok"\|"unknown"}` | Yes | No |
| `restart` | — | `{"restarting":true}`, then restarts after `500 ms` | Yes | Yes |
| `logs_get` | `{"since":<uint32>,"max":1..2048}` | `{"since","next","lost":<bool>,"text"}` | No | No |
| `local_auth_grant` *(Wave F10, `RC-22`)* | `{"grantId","saltB64","verifierB64","ttlS"}` | `{"grantId","expiresInS"}` | No | No |
| `local_user_set` *(Wave F10, `RC-23`)* | `{"username","saltB64","verifierB64","generation"}` | `{"generation","linked":true}` | No | No |
| `ota_start` *(Wave F12, `RC-24`, `RC-26`)* | `{"releaseId","version","boardVariant","sha256","size","otaToken","pqSig"?}` | `{"accepted":true,"releaseId"}` | Yes | Yes (after verify) |
| `ota_status` *(Wave F12, `RC-25`)* | — | `{"state","releaseId"?,"version"?,"percent","bytesWritten","totalBytes","lastResult"?}` | No | No |
| `ota_abort` *(Wave F12, `RC-25`)* | `{"releaseId"?}` | `{"aborted":true}` | No | No |

- **Failed radio ops:** An `admin_result` with `ok: false` for `radio_at` or `radio_recover` still includes `radio` (post-attempt state), `exitConfirmed` (when exit was attempted), and `results` collected up to the failure (`radio_at`). A failed AT entry returns `ok: false` with `radio_no_entry_reply`.
- **E220 write confirmation:** `e220_write` returns the read-back settings, or `e220_readback_failed` if the radio accepted the write but could not confirm its settings. The write may have taken effect.

### `RC-6` — `status_get` Fields
- **Device & security:** `firmware`, `idf`, `boardVariant` (`"p4-eth"` \| `"p4-wifi6"`), `chipRev`, `keySource` (`"ecdsa_efuse"` \| `"nvs_sw"`), `features`, `flashEncryptionEnabled` (`bool`), `nvsEncrypted` (`bool`), `uptimeS`, `resetReason`, `crash` (`null` or `{"task","pc"}` from the core dump summary, auto-erased after first display).
- **Memory & stacks:** `heap {"internalFree","internalMinFree","psramFree"}` and `stacks {<task>: <high-water bytes>}`.
- **Network:** `network {"link","ethLinkUp","ipv4Mode","ipv4","gateway","dns"}` plus `wifiSsid` and `wifiRssi` on `p4-wifi6` (`CONFIG_DKS_ENABLE_WIRELESS=y`) only.
- **Server & serial:** `server {"host","state"}` and `serial {"ready","baud":19200,"usbVid","usbPid","rxBytes","txBytes","dropped"}`. USB IDs are hexadecimal strings when connected and `null` when disconnected. `hello`, `status_get`, and local `info` advertise `serverHost` in `features`.
- **Radio, config & clock:** `radio {"state","profileVerified","lastResult"}`, `config {"configured","linked","lastChange":"none"|"committed"|"reverted"}`, and `clock {"floorSet","lastServerTimeAt"}`.

### `RC-7` — `config_set` 300 s Auto-Revert Trial (`AD-20`, `UD-F5`)
Covers network settings, `hostname`, and `serverHost`:
1. The device saves the previous network values and host in NVS (`prev_net`), sets `trial=1`, replies `{"ok":true,"restarting":true,"trial":true,"trialSeconds":300}`, and restarts.
2. After booting with `trial=1`, receiving `welcome` within **300 s** commits the change (`lastChange="committed"`).
3. Otherwise, the device restores `prev_net` (including the previous host), sets `lastChange="reverted"`, and restarts.
- A power loss during the trial restarts the 300 s timer. Local provisioning changes (`BLE`, `LAN`, `UART0`) do not run as a trial.

### `RC-8` — Retired (`UD-F4 = A`)
`serial_baud_set` is retired; the bridge communicates with the LoRa stick exclusively at `19200 8N1`.

### `RC-9` — AT Command Grammar
Shared with console `radio at` (`CC-8`); see Section 7.6.

### `RC-10` — `radio_recover` (`UD-B7 = A`)
Runs a 0-command RCT (`+++\r\n` entry + `AT+EXIT\r\n` exit) to recover a stick left in AT command mode back to transparent stream mode. Never triggered automatically.

### `RC-11` — `restart` (`AD-38`)
Passes through the `dks_restart` gate (refused with `session_open` or `busy` per `RC-3`), opens no local provisioning window, preserves any persisted back-off wait, replies `{"ok":true,"restarting":true}`, and restarts after `500 ms`.

### `RC-12` — `logs_get` Paging & Secret Hygiene (`UD-F22`)
- `since` is a `uint32` byte sequence number since boot (`0` means oldest available). `lost: true` indicates `since` is older than the 16 KiB `log_ring` buffer.
- `next` is the next byte sequence number to request; invalid UTF-8 bytes are replaced with `?`.
- `log_ring` never stores Wi-Fi passwords, private keys, nonces, signatures, `otaToken`, or plaintext `claimCode`.

### `RC-13` — Canonical Error Codes
`not_registered`, `busy`, `session_open`, `unknown_op`, `invalid_request`, `invalid_field` (with `field`), `radio_profile_unverified`, `radio_command_rejected` (with `index`), `radio_no_entry_reply`, `radio_no_reply`, `radio_line_busy`, `radio_update_mode`, `serial_unavailable`, `usb_disconnected`, `save_failed`, `internal_error`; plus Wave F10 `invalid_sec2_params` and Wave F12 `ota_in_progress`, `ota_invalid_release`, `ota_variant_mismatch`, `ota_redirect_refused`, `ota_download_failed`, `ota_sha256_mismatch`, `ota_verify_failed`, `ota_rollback_pending`, `ota_not_active`. (`RC-15`–`RC-21` stick-update codes remain reserved; Wave F9 dropped.)

### `RC-14` — Extensions
Local-auth and break-glass ops (`local_auth_grant`, `local_user_set`) are added in Wave F10 (`RC-22`, `RC-23`), and network OTA ops (`ota_start`, `ota_status`, `ota_abort`) in Wave F12 (`RC-24`–`RC-26`). Builds prior to those waves return `unknown_op`.

### `RC-15` – `RC-21` — Stick Firmware Update Contract *(Reserved — Wave F9 Dropped 2026-12-27)*
`RC-15` through `RC-21` (together with `DC-22` and console `CC-10` `stick` / `stick cancel`) are **reserved**; Wave F9 was dropped (`2026-12-27`) after static analysis proved the Waveshare GD32F103 bootloader erases app flash on entry and never emits `3F 3E 01 0A` unprompted (`INV-20`, `UD-F3`). Update the USB LoRa stick on a computer away from the gate (`B-22`); any `stick_update_*` op returns `unknown_op`:
- **`RC-15` (Reserved):** Scope, gating (`CONFIG_DKS_STICK_UPDATE_VERIFIED`), `"stick_update"` capability flag in `hello.features`, and refusal of restarting/radio ops with `stick_update_active` or `stick_replug_needed`.
- **`RC-16` (Reserved):** Admin operations `stick_update_info`, `stick_update_begin`, `stick_update_data`, and `stick_update_cancel`.
- **`RC-17` (Reserved):** Unsolicited device-to-server `{"type":"stick_update",...}` progress and completion event.
- **`RC-18` (Reserved):** Stick update state machine (`idle`, `receiving`, `armed`, `writing`, `release_check`, `replug_needed`) and timeouts.
- **`RC-19` (Reserved):** Stick update result and error codes (`stick_update_disabled`, `stick_update_active`, `stick_replug_needed`, `stick_update_writing`, `no_ready_line`, `write_timeout`, `bad_ack`, `usb_disconnected`, `cancelled`).
- **`RC-20` (Reserved):** Compiled-in allow-list table of official Waveshare `.ws` stick firmware images (`USB-TO-LoRa-HF-B-V12`, `USB-TO-LoRa-HF-V12`, `USB-TO-LoRa-LF-B-V12`, `USB-TO-LoRa-LF-V12`) with exact byte sizes and SHA-256 digests.
- **`RC-21` (Reserved):** Post-update `release_check` replug verification and restoration of the fixed `19200 8N1` stream interface.

### `RC-22` — `local_auth_grant` (`AD-39`, `UD-F14`, Wave F10)
- **Request:** `{"grantId":"<1..64 printable ASCII>","saltB64":"<base64 of 16..32 bytes>","verifierB64":"<base64 of 384-byte SRP6a verifier>","ttlS":30..600}` (`ttlS` optional, default `300`).
- **Reply:** `{"ok":true,"grantId":"<grantId>","expiresInS":<ttlS>}` (or `{"ok":false,"error":"invalid_sec2_params"}` on invalid base64, decoded lengths, `grantId`, or `ttlS`).
- **Behavior:** Stored in **RAM only** (never written to NVS). At most one active online grant at a time; a new grant replaces any previous unused grant. Single-use: invalidated immediately when one Security 2 session completes `SETUP_OK`, when `ttlS` expires, or on WebSocket disconnect/reconnect.

### `RC-23` — `local_user_set` (`AD-39`, `INV-31`, `UD-F15`, `UD-F22`, Wave F10)
- **Request:** `{"username":"<1..32 printable ASCII>","saltB64":"<base64 of 16..32 bytes>","verifierB64":"<base64 of 384-byte SRP6a verifier>","generation":<uint32 >= 1>}`.
- **Reply:** `{"ok":true,"generation":<uint32>,"linked":true}` (or `{"ok":false,"error":"invalid_sec2_params"}` on invalid base64, decoded lengths, `username`, or `generation == 0`).
- **Behavior:** Persisted atomically in NVS namespace `bridge_cfg` (`lu_user`, `lu_salt`, `lu_ver`, `lu_gen`, encrypted via `nvs_keys` on locked production units) and, in the same NVS commit, sets `bridge_cfg/linked = 1` and zeroizes the RAM/`RTC_NOINIT_ATTR` Local Claim Code (`DC-15`). This is the only place `linked` becomes `1` (`PC-16`). If a break-glass Security 2 session is active when `local_user_set` arrives after reconnect, the new verifier is queued and installed once the session closes or times out (`PC-20`).

### `RC-24` — `ota_start` (`AD-42`, `DC-25`, `RC-26`, Wave F12)
- **Request:** `{"releaseId":"<^[A-Za-z0-9_-]{1,64}$>","version":"<1..64 printable ASCII>","boardVariant":"p4-eth"|"p4-wifi6","sha256":"<64 lowercase hex>","size":<288..4194304>,"otaToken":"<1..256 printable ASCII>","pqSig"?:{"alg":"<string>","keyId":"<string>","sigB64":"<string>"}|null}`.
- **Reply:** `{"ok":true,"accepted":true,"releaseId":"<releaseId>"}` on acceptance (starts asynchronous HTTPS download), or `{"ok":false,"error":"<code>"[,"field":"<name>"]}`:
  - `invalid_field` (`"field":"boardVariant"`) if `boardVariant` is missing, non-string, or not `"p4-eth"` / `"p4-wifi6"`.
  - `ota_variant_mismatch` if `boardVariant` names the other board variant (checked before any URL construction or HTTPS request).
  - `ota_in_progress`, `ota_rollback_pending`, `ota_invalid_release`, `session_open`, `busy`, or `invalid_field`.
- **Reserved `pqSig` slot (`Option B`):** Optional `pqSig` metadata object (`{alg, keyId, sigB64}` or `null`) is validated structurally and reserved for future stateless post-quantum signatures.

### `RC-25` — `ota_status` & `ota_abort` (`AD-42`, `DC-25`, Wave F12)
- **`ota_status`:**
  - **Request:** `{"type":"admin","id":<id>,"op":"ota_status"}` (allowed while a gate session is open).
  - **Reply:** `{"ok":true,"state":"idle"|"downloading"|"verifying","releaseId"?:<string>,"version"?:<string>,"percent":0..100,"bytesWritten":<uint32>,"totalBytes":<uint32>,"lastResult"?:<string>}`.
- **`ota_abort`:**
  - **Request:** `{"type":"admin","id":<id>,"op":"ota_abort","releaseId"?:<string>}`.
  - **Reply:** `{"ok":true,"aborted":true}` (cancels active transfer and emits `ota_result` `ok:false`, `error:"ota_aborted"`), or `ota_not_active` / `invalid_field` (`"field":"releaseId"`).

### `RC-26` — Dual-Variant OTA Safety & Hardware Identity in `status_get` (`UD-F20`, `UD-F23`, `DC-27`, Wave F12)
- `status_get` includes `boardVariant` (`"p4-eth"` | `"p4-wifi6"`), `chipRev`, `keySource` (`"ecdsa_efuse"` | `"nvs_sw"`), and `features`, and omits `wifiSsid` / `wifiRssi` on `p4-eth`.
- Dual-variant OTA protection operates at two layers: (1) `ota_start` rejects any mismatched `boardVariant` with `ota_variant_mismatch` before dialing HTTPS, and (2) the downloader verifies `esp_app_desc_t.project_name` (`"dks-bridge-p4-eth"` or `"dks-bridge-p4-wifi6"`) at offset `80` in the first `288` bytes before calling `esp_ota_begin()`.

