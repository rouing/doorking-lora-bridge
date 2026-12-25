# Bench Verification Checklist (`B-1` – `B-39`)

Hardware verification procedures for the DoorKing RS-232-over-LoRa bridge firmware on Waveshare ESP32-P4 Rev 3.x targets (`ESP-IDF v6.1.1`).

---

## 1. Hardware Variants & Prerequisites

### 1.1 Supported Boards (`ESP32-P4` Rev 3.x, `chipRev >= 3.0`)

| Variant | Board Model | Ethernet | Wireless (`Wi-Fi 6` + `BLE 5`) | USB 2.0 HS OTG (LoRa Stick Host) | USB-C Console (`UART0`) |
|---|---|---|---|---|---|
| `p4-eth` | Waveshare `ESP32-P4-POE-ETH` | Internal EMAC + IP101GRI RMII (`CRS_DV=28..MDIO=52`, `REF_CLK=50`, `PHY_RST=51`, addr `1`) + PoE | None (`CONFIG_DKS_ENABLE_WIRELESS=n`) | 4-pin **MX1.25-to-USB-A female cable** (`peripheral_map = BIT0`) | Dedicated USB-C CH343P (`GPIO37` TX / `GPIO38` RX, `115200 8N1`) |
| `p4-wifi6` | Waveshare `ESP32-P4-NANO-WIFI6-DB` | Internal EMAC + IP101GRI RMII (`CRS_DV=28..MDIO=52`, `REF_CLK=50`, `PHY_RST=51`, addr `1`) | Onboard `ESP32-C5-MINI-1U` (ECO2+) over 4-bit SDIO slot 1 (`D0=14..D3=17`, `CLK=18`, `CMD=19`, `RST=54`, external antenna on `-1U`) | Onboard **Type-A USB 2.0 HS OTG** receptacle (`peripheral_map = BIT0`) | Dedicated USB-C CH343P (`GPIO37` TX / `GPIO38` RX, `115200 8N1`) |

### 1.2 Fixed Serial Rate & Hardware Invariants

- **Fixed `19200 8N1` serial rate (`UD-F4 = A`):** The bridge opens the Waveshare `USB-TO-LoRa-HF` stick (`VID 0x1A86`, `PID 0x55D3`) exclusively at `19200 8N1`. Both the USB LoRa stick (factory default `115200`) and the gate-side `SX1262-LoRa-DTU-HF` DIN unit (factory default `RS485 9600 8N1`) must be configured to **`19200 8N1` in stream mode (`AT+MODE=1`)** on a PC before field installation. `9600` baud is not supported.
- **No mandatory runtime BOOT button or RGB LED (`UD-F22`, `INV-30`):** On both Waveshare ESP32-P4 boards, `GPIO35` is wired to the BOOT button and to RMII `TXD1`. Runtime firmware never polls `GPIO35` and includes no `led_strip` driver. Optional external header pins (`CONFIG_DKS_EXT_BTN_GPIO`, `CONFIG_DKS_EXT_LED_GPIO`) default to `-1` (disabled) with a compile-time `#error` guard blocking all RMII and reserved pins. First-time claiming uses the local 8-character Crockford Base32 claim code (`XXXX-XXXX`), and local resets use the USB-C `UART0` console commands `reset-settings` and `factory-reset`.
- **USB-C CH343P `DTR`/`RTS` rule (`PC-3`, `B-39`):** On both boards, the CH343P auto-download circuit routes `RTS` to `EN` and `DTR` to `GPIO35` (`RMII TXD1`). Always open the console port with `DTR` and `RTS` de-asserted (`picocom --noreset --lower-dtr --lower-rts`, or Web Serial `setSignals({dataTerminalReady: false, requestToSend: false})` immediately after `open()`). Asserting `RTS` resets the bridge; asserting `DTR` with `RTS` released pulls `GPIO35` low and corrupts Ethernet transmit.
- **Zero eFuses burned on bench units (`INV-33`):** Bench units run with software P-256 keys (`keySource: "nvs_sw"`) and unencrypted NVS (`nvsEncrypted: false`), burning **0 eFuses**. Production eFuse lock-down (`Wave F13`, `B-38`) runs only on dedicated production hardware after explicit owner go-ahead.

---

## 2. Radio & Field Safety Rules

### 2.1 Mandatory Rule for Every Step That Writes `+++` or AT Text (`R4-23`, `INV-12`)

> **First condition: the DIN unit is switched off or the board is disconnected.**

In stream mode, the USB LoRa stick transmits every byte written to it over the air. Every `AT+...` command begins with `T` followed by at least three bytes—matching the byte shape of a DoorKing Series 30 relay command (`T` + 3 mask bytes, which requires no master code).

Therefore, for **`B-2`**, **`B-3`**, **`B-4`**, **`B-14`** (`radio_at` with hardware attached), **`B-15`** (`M5`), the rate-setting step of **`B-16`**, and **`B-17` through `B-22`**: **the DIN unit is switched off or the board is disconnected** before the first byte is written.

### 2.2 Stick & DTU `KEY` Button Hazards (`U-30`)

- **USB LoRa Stick (`USB-TO-LoRa-HF`) `KEY` 3 s window:**
  - Holding `KEY` **within 3 s of power-on** places the stick into firmware update mode (`115200 8N1`). If a stick is plugged into the bridge while in update mode, `radio recover` detects the `3F 3E` reply, sets `radio` to `radio_update_mode`, and refuses all sessions until the stick is unplugged and plugged back in without pressing `KEY`.
  - Holding `KEY` **more than 3 s after power-on** factory-resets the stick, reverting its serial interface rate to `115200 8N1` and breaking the `19200 8N1` bridge serial link until reconfigured.
- **Gate DIN Radio (`SX1262-LoRa-DTU-HF`) `KEY` hazards:**
  - **Short tap after boot:** Cycles the DTU physical serial port through `RS485 -> RS232 -> RS422`. A single tap moves the DTU off `RS-232` and cuts communication with the DoorKing gate board.
  - **Long hold (> 3 s after boot):** Factory-resets the DTU back to `RS485 9600 8N1`, cutting communication with the gate board until reconfigured on site.
  - **Hold within 3 s of power-on:** Enters firmware update mode.

---

## 3. Summary Tracking Table

| ID | Category | Summary | Gate / Wave | Status (`[ ] Pass` / `[ ] Fail`) |
|---|---|---|---|---|
| `B-1` | Core Hardware & USB | CH343 enumeration over ESP32-P4 USB 2.0 HS OTG (`p4-eth` MX1.25 cable & `p4-wifi6` Type-A) at `19200 8N1` | Wave F1 / F4 | `[ ] Pass` `[ ] Fail` |
| `B-2` | Radio AT & RCT | Stick replies to `+++\r\n` and AT commands at `19200 8N1`; populate `at_profile.c` | Wave F5 (`AD-17`) | `[ ] Pass` `[ ] Fail` |
| `B-3` | Radio AT & RCT | Over-the-air check of `+++\r\n` on DIN unit serial monitor (board disconnected) | Wave F5 | `[ ] Pass` `[ ] Fail` |
| `B-4` | Radio AT & RCT | End-to-end RCT at `19200 8N1`, `radio_line_busy` refusal, and `radio_update_mode` detection | Wave F5 | `[ ] Pass` `[ ] Fail` |
| `B-5` | Local Provisioning | `p4-wifi6` BLE connection & writes without OS pairing (Web Bluetooth, Android, Windows) over Hosted VHCI | Wave F3 | `[ ] Pass` `[ ] Fail` |
| `B-6` | Local Provisioning | LAN HTTP (`GET /`, `/api/prov/info`, `/api/prov/cmd`), Host/Origin/header guards, mDNS | Wave F3 | `[ ] Pass` `[ ] Fail` |
| `B-7` | Runtime & Memory | RISC-V stack high-water marks, internal/PSRAM heap, bootloader `< 0x10000`, 64 KiB ELF coredump | Wave F4 | `[ ] Pass` `[ ] Fail` |
| `B-8` | Core Hardware & GPIO | Optional external button/LED GPIOs (`-1` default no-poll; non-RMII test pins) | Wave F3 / F4 | `[ ] Pass` `[ ] Fail` |
| `B-9` | Wire & TLS | `sim-server.mjs` wire conformance: combined `101`+`challenge`, Nagle latency, back-offs, credits, pacer | Wave F2 | `[ ] Pass` `[ ] Fail` |
| `B-10` | Wire & TLS | Expired cert refused, not-yet-valid cert accepted, real server chain (`CROSS_SIGNED_VERIFY`), clock floor cap | Wave F7 | `[ ] Pass` `[ ] Fail` |
| `B-11` | First Boot & Flash | Unlocked bench first boot (`0` eFuses burned, `nvs_sw`), USB-C UART0 `idf.py flash -a`, DIO boot, Wi-Fi wipe | Wave F1 / F3 | `[ ] Pass` `[ ] Fail` |
| `B-12` | Runtime & Resilience | Task watchdog, USB hot-plug race, `RTC_NOINIT_ATTR` survival across restart/panic/WDT, 64 KiB coredump | Wave F4 / F5 | `[ ] Pass` `[ ] Fail` |
| `B-13` | Wireless (`p4-wifi6`) | `setup-wifi` 2.4/5 GHz scan, wrong-password reason, join, failover, declined join leaves 0 credentials | Wave F3 / F5 | `[ ] Pass` `[ ] Fail` |
| `B-14` | Remote Admin | Remote admin via simulator (`status_get`, `config_set` 300 s trial/revert, `restart`, `logs_get`, `radio_at`) | Wave F6 | `[ ] Pass` `[ ] Fail` |
| `B-15` | Radio Link | Server-side radio link measurements `M1`–`M7` over Linux `rs232` at `19200 8N1` | Section 7 Wave 0 | `[ ] Pass` `[ ] Fail` |
| `B-16` | Stick Update (Gate) | **Listen-only** stick update-mode check (writes nothing, `INV-20`); decides whether conditional Wave F9 is built | **Gates Wave F9** | `[ ] Pass` `[ ] Fail` |
| `B-17` | Stick Update (F9) | *[Conditional Wave F9]* Bridge stick update on spare HF-B stick (`USB-TO-LoRa-HF-B-V12.ws` -> `Ver1.2`) | Conditional Wave F9 | `[ ] Pass` `[ ] Fail` |
| `B-18` | Stick Update (F9) | *[Conditional Wave F9]* Record stick AT settings and interface rate before and after update | Conditional Wave F9 | `[ ] Pass` `[ ] Fail` |
| `B-19` | Stick Update (F9) | *[Conditional Wave F9]* Stick update failure paths, cancellation, unplug, restart hold, half-written recovery | Conditional Wave F9 | `[ ] Pass` `[ ] Fail` |
| `B-20` | Stick Update (F9) | *[Conditional Wave F9]* Stick variant identification (`USB descriptors`, `AT+VER`, `AT+HELP`) | Conditional Wave F9 | `[ ] Pass` `[ ] Fail` |
| `B-21` | Stick Update (F9) | *[Conditional Wave F9]* DIN unit RS-232 capture during `B-16`, `B-17`, `B-19`: zero image bytes cross the air | Conditional Wave F9 | `[ ] Pass` `[ ] Fail` |
| `B-22` | Stick Update (Client) | Client-side stick updater on real hardware (`Section 7 Wave 12`) with all DTUs powered off | Section 7 Wave 12 | `[ ] Pass` `[ ] Fail` |
| `B-23` | Runtime & Soak | 30-minute bidirectional serial soak with concurrent console `status` and logging | Wave F4 / F8 | `[ ] Pass` `[ ] Fail` |
| `B-24` | Radio AT & RCT | Gate board incomplete relay-command timeout (`1..120 s`) to verify/adjust 60 s RCT hold-off | Wave F5 (`AD-17`) | `[ ] Pass` `[ ] Fail` |
| `B-25` | Security 2 (F10) | LAN HTTP Protocomm Security 2 end-to-end, idle expiry (`300 s`), 5-failure lockout (`60 s`) | Wave F10 | `[ ] Pass` `[ ] Fail` |
| `B-26` | Security 2 (F10) | `p4-wifi6` BLE Security 2 end-to-end (`S2SessionCmd0` 384 B over MTU 517, SRP6a latency) | Wave F10 | `[ ] Pass` `[ ] Fail` |
| `B-27` | Security 2 (F10) | `p4-wifi6` BLE lifecycle & 20+ offline/online cycles over Hosted VHCI without resetting ESP32-C5 | Wave F10 | `[ ] Pass` `[ ] Fail` |
| `B-28` | Security 2 (F10) | Break-glass offline local user reveal, Security 2 sign-in, reconnect auto-reroll, `reset-settings` | Wave F10 | `[ ] Pass` `[ ] Fail` |
| `B-29` | Console (F11) | USB-C UART0 console `login` device-code challenge and VT100 arrow-key gate menu | Wave F11 | `[ ] Pass` `[ ] Fail` |
| `B-30` | Network OTA (F12) | HTTPS OTA via `sim-server.mjs`: download, SHA-256 + image-format verify (+ RSA-3072 on signed-update builds), 3xx refusal, auto-rollback | Wave F12 | `[ ] Pass` `[ ] Fail` |
| `B-31` | Lockdown Prep (F13) | Pre-lockdown dry verification (`DKS_PROD_LOCKDOWN=1`, 0 eFuses burned, bootloader `< 56 KiB`, RSA-3072 sign) | Wave F13 | `[ ] Pass` `[ ] Fail` |
| `B-32` | ESP32-P4 Bring-Up | Dual-board bring-up (`p4-eth` & `p4-wifi6`): `chipRev >= 3.0`, 32 MB HEX PSRAM, RMII 100 Mbps, PoE, dual USB | Wave F1 / F8 | `[ ] Pass` `[ ] Fail` |
| `B-33` | ESP32-P4 Wireless | `p4-wifi6` ESP32-C5 SDIO bring-up (antenna attached, ECO2+, Wi-Fi 6 + VHCI BLE, C5 NVS zero-credential check) | Wave F3 / F10 | `[ ] Pass` `[ ] Fail` |
| `B-34` | ESP32-P4 Isolation | `p4-eth` wireless-off verification & sustained 100 Mbps RMII `TXD1` (`GPIO35`) traffic isolation | Wave F1 / F5 | `[ ] Pass` `[ ] Fail` |
| `B-35` | ESP32-P4 Identity | Local Claim Code (`XXXX-XXXX`), `claimCodeHash` lifecycle, `reset-settings` & `factory-reset` behavior | Wave F2 / F5 / F10 | `[ ] Pass` `[ ] Fail` |
| `B-36` | ESP32-P4 Setup UI | Embedded `GET /` local setup page across browsers: hash CSP, `?serverHost=`, pure-JS Security 2 (`subtle === undefined`) | Wave F10 | `[ ] Pass` `[ ] Fail` |
| `B-37` | ESP32-P4 OTA Safety | Cross-variant OTA refusal (`p4-eth` vs `p4-wifi6`) & signed OTA boot on both bench (`nvs_sw`) and locked (`ecdsa_efuse`) | Wave F12 / F13 | `[ ] Pass` `[ ] Fail` |
| `B-38` | ESP32-P4 Lockdown | *[Hardware-gated, owner go-ahead only]* Locked ESP32-P4 station verification (`BLOCK_KEY5` first, Secure Boot v2, XTS-AES-256) | Wave F13 | `[ ] Pass` `[ ] Fail` |
| `B-39` | ESP32-P4 Console | USB-C CH343P `DTR`/`RTS` reset and `GPIO35` RMII `TXD1` transmit-error verification on both boards | Wave F1 / F5 | `[ ] Pass` `[ ] Fail` |

---

## 4. Detailed Bench Checks

### 4.1 Core Hardware, Radio AT, Provisioning, TLS & Runtime (`B-1` – `B-15`)

#### `B-1` — CH343 Enumeration over ESP32-P4 USB 2.0 HS OTG (`19200 8N1`)
- **References:** `C-29`, `UD-F4 = A`, `U-11`, `U-38`, `D-14`
- **Procedure:**
  1. Confirm `usb_serial_host.c` passes `.peripheral_map = BIT0` in `usb_host_config_t` and `espressif/usb` is pinned in `dependencies.lock.p4-eth` and `dependencies.lock.p4-wifi6`.
  2. On `p4-eth` (`ESP32-P4-POE-ETH`), attach the Waveshare `USB-TO-LoRa-HF` stick (`VID 0x1A86`, `PID 0x55D3`) through the 4-pin **MX1.25-to-USB-A female cable**.
  3. On `p4-wifi6` (`ESP32-P4-NANO-WIFI6-DB`), attach the stick directly to the onboard **Type-A USB 2.0 HS OTG** port.
  4. Verify enumeration completes within `<= 2 s` of power-on, plug-in, and software restart (`dks_restart`), sets fixed line coding `19200 8N1`, and sets `DTR`/`RTS`.
  5. Attach a non-matching USB CDC device and confirm the `VID:PID` allow-list refuses it.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (enumeration ms on `p4-eth` / `p4-wifi6`, VBUS behavior across restart):**

---

#### `B-2` — Stick AT Replies at `19200 8N1` & `at_profile.c` Verification
- **First condition: the DIN unit is switched off or the board is disconnected.**
- **References:** `UD-F4 = A`, `U-18`, `U-31`, `AD-17`, `RC-9`
- **Procedure:**
  1. Ensure **the DIN unit is switched off or the board is disconnected** before sending any byte.
  2. Configure the stick's serial interface to `19200 8N1`.
  3. Send `+++\r\n` in stream mode and again while already in AT mode; record exact reply bytes and timings.
  4. Send valid `RC-9` commands, invalid commands, query forms, key command name, and `AT+EXIT\r\n`; record exact replies.
  5. Check the factory echo setting (`ATE`: record default and leave as found) and record the `TXCH`/`RXCH` (`0..80`) channel-to-frequency mapping (`U-31`; `BW` `0/1/2` = `125/250/500 kHz`).
  6. Confirm:
     - (a) `+++\r\n` enters AT mode reliably at `19200 8N1`;
     - (b) the entry reply is not a mere echo of `+++\r\n`;
     - (c) every `RC-9` command leaves the stick in AT mode;
     - (d) the accepted `AT+NETID` range (`0..255` vs `0..65535`);
     - (e) edit `s_default_profile` in `components/dks_core/src/at_profile.c` with the measured replies (`entry_reply`, `already_in_at_reply`, `ok_reply`, `err_reply`, `exit_reply`, `query_names`/`query_count`), set `.verified = true` and `.bench_id`, and confirm `dks_at_profile_validate(dks_at_profile_default())` passes.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (exact entry/exit strings, `ATE` default, `AT+NETID` range, `TXCH`/`RXCH` formula):**

---

#### `B-3` — Over-the-Air Effect of `+++\r\n` on the DIN Unit
- **First condition: the DIN unit is switched off or the board is disconnected.**
- **References:** `U-19`, `U-5`
- **Procedure:**
  1. Ensure **the DIN unit is switched off or the board is disconnected** (disconnect the DoorKing board from the DIN unit's RS-232 port and attach a serial monitor to the DIN unit's RS-232 port at `19200 8N1`).
  2. With both radios in stream mode on the same channel/SF/BW/NETID, send `+++\r\n` to the USB LoRa stick.
  3. Observe on the DIN unit serial monitor whether `+++\r\n` crosses the air and whether the DIN unit itself enters AT mode or stays in stream mode.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (bytes seen on DIN unit port, DIN unit mode after `+++\r\n`):**

---

#### `B-4` — Radio Command Transactions (RCT) End-to-End, `radio_line_busy` & `radio_update_mode`
- **First condition: the DIN unit is switched off or the board is disconnected.**
- **References:** `DC-17`, `INV-11`, `INV-12`, `RC-9`, `RC-10`
- **Procedure:**
  1. Ensure **the DIN unit is switched off or the board is disconnected**.
  2. Run `radio_at` and `radio recover` end to end at `19200 8N1` through the bridge; test unplugging the stick at each phase (entry wait, command wait, exit wait) and verify the serial owner token (`RCT`) is always released.
  3. Use a second LoRa stick to transmit board-like bytes across the link immediately before/during an RCT; confirm the quiet-line pre-check refuses the RCT with `radio_line_busy` and writes **zero bytes** to the stick.
  4. Plug in a spare stick while holding `KEY` within 3 s of power-on (update mode) and run `radio recover`; confirm the bridge writes exactly 5 bytes (`+++\r\n`), detects the `3F 3E` reply, sets `radio` to `radio_update_mode`, and refuses board sessions with `busy` (`reason: "radio_update_mode"`) until the stick is unplugged and replugged without pressing `KEY`.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-5` — `p4-wifi6` BLE Connection & Provisioning over Hosted VHCI
- **References:** `CONFIG_DKS_ENABLE_WIRELESS=y`, `U-40`, `PC-1`, `PC-2`
- **Procedure:**
  1. Boot an unlinked `p4-wifi6` bridge (`linked == 0`) with external antenna attached to `ESP32-C5-MINI-1U`.
  2. Verify BLE advertising (`DKS-Bridge-XXXX`, service `d9a40000-7b3c-4f2e-9a1d-6c8e5f102b00`) over ESP-Hosted VHCI (`CONFIG_BT_CONTROLLER_DISABLED=y`).
  3. Connect, read `Info` (`d9a40001-...`), and write `Control` (`d9a40002-...`, MTU 517, newline-delimited chunks) from:
     - Desktop Chrome / Edge (Web Bluetooth)
     - Android native client
     - Windows 11 native client
  4. Confirm that connecting and writing `Control` succeed on each client **without** an OS pairing prompt. See `B-26`, `B-27`, and `B-33` for Security 2 and lifecycle soak.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (Chrome / Android / Windows connection results):**

---

#### `B-6` — LAN HTTP Endpoints, Request Guards & Dual-Bridge mDNS
- **References:** `PC-4`, `PC-14`, `PC-21`, `AD-25`, `UD-F5`
- **Procedure:**
  1. Verify `GET /` (embedded setup page), `GET /api/prov/info`, and `POST /api/prov/cmd` (including setting `serverHost` on an unlinked bridge without any button press) from a browser and native client.
  2. Verify `AD-25` request guards:
     - Refuses requests with an unrecognised `Host` header (`403 host_not_allowed`);
     - Accepts absent `Origin` or exact same-origin `http://<validated Host>` (`:80` optional), and refuses any cross-origin, `https://`, or `null` `Origin` (`403 origin_not_allowed`);
     - Refuses `POST` without `X-DKS-Bridge: 1` or with wrong `Content-Type`;
     - Emits zero `Access-Control-*` CORS headers on every response.
  3. Boot two bridges (`p4-eth` and `p4-wifi6`) on the same LAN and verify mDNS discovery of `_http._tcp` and `_dks-bridge._tcp` (`TXT`: `id`, `fw`, `variant`) without hostname collision.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-7` — RISC-V Stack High-Water Marks, Heap, Bootloader Headroom & Core Dump Fit
- **References:** `U-21`, `U-43`, `D-2`, `D-13`, `D-47`, Task `F4.2`, Task `F4.8`
- **Procedure:**
  1. Run both `p4-eth` and `p4-wifi6` on ESP-IDF v6.1.1 with TLS WebSocket, internal EMAC, USB 2.0 HS OTG host, active board session, local HTTP server, and (on `p4-wifi6`) `esp_hosted` SDIO Wi-Fi + Hosted VHCI NimBLE active.
  2. Record `diag_stack_report()` high-water marks (minimum free bytes) for all application and system tasks:
     - Application tasks: `main`, `ws_bridge` / `ws_link`, `ws_reader`, `ws_writer`, `supervisor`, `console`, `admin`
     - System tasks: `sys_evt` (4,096 B configured), `esp_timer`, `tcpip` (lwIP), `emac_rx`, USB driver task, `httpd`, and (`p4-wifi6`) `nimble_host` + `esp_hosted` SDIO tasks.
  3. Record minimum free internal RAM (`heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)`) and PSRAM.
  4. Confirm bootloader at `0x2000` fits below `0x10000` (`< 56 KiB`) and a forced RISC-V ELF core dump fits inside the 64 KiB (`0x10000`) `coredump` partition.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (recorded task high-water marks and min free internal/PSRAM heap for `p4-eth` and `p4-wifi6`):**

---

#### `B-8` — Optional External Button & Status LED GPIOs (`UD-F22`, `U-41`)
- **References:** `UD-F22`, `U-41`, `CONFIG_DKS_EXT_BTN_GPIO`, `CONFIG_DKS_EXT_LED_GPIO`
- **Procedure:**
  1. On the default build (`CONFIG_DKS_EXT_BTN_GPIO=-1`, `CONFIG_DKS_EXT_LED_GPIO=-1`), confirm no button polling task or LED driver runs and `"boot_button"` / `"identify_led"` are absent from `hello.features` and `info`.
  2. On a bench build with non-RMII spare header GPIOs configured, wire a momentary button and simple GPIO LED; verify short press (`button` message / offline BLE wake), 5 s hold (`reset-settings`), 15 s hold (`factory-reset`), and status/identify blink patterns.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-9` — Wire Protocol Conformance & Timing Against `sim-server.mjs`
- **References:** `DC-1..DC-20`, `UD-F8 = C`, `UD-F7 = B`, `D-50`
- **Procedure:**
  1. Flash the bench build (`DKS_BENCH=1 tools/build.sh`) trusting `tools/sim/certs/` and point the bridge at `sim-server.mjs` on port `443`.
  2. Verify:
     - Combined `101 Switching Protocols` + `challenge` in a single `tlsSocket.write` is received without stalling (`DC-20`);
     - `Host` header and ECDSA P-256 signature verification (`DC-5`, bare hostname without port);
     - Session open/close acknowledgements arrive under `5 s`;
     - Measure Nagle latency (`UD-F8 = C`, default `esp_websocket_client` transport);
     - (a) `wss://<host>/api/bridge/v1` without explicit port connects cleanly;
     - (b) Idle connection survives `10 min` of WebSocket pings;
     - (c) Reconnect back-offs match contract: close `4003` -> `1 h`, `1013` -> `60 s`, `4001` -> `5 min`, HTTP `3xx` -> `30 min`;
     - (d) Exact `DC-4` upgrade headers (`Authorization: DKS-Bridge <deviceId>\r\n`);
     - (e) Internal/PSRAM heap stays flat across 50 connect/disconnect cycles;
     - (f) Untrusted CA and mismatched hostname are refused;
     - (g) Real credit intervals (`200 ms` active, `100 ms` min gap) and `text_pacer` (`8/s`, burst `16`, priority ordering and credit coalescing) under mixed binary + control traffic.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (measured Nagle RTT ms, heap delta over 50 cycles, credit interval distribution):**

---

#### `B-10` — Certificate Expiry, Not-Yet-Valid Acceptance, Clock Floor & Real Production Chain
- **References:** `DC-19`, `SEC-10`, `UD-B12 = C`, `UD-F11`, Section `2.14`, Wave `F7`
- **Procedure:**
  1. **Expired certificate refused:** Configure `sim-server.mjs` with an expired leaf certificate (`valid_to < max(DKS_BUILD_EPOCH, clk_floor)`); confirm TLS handshake fails (`MBEDTLS_X509_BADCERT_EXPIRED` preserved by `dks_crt_verify_cb`).
  2. **Not-yet-valid certificate accepted:** Configure `sim-server.mjs` with a leaf certificate whose `valid_from` is in the future relative to the bridge clock; confirm `dks_crt_verify_cb` clears `MBEDTLS_X509_BADCERT_FUTURE | MBEDTLS_X509_BADCRL_FUTURE` and links cleanly.
  3. **Far-future `serverTime` cap & 24 h step limit:** Send a `welcome` with `serverTime` far in the future (beyond `leaf_not_after`); confirm the bridge advances its clock to `min(serverTime, now + 7 days, leaf_not_after - 1 day)`, never writes `clk_floor` later than `leaf_not_after - 1 day`, and steps at most once per 24 h of uptime across repeated sign-ins.
  4. **Clock floor cleared on `reset-settings`:** Run `reset-settings` on the console (`CC-14`) and confirm `clk_floor` in `bridge_cfg` is erased and boot clock returns to `DKS_BUILD_EPOCH`.
  5. **Production server real certificate chain:** Connect a release-configured bridge (`CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CROSS_SIGNED_VERIFY=y`) to the real production server TLS chain and confirm `dks_crt_bundle_attach` + `esp_crt_ca_cb_callback` verifies the chain cleanly without fallback errors.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (expired cert error code, `clk_floor` values before/after cap & reset, real chain verification):**

---

#### `B-11` — Unlocked Bench First Boot, `0` eFuses Burned & USB-C UART0 Flash
- **References:** `INV-33`, `UD-F23`, `D-63`, Wave `F1`
- **Procedure:**
  1. On blank/erased `p4-eth` and `p4-wifi6` boards, flash the merged image over the dedicated USB-C CH343P `UART0` port using `idf.py -B build/<variant> -p <port> flash -a`.
  2. Confirm the DIO-header merged image boots cleanly on first try.
  3. Run `espefuse --chip esp32p4 summary` and verify **0 eFuses burned** (all 6 key blocks `KEY0..KEY5` unused, Secure Boot and Flash Encryption off).
  4. Confirm `status` / `status_get` reports `keySource == "nvs_sw"`, `flashEncryptionEnabled == false`, `nvsEncrypted == false`, and `deviceId` remains identical across power-cycles and reboots.
  5. On `p4-wifi6`, configure Wi-Fi, then run `reset-settings`; confirm the Wi-Fi driver reports an empty configuration and does not rejoin after reboot.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-12` — Watchdog Recovery, USB Hot-Plug Race, `RTC_NOINIT_ATTR` & 64 KiB Core Dump
- **References:** `D-7`, `AD-23`, `AD-26`, `UD-F6 = B`, Wave `F4`
- **Procedure:**
  1. **Task watchdog:** Inject a simulated stall in a subscribed task and confirm the 30 s task watchdog panics, writes a valid RISC-V ELF core dump inside the 64 KiB (`0x10000`) `coredump` partition, and restarts. Verify `status` / `status_get` reports the crash summary once and erases the flash core dump (`esp_core_dump_image_erase()`).
  2. **USB hot-plug race:** Rapidly plug and unplug the CH343 stick 20 times during active serial traffic and during idle; confirm no crash, deadlock, or leaked owner token.
  3. **Persisted back-off & `RTC_NOINIT_ATTR` radio record (`UD-F6 = B`):** Trigger a `4003` (1 h wait) and a non-`ok` radio state (`radio_at` or `rct_in_progress`). Verify both survive software restart (`dks_restart`), forced panic, and watchdog reset, that a corrupt CRC yields `radio: "unknown"`, and that a full power-cycle clears the `RTC_NOINIT_ATTR` record to `ok`.
  4. **Reset & restart guards:** Verify `reset-settings` clears the persisted back-off wait; verify `restart` is refused while an RCT is in progress (`AD-38`).
  5. **Interactive console WDT immunity:** Sit idle for `2 minutes` at the `setup-wifi` password prompt (`p4-wifi6`) and at the `reset-settings` confirmation prompt; confirm the 5 s slice loop feeds the watchdog and never resets the board.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-13` — `p4-wifi6` Interactive `setup-wifi` & Ethernet/Wi-Fi Failover
- **References:** `CC-7`, `INV-14`, `U-39`
- **Procedure:**
  1. On `p4-wifi6` USB-C console, run `setup-wifi` and confirm dual-band `2.4 GHz` and `5 GHz` AP scanning.
  2. Enter an intentionally wrong password and confirm the disconnect reason is reported clearly.
  3. Join a valid AP, unplug Ethernet, and confirm the bridge maintains its `wss://` link over Wi-Fi 6 and fails back cleanly when Ethernet is reconnected.
  4. Run `setup-wifi`, decline saving at the final prompt (`N`), and restart; confirm zero Wi-Fi credentials remain in NVS.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-14` — Remote Administration over Simulator (`ESP-IDF v6.1.1`)
- **First condition: the DIN unit is switched off or the board is disconnected** *(whenever a real LoRa stick is attached for `radio_at` / `radio_recover`)*.
- **References:** `RC-1..RC-14`, `DC-21`, `UD-F5`, Wave `F6`
- **Procedure:**
  1. If a real LoRa stick is attached, ensure **the DIN unit is switched off or the board is disconnected**.
  2. Connect the bridge to `sim-server.mjs` and exercise:
     - `status_get`: verify `boardVariant`, `chipRev`, `keySource`, `features`, `flashEncryptionEnabled`, `nvsEncrypted`, stack high-water marks, heap, USB, Ethernet, and (`p4-wifi6`) Wi-Fi status;
     - `config_get`: verify `wifiSsid`/`wifiPassSet` are omitted on `p4-eth`;
     - `config_set`: verify `trial: true` on a 300 s trial, commit on `welcome`, and automatic revert after 300 s when the new IP/DNS or `serverHost` cannot reach `welcome`;
     - `restart`: verify clean restart through `dks_restart`;
     - `logs_get`: verify sequence paging (`since`, `next`, `lost`) and confirm zero secrets (`wifi_pass`, `claim_code`, `ota_token`, private keys, nonces) appear in log entries;
     - `radio_at` and `radio_recover`.
  3. Confirm RISC-V task stack high-water marks remain within safe margin throughout.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-15` — Radio Link Measurements `M1` – `M7` (Linux Host `rs232`, No ESP32 Needed)
- **First condition: the DIN unit is switched off or the board is disconnected** *(for measurement `M5`, which writes `+++\r\n` to the stick and DIN unit)*.
- **References:** Section 7 Wave 0 (`U-1..U-6`, `U-15`, `TC-1..TC-3`)
- **Procedure:**
  1. Set both `USB-TO-LoRa-HF` and `SX1262-LoRa-DTU-HF` to `SF7 / 500 kHz` on a `902–928 MHz` US channel, `19200 8N1`, stream mode (`AT+MODE=1`). Connect the stick to a development Linux host (`/dev/ttyACM<n>`) configured as an `rs232` gate at `19200` baud, and wire the DIN unit RS-232 port to a Series 30 test board at `19200` baud.
  2. Record measurements `M1` through `M7`:
     - **`M1`:** RTT distribution (`min`, `p50`, `p95`, `max`) of 100 single-byte `X` probes, one at a time.
     - **`M2`:** 5 residents pulls and 5 transactions pulls (duration, largest inter-byte gap, failure count; target `p95 RTT <= 1,000 ms`).
     - **`M3`:** Full working-copy send (delay from last byte to final `X`, and whether the check pull passes).
     - **`M4`:** `GET G/relays` and 1 momentary relay operation.
     - **`M5` (`+++\r\n` stream-trigger test — First condition: the DIN unit is switched off or the board is disconnected):** With the gate board disconnected, send `+++\r\n` into the stick and into the DIN unit (via USB-to-RS-232 adapter at `19200`) as: (a) isolated write with `>= 1 s` idle on both sides, (b) embedded inside a single 1,024-byte write, and (c) split as `+++` and `\r\n` (`50 ms` and `1 s` apart). Record whether AT mode is entered, any output bytes, `AT+EXIT\r\n` recovery time, and whether `TC-3` mode is `stream` or `off`.
     - **`M6`:** Lost echoes during wake-up at `handshakeMs = 100`.
     - **`M7` (`U-15`):** Mid-send pause of `0.5 s`, `1 s`, `2 s`, `5 s`, and `10 s` on a body block; record when the Series 30 board aborts with `E` or stops answering.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (`M1`–`M7` figures, computed `TC-2` values, selected `TC-3` mode):**

---

### 4.2 Stick Firmware Update Checks (`B-16` – `B-22`) — `B-16` Gates Conditional Wave F9

> **Wave F9 Gate (`UD-F3`, `INV-20`, `U-22`):**
> - **`B-16` MUST be executed first** among all stick-update checks.
> - **Wave F9 is conditional on `B-16` passing:** Wave F9 (updating the USB LoRa stick through the bridge, `Section 2.17`, `DC-22`, `RC-15..RC-21`, `CC-10`) is **not built** unless `B-16` proves that the stick sends the exact ready line `3F 3E 01 0A` (`?>\x01\n`) **unprompted** after entering update mode, with **zero bytes written to it**.
> - **No probe is ever sent (`INV-20`):** Neither `B-16` nor the bridge firmware ever writes a probe byte to test whether a stick is in update mode, because a stick in stream mode transmits every byte over the air (`R-1`).
> - If `B-16` shows no unprompted ready line within `5–10 s` (the expected reactive-only behavior per `UD-F3`), **Wave F9 is dropped**, `DC-22` / `RC-15..RC-21` remain reserved, and sticks are updated exclusively on a computer away from the gate (`B-22`, Section 7 Wave 12).

#### `B-16` — [FIRST STICK-UPDATE CHECK / GATES WAVE F9] Listen-Only Test of Stick Update Mode (`INV-20`)
- **First condition: the DIN unit is switched off or the board is disconnected.**
- **References:** `UD-F3`, `INV-20`, `U-22`, `U-27`, Section `2.17`
- **Procedure:**
  1. Ensure **the DIN unit is switched off or the board is disconnected** (power off all DTUs in range).
  2. **Listen-only test at `115200 8N1` (5 trials):**
     - Hold `KEY` on a spare `USB-TO-LoRa-HF` stick while plugging it into a Linux host computer (release `KEY` within 3 s of power-on).
     - Open `/dev/ttyACM<n>` at `115200 8N1` within `<= 2 s` of USB enumeration (`DTR`/`RTS` de-asserted).
     - **Write zero bytes (`INV-20`).** Listen passively for `5–10 s` and record every byte received. Repeat **5 times**.
  3. **Rate-setting step & repeat at `19200 8N1` (5 trials):**
     - **First condition: the DIN unit is switched off or the board is disconnected.** Set the stick's serial interface rate to `19200 8N1` using AT commands (`+++\r\n`, `AT+BAUD=...`, `AT+EXIT\r\n`).
     - Re-enter update mode (plug in holding `KEY` within 3 s), open at `115200 8N1` within `<= 2 s`, **write nothing**, and listen `5–10 s` (**5 trials**) to verify whether update mode always uses `115200` regardless of the configured stream baud rate (`U-27`).
  4. **Normal-boot control (5 trials):**
     - Unplug and replug the stick **5 times without pressing `KEY`**, listening at `115200 8N1` and `19200 8N1` with zero bytes written; confirm `3F 3E 01 0A` never appears during normal boot.
  5. **Decision gate:**
     - If `3F 3E 01 0A` arrives unprompted on all update-mode trials: **Pass (`Outcome a`)** — conditional Wave F9 may be built and tested via `B-17..B-21`.
     - If nothing arrives without writing first: **Reactive-only confirmed (`Outcome b`)** — **Drop Wave F9** and skip `B-17..B-20`.
- **Result:** `[ ] Pass (Unprompted 3F 3E 01 0A seen — build Wave F9)` / `[ ] Fail (Silent / reactive-only — drop Wave F9)`
- **Notes (exact bytes and timestamps across all 5 + 5 + 5 trials, enumeration-to-open ms):**

---

#### `B-17` — *[Conditional Wave F9 — Run Only If `B-16` Passed]* Bridge Stick Update on Spare `HF-B` Stick
- **First condition: the DIN unit is switched off or the board is disconnected.**
- **References:** `U-23..U-25`, `RC-15..RC-21`, Section `2.17`
- **Procedure:**
  1. Ensure **the DIN unit is switched off or the board is disconnected**.
  2. Using a Wave F9 bench build on a spare `USB-TO-LoRa-HF-B` stick, run the full bridge stick update (`USB-TO-LoRa-HF-B-V12.ws`, `38,032` bytes).
  3. Record per-block acknowledgement timings (`U-23`), all status bytes recorded in `statusSeen` (`U-24`), any `finalLine` after `3F 3E FF` (`U-25`), and USB re-enumeration behavior.
  4. Replug the stick without `KEY` to clear the release check, then run `AT+VER` (with DIN unit off) and confirm it reports `Ver1.2`.
- **Result:** `[ ] Pass` / `[ ] Fail` / `[ ] N/A (Wave F9 dropped by B-16)`
- **Notes:**

---

#### `B-18` — *[Conditional Wave F9 — Run Only If `B-16` Passed]* Stick AT Settings Retention Across Update
- **First condition: the DIN unit is switched off or the board is disconnected.**
- **References:** `U-26`, `R-7`
- **Procedure:**
  1. Ensure **the DIN unit is switched off or the board is disconnected**.
  2. Record all stick AT settings (`BAUD=19200`, `SF`, `BW`, `TXCH`, `RXCH`, `NETID`, `KEY`, `MODE`) before a stick firmware update and read them back after the update completes to determine whether the update resets settings to factory `115200`.
- **Result:** `[ ] Pass` / `[ ] Fail` / `[ ] N/A (Wave F9 dropped by B-16)`
- **Notes (settings preserved vs. reset to defaults):**

---

#### `B-19` — *[Conditional Wave F9 — Run Only If `B-16` Passed]* Bridge Stick Update Failure Paths & Recovery
- **First condition: the DIN unit is switched off or the board is disconnected.**
- **References:** `U-28`, `INV-21`, `AD-33`, Section `2.17`
- **Procedure:**
  1. Ensure **the DIN unit is switched off or the board is disconnected**.
  2. On a spare stick, verify each failure and recovery path:
     - Replug without pressing `KEY` while armed -> `no_ready_line`, zero image bytes written;
     - `stick_update_cancel` / console `stick cancel` while armed -> clean abort;
     - WebSocket disconnect while armed -> clean abort;
     - Unplug stick mid-write -> abort, enters `replug_needed` hold;
     - Software restart mid-write (`stk_upd == 2` in NVS) -> boots into `replug_needed` hold, refuses sessions (`reason: "stick_replug_needed"`);
     - Replug during `release_check` with `KEY` still held -> stays in `replug_needed` (`inUpdateMode: true`);
     - Recover the half-written stick by re-entering update mode and completing a full image write (`U-28`).
- **Result:** `[ ] Pass` / `[ ] Fail` / `[ ] N/A (Wave F9 dropped by B-16)`
- **Notes:**

---

#### `B-20` — *[Conditional Wave F9 — Run Only If `B-16` Passed]* Stick Variant Identification
- **First condition: the DIN unit is switched off or the board is disconnected.**
- **References:** `U-29`
- **Procedure:**
  1. Ensure **the DIN unit is switched off or the board is disconnected**.
  2. Inspect USB device/string descriptors and outputs of `AT+VER` and `AT+HELP` across every stick hardware variant on hand (`HF`, `HF-B`, `LF`, `LF-B`) to determine whether software can distinguish variants.
- **Result:** `[ ] Pass` / `[ ] Fail` / `[ ] N/A (Wave F9 dropped by B-16)`
- **Notes:**

---

#### `B-21` — *[Conditional Wave F9]* Over-the-Air Silence Verification During `B-16`, `B-17` & `B-19`
- **First condition: the DIN unit is switched off or the board is disconnected** *(board disconnected from DIN unit; serial capture attached to DIN unit RS-232 port)*.
- **References:** `R-1`, `INV-20`
- **Procedure:**
  1. Disconnect the DoorKing gate board from the DIN unit and attach a serial capture monitor to the DIN unit's RS-232 port (`19200 8N1`).
  2. Throughout `B-16` (and `B-17` / `B-19` if Wave F9 runs), verify that **zero image bytes or probe bytes** ever emerge from the DIN unit's RS-232 port.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-22` — Client-Side Stick Updater on Real Hardware (`Section 7 Wave 12`)
- **First condition: the DIN unit is switched off or the board is disconnected** *(all DTUs in range powered off)*.
- **References:** `RF-1..RF-13`, `OP-1`, `R-2`, `R-7`
- **Procedure:**
  1. Ensure **the DIN unit is switched off or the board is disconnected** (power off all DTUs in range and complete the `RF-5 (b)` operator safety confirmations).
  2. Plug a spare `USB-TO-LoRa-HF-B` stick directly into the client machine in update mode (holding `KEY` within 3 s of plug-in) and run the client updater with the official `USB-TO-LoRa-HF-B-V12.ws` image on each supported client platform (Web Serial in Chromium, Windows native, Android USB serial).
  3. Confirm completion, verify `AT+VER` reports `Ver1.2`, and restore/verify `19200 8N1` and AT radio settings (`R-7`).
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

### 4.3 Soak, Board Relay Timeout, Security 2, Console Menu, OTA & Lockdown Prep (`B-23` – `B-31`)

#### `B-23` — 30-Minute Bidirectional Serial Soak with Concurrent Console & Logging
- **References:** `AD-16`, `AD-37`, `D-7`
- **Procedure:**
  1. Run a continuous 30-minute bidirectional serial soak between `sim-server.mjs` and the USB LoRa stick at `19200 8N1` while repeatedly invoking `status` on the USB-C `UART0` console and generating log traffic.
  2. Verify: `0` `serial_write_timeout` errors, `0` watchdog restarts, bounded held-back log count, and session `close` acknowledged within `<= 5 s`.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-24` — DoorKing Board Timeout for an Unfinished Relay Command (`U-32`)
- **References:** `U-32`, `D-57`, Section `2.5`
- **Procedure:**
  1. Directly on a Series 30 test board RS-232 port at `19200 8N1`, send a relay command letter (`T`), wait `N` seconds (`N = 1..120 s`), and then send the 3 mask bytes.
  2. Record the longest `N` for which the board still switches the relay, and verify/adjust the bridge's `60 s` post-cut-short-session RCT hold-off before setting `.verified = true` on `s_default_profile` in `components/dks_core/src/at_profile.c`.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (maximum `N` seconds before board times out incomplete relay command):**

---

#### `B-25` — [Wave F10] LAN HTTP Protocomm Security 2 End-to-End
- **References:** `PC-16..PC-20`, `DC-23`, `RC-22`, `RC-23`, `AD-39`
- **Procedure:**
  1. **Unlinked (`linked == 0`):** Confirm plain `POST /api/prov/cmd` (with `X-DKS-Bridge: 1`) succeeds for `serverHost` and refuses `wifiPass` (`field_not_allowed` / requires Security 2).
  2. **Linked (`linked == 1`, after `local_user_set`):** Confirm plain `POST /api/prov/cmd` returns `401` (`auth_required`).
  3. **Security 2 session:** Complete `POST /api/prov/sec2/session` (`Content-Type: application/octet-stream`, `X-DKS-Bridge: 1`) + `POST /api/prov/sec2/cmd` using an online `local_auth_grant`; confirm `wifiPass` is accepted on `p4-wifi6` and refused with `field_not_allowed` on `p4-eth`.
  4. **Expiry & lockout:** Confirm the session expires after `300 s` idle, cookie rotation prevents cross-client clobbering while active, and `5` failed `Cmd1` proof attempts trigger a `60 s` transport lockout.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-26` — [Wave F10, `p4-wifi6` Only] BLE Security 2 End-to-End over Hosted VHCI
- **References:** `PC-16..PC-20`, `U-40`, `AD-39`
- **Procedure:**
  1. From Chrome/Edge Web Bluetooth, Android, and Windows, connect to a `p4-wifi6` bridge over BLE (Hosted VHCI to `ESP32-C5-MINI-1U`).
  2. Verify the 384-byte `S2SessionCmd0` payload succeeds over MTU 517 / GATT prepared writes, measure the 3072-bit SRP6a computation latency on ESP32-P4, verify setting `wifiPass` inside the encrypted Security 2 session, and confirm unencrypted `Control` writes are refused when `linked == 1`.
  3. Send `0x01` and `0x02` frames as separate `Control` writes split inside the 3-byte header, at the header/payload boundary, and mid-payload; confirm both session setup and an encrypted command succeed, disconnect mid-frame then reconnect to confirm no stale bytes affect the next frame, and record the NimBLE host task stack high-water mark.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (SRP6a ms on ESP32-P4, Chrome / Android / Windows results):**

---

#### `B-27` — [Wave F10, `p4-wifi6` Only] Bluetooth Lifecycle & Hosted VHCI 20-Cycle Soak
- **References:** `AD-40`, `UD-F26`, `U-40`
- **Procedure:**
  1. Verify `linked == 0` advertises BLE from boot.
  2. Verify `linked == 1` stops BLE on `welcome`, auto-starts BLE after `600 s` continuous offline (and immediately on console `ble start`), and stops BLE on reconnect (honoring the `30 s` active Security 2 session grace window).
  3. Run **20+ offline/online BLE start/stop cycles** without resetting the `ESP32-C5` coprocessor, recording internal free heap on each cycle under the lifecycle implementation selected in `UD-F26`.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (heap before cycle 1 vs. after cycle 20, zero C5 resets confirmed):**

---

#### `B-28` — [Wave F10] Break-Glass Local User Reveal, Offline Sign-In & Auto Re-Roll
- **References:** `INV-31`, `DC-23`, `RC-23`, `SB-27`, `SB-28`
- **Procedure:**
  1. Disconnect a linked bridge from the server.
  2. Reveal the break-glass local user credential on the server (confirm audit log entry).
  3. Authenticate to the offline bridge over `GET /` (LAN HTTP Security 2) and (`p4-wifi6`) BLE Security 2 using the break-glass credential.
  4. Reconnect the bridge to the server; confirm the server automatically pushes a new `local_user_set` with incremented `localUserGen` and that the old break-glass password is immediately invalidated.
  5. Run console `reset-settings` (`CC-14`); confirm `linked` and `lu_*` are cleared, a fresh 8-char claim code is generated in RAM, and first-time setup re-opens.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-29` — [Wave F11] USB-C UART0 Console `login` & VT100 Arrow-Key Gate Menu
- **References:** `DC-24`, `CC-11`, `CC-12`, `AD-41`
- **Procedure:**
  1. Open the USB-C CH343P `UART0` console (`DTR`/`RTS` de-asserted) across `picocom`, `minicom`, `screen`, and `PuTTY`.
  2. Run `login`: verify the 8-character device-code challenge (`XXXX-XXXX`, 300 s TTL) and approval URL are displayed, and zero passwords are ever prompted on the console (`INV-29`).
  3. Approve the code in the web app / native app; confirm the GRUB-style VT100 gate menu renders and responds to `Up`/`Down` (`ESC [ A`/`B`, `ESC O A`/`B`), `Enter` to assign, numeric `1..N` fallback, and lone `Esc` (80 ms inter-byte timeout) / `q` / `Ctrl-C` to cancel.
  4. Confirm offline refusal when disconnected and verify the server audit log records `console_gate_assigned`.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (tested terminal emulators and lone-`Esc` timing):**

---

#### `B-30` — [Wave F12] Network HTTPS OTA & Automatic Rollback via `sim-server.mjs`
- **References:** `AD-42`, `INV-32`, `DC-25`, `RC-24..RC-26`
- **Procedure:**
  1. **Happy path:** Trigger `ota_start` (`{releaseId, version, boardVariant, sha256, size, otaToken}`) from `sim-server.mjs`; confirm same-host HTTPS download (`GET /api/bridge/v1/ota/<releaseId>`), throttled `ota_progress` frames (`>= 10%` or `>= 2 s` + `100%`), SHA-256 + ESP-IDF image-format verification (plus RSA-3072 signature verification when testing a build configured to require signed updates), reboot via `dks_restart`, and `esp_ota_mark_app_valid_cancel_rollback()` upon `welcome`.
  2. **Refusals:** Confirm immediate refusal on bad SHA-256, HTTP `3xx` redirect (`ota_redirect_refused`, zero token leak to redirect target), or active `SESSION`/`RCT`/`STICK`.
  3. **Automatic rollback:**
     - Flash an image that panics before `welcome`; confirm the bootloader rolls back to the previous OTA slot on reboot.
     - Block `welcome` for `30 minutes` while booted in `ESP_OTA_IMG_PENDING_VERIFY`; confirm the 30-minute timer triggers `esp_ota_mark_app_invalid_rollback_and_reboot()`.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-31` — [Wave F13, `0` eFuses Burned] Pre-Lockdown Dry Verification (`p4-eth` & `p4-wifi6`)
- **References:** `AD-43`, `UD-F23`, `UD-F25`, `C-22`, `U-43`, Wave `F13`
- **Procedure:**
  1. Run dry production builds (`DKS_PROD_LOCKDOWN=1 tools/build.sh --clean --all`) for both `p4-eth` and `p4-wifi6`.
  2. Confirm both bootloaders fit between `0x2000` and `0x10000` (`< 56 KiB` including signature sector).
  3. Confirm generated `sdkconfig` contains:
     - `CONFIG_SECURE_BOOT_V2_RSA_ENABLED=y`
     - `CONFIG_SECURE_BOOT_V2_ECDSA_INSECURE=y`
     - `CONFIG_SECURE_FLASH_ENCRYPTION_AES256=y`
     - `CONFIG_SECURE_FLASH_ENCRYPTION_MODE_RELEASE=y`
     - `CONFIG_SECURE_FLASH_PSEUDO_ROUND_FUNC=y`
     - `CONFIG_ESP_CRYPTO_FORCE_ECC_CONSTANT_TIME_POINT_MUL=y`
     - `CONFIG_NVS_ENCRYPTION=y`
     - `CONFIG_NVS_SEC_KEY_PROTECT_NONE=y`
     - `CONFIG_MBEDTLS_HARDWARE_ECDSA_SIGN=y`
  4. Run read-only `espefuse --chip esp32p4 summary` on the bench unit and confirm **all 6 key blocks remain blank (`0` eFuses burned)**.
  5. Verify `tools/sign-release.sh` produces valid RSA-3072 signed `dks-bridge-p4-eth-ota.bin` and `dks-bridge-p4-wifi6-ota.bin` (`espsecure verify-signature --version 2`). If any release image carries more than one signature block (`C-22`, `UD-F25`), verify acceptance on the locked unit in `B-38`.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (dry prod bootloader sizes for `p4-eth` and `p4-wifi6`):**

---

### 4.4 ESP32-P4 Rev 3.x Dual-Variant & Production Lockdown Checks (`B-32` – `B-39`)

#### `B-32` — ESP32-P4 Dual-Board Bring-Up (`p4-eth` & `p4-wifi6`)
- **References:** `UD-F20`, `U-38`, `C-31`
- **Procedure:**
  1. **Step 1 (before flashing):** Run `esptool --chip esp32p4 chip-id` on both `p4-eth` (`ESP32-P4-POE-ETH`) and `p4-wifi6` (`ESP32-P4-NANO-WIFI6-DB`) and confirm Rev 3.x silicon (`chipRev >= 3.0`).
  2. Boot both boards and verify 32 MB HEX PSRAM at 200 MHz; record `esp_psram_get_size()` on both boards (Waveshare's `ESP32-P4-NANO-WIFI6-DB` guide says 16 MB in prose while naming a 32 MB part).
  3. Verify internal EMAC + IP101GRI RMII link at `100 Mbps full duplex` (`CRS_DV=28..MDIO=52`, `PHY_RST=51`, `REF_CLK=50`, PHY addr `1`) on both boards, and verify 802.3af PoE power stability on `p4-eth`.
  4. Verify simultaneous operation of the dedicated USB-C CH343P `UART0` (`GPIO37/38`) human console + Chromium Web Serial NDJSON provisioning while USB 2.0 HS OTG streams bidirectional data to the CH343 LoRa stick (via MX1.25-to-USB-A female cable on `p4-eth` and onboard Type-A receptacle on `p4-wifi6`).
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (`chipRev` on both boards, `esp_psram_get_size()` on `p4-eth` and `p4-wifi6`, PoE stability):**

---

#### `B-33` — `p4-wifi6` `ESP32-C5-MINI-1U` SDIO Bring-Up & Zero-Credential NVS Check
- **References:** `UD-F21`, `U-39`, `U-40`, `C-9`, `C-31`
- **Precondition:** **External dual-band antenna MUST be attached to the `ESP32-C5-MINI-1U` IPEX connector before powering on `p4-wifi6`.**
- **Procedure:**
  1. Boot `p4-wifi6` and verify 4-bit SDIO slot 1 (`D0=14..D3=17`, `CLK=18`, `CMD=19`, reset `GPIO54`) `esp_hosted` `3.1.0` transport attach against the onboard `ESP32-C5-MINI-1U`. Record the C5 slave firmware version and confirm C5 silicon revision is **ECO2 or later**. (If the factory C5 image is incompatible with `esp_hosted 3.1.0`, update the C5 slave firmware and record the procedure.)
  2. Verify dual-band `2.4 GHz` and `5 GHz` Wi-Fi 6 throughput and Ethernet-to-Wi-Fi failover.
  3. Verify Hosted VHCI NimBLE (`esp_hosted_bt_host_stack_setup()`) advertising and Security 2 GATT operation without SDIO stalls while Wi-Fi is associated.
  4. **Zero-credential slave NVS verification (`C-9`, `INV-14`):** After joining Wi-Fi and then running `wifi off` and `reset-settings`, read the `ESP32-C5`'s NVS partition on the bench unit and confirm it holds **no SSID and no passphrase** (`esp_wifi_set_storage(WIFI_STORAGE_RAM)` forwarded via `RPC_ID__Req_WifiSetStorage`).
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (C5 silicon rev, factory/updated slave fw version, C5 NVS dump verification):**

---

#### `B-34` — `p4-eth` Wireless-Off Enforcement & `GPIO35` RMII `TXD1` Isolation
- **References:** `UD-F21`, `UD-F22`, `U-41`
- **Procedure:**
  1. On `p4-eth`, confirm the console `help` and parser hide/reject `wifi`, `wifi off`, `setup-wifi`, and `ble start`.
  2. Confirm LAN HTTP and UART0 NDJSON `configure` return `field_not_allowed` for `wifiSsid`, `wifiPass`, and `wifiClear`.
  3. Confirm `hello.features` and `status_get` omit `"wifi"` and `"ble"`, and `info` reports `"wireless": false`.
  4. Run sustained `100 Mbps` Ethernet traffic across RMII `TXD1` (`GPIO35`) and confirm **zero packet errors and zero spurious button resets**.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-35` — Local Claim Code (`XXXX-XXXX`) Lifecycle & Console Reset Commands (`CC-13`, `CC-14`)
- **References:** `UD-F22`, `DC-15`, `DC-27`, `CC-13`, `CC-14`
- **Procedure:**
  1. Boot an unlinked bridge (`linked == 0`) and verify the 8-character Crockford Base32 claim code (`XXXX-XXXX`) prints on the `UART0` console banner and on `claim-code`, and appears in unlinked `info` and `GET /`.
  2. Confirm `hello` sends **only** `claimCodeHash` (`sha256("dks-claim-v1\n" + deviceId + "\n" + claimCode)`) while `linked == 0`, and that the raw `claimCode` never appears in `hello` or `logs_get`.
  3. Link the bridge (`linked == 1`) and confirm `claimCode` is immediately zeroized from RAM, omitted from `info`, `GET /`, and `hello`, and refused by `claim-code` on the console.
  4. Verify `reset-settings` and `factory-reset` interactive confirmation prompts (`YES` / `FACTORY-RESET`), refusal when an RCT or OTA is active (`AD-38`), and identity key behavior:
     - On `nvs_sw` bench units: `reset-settings` keeps `deviceId`; `factory-reset` erases `bridge_id` and generates a new software P-256 key on reboot;
     - On `ecdsa_efuse` locked units: both `reset-settings` and `factory-reset` preserve the permanent hardware-sealed `BLOCK_KEY5` `deviceId`.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-36` — Embedded `GET /` Local Setup Page & Pure-JS Security 2 Across Browsers
- **References:** `UD-F24`, `PC-21`, `AD-25`, `U-42`
- **Procedure:**
  1. Open `http://<bridge-ip>/`, `http://<bridge-ip>:80/`, and `http://<hostname>.local/` across desktop and mobile **Chrome**, **Safari**, and **Firefox**.
  2. Verify response headers: hash-based `Content-Security-Policy` (no `'unsafe-inline'`; confirm inline script and styles execute with zero CSP console violations in every browser), `Cache-Control: no-store`, `X-Content-Type-Options: nosniff`, and zero CORS headers.
  3. Verify `?serverHost=` handoff: visiting `http://<bridge-ip>/?serverHost=bridge.example.test` prefills the input without auto-submitting, removes the query string, requires clicking Save, and ignores invalid host values.
  4. Verify `Origin` enforcement: same-origin `Origin` (including via `:80`) is accepted; cross-origin `Origin` returns `403`.
  5. **Unlinked view (`linked == 0`):** Confirm `deviceId` and `claimCode` are displayed, network and server host fields save cleanly, and Wi-Fi credential fields are hidden on plain HTTP (`PC-7`).
  6. **Linked view (`linked == 1`):** Confirm `window.crypto.subtle === undefined` on plain `http://`, and verify the embedded pure-JS SHA-512 + AES-256-GCM + `BigInt` 3072-bit SRP6a client completes Security 2 sign-in and `configure` on both desktop and mobile browsers. Record SRP6a handshake duration in ms on desktop and phone.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (desktop & mobile Chrome/Safari/Firefox results, pure-JS SRP6a ms on desktop & phone):**

---

#### `B-37` — Dual-Variant OTA Safety (`p4-eth` vs `p4-wifi6`) & Cross-Track Boot Verification
- **References:** `UD-F20`, `UD-F23`, `UD-F25`, `DC-27`, `RC-26`, `SB-34`
- **Procedure:**
  1. **Cross-variant refusal:** Send an `ota_start` with `boardVariant: "p4-wifi6"` to a `p4-eth` bridge and confirm immediate refusal with `ota_variant_mismatch` and **zero HTTPS download requests** (and repeat sending `boardVariant: "p4-eth"` to `p4-wifi6`). Also verify the 288-byte OTA image header `project_name` check (`dks-bridge-p4-eth` vs `dks-bridge-p4-wifi6`) aborts if a mismatched binary is ever served.
  2. **Bench & production image verification (per `UD-F25`):**
     - Under `UD-F25` Option A: confirm the exact same signed `dks-bridge-<variant>-ota.bin` boots cleanly on **both** an unlocked bench board (`keySource: "nvs_sw"`, unencrypted `nvs`, 0 eFuses burned) and a locked production board (`keySource: "ecdsa_efuse"`, encrypted `nvs_keys`).
     - Under `UD-F25` Option B: verify the bench-track signed image on the bench board and the production-track signed image on the locked board, and exercise a signed key rotation to slot 1 and revocation of slot 0 on a sacrificial locked unit.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes:**

---

#### `B-38` — *[Wave F13 — HARDWARE-GATED: Execute ONLY After Explicit Owner Go-Ahead]* Locked ESP32-P4 Production Station Verification
- **References:** `UD-F18`, `UD-F23`, `UD-F28`, `AD-43`, `INV-33`, `C-14`, `U-43`, `docs/LOCKDOWN.md`
- **WARNING:** **IRREVERSIBLE HARDWARE OPERATION.** Never run on bench development boards (`INV-33`). Only execute on a designated production / sacrificial lock-down unit after `B-30`, `B-31`, and `B-37` pass and the owner gives explicit go-ahead.
- **Procedure:**
  1. **Step 1 — Provision `BLOCK_KEY5` FIRST (before Secure Boot burns `WR_DIS_RD_DIS`):** Provision the P-256 identity key in `BLOCK_KEY5` (`ESP_EFUSE_KEY_PURPOSE_ECDSA_KEY_P256`) using the method chosen in `UD-F28`.
  2. **Step 2 — Pre-boot eFuse inspection (`C-14`):** Run `espefuse --chip esp32p4 summary` **now, before first boot** (once Secure Download Mode is active after first boot, `espefuse` is blocked). Confirm `BLOCK_KEY5` has purpose `ECDSA_KEY_P256` and is read-protected, and `BLOCK_KEY0..KEY4` are still blank.
  3. **Step 3 — Flash signed production images & uninterrupted first boot:** Flash the RSA-3072 signed `DKS_PROD_LOCKDOWN=1` bootloader (`0x2000`), partition table (`0x10000`), and signed application, and allow an uninterrupted first boot so the bootloader enables Secure Boot v2 RSA-3072 (`BLOCK_KEY0..2`), Release XTS-AES-256 Flash Encryption (`BLOCK_KEY3..4`), `PSEUDO_ROUND_FUNC`, and Secure Download Mode.
  4. **Step 4 — Post-boot security inspection:** Run `esptool --chip esp32p4 get-security-info` and confirm Secure Boot v2, Flash Encryption, and Secure Download Mode flags are active and key purposes match `KEY0..2` Secure Boot digests, `KEY3..4` XTS-AES-256, and `KEY5` ECDSA P-256.
  5. **Step 5 — Runtime identity, NVS & console verification:**
     - Confirm `psa_export_public_key` (`PSA_KEY_LIFETIME_ESP_ECDSA_VOLATILE`) produces the expected `deviceId` and completes WebSocket challenge-response authentication;
     - Confirm `nvs_keys` + `nvs_flash_secure_init()` persists settings across reboot;
     - Confirm `status_get` reports `keySource == "ecdsa_efuse"`, `flashEncryptionEnabled == true`, and `nvsEncrypted == true`;
     - Confirm the USB-C `UART0` console (`status`, `reset-settings`, `factory-reset`) operates normally and `factory-reset` preserves the hardware-sealed `deviceId`.
- **Result:** `[ ] Pass` / `[ ] Fail` / `[ ] Deferred (Awaiting Owner Go-Ahead)`
- **Notes (unit serial/deviceId, pre-boot `espefuse` check, post-boot `get-security-info` output):**

---

#### `B-39` — USB-C CH343P `DTR`/`RTS` Behavior on `p4-eth` & `p4-wifi6`
- **References:** `C-10`, `PC-3`, `U-41`, `D-81`
- **Procedure:**
  1. **Default terminal open:** Open the USB-C CH343P `UART0` port on both `p4-eth` and `p4-wifi6` with a terminal's default settings (without `--noreset` / `--lower-dtr` / `--lower-rts`) and record whether the bridge resets.
  2. **De-asserted `DTR`/`RTS` open:** Open the port with `DTR` and `RTS` de-asserted (`picocom --noreset --lower-dtr --lower-rts`, and Chromium Web Serial calling `await port.setSignals({dataTerminalReady: false, requestToSend: false})` immediately after `open()`). Confirm **no bridge reset**, an active board session continues uninterrupted, and an unlinked bridge's RAM claim code (`XXXX-XXXX`) remains unchanged.
  3. **Deliberate `DTR` assertion during Ethernet traffic:** With the console open and `DTR` deliberately asserted (`RTS` released, pulling `GPIO35` / RMII `TXD1` low), run sustained Ethernet traffic and record whether transmit errors occur on RMII `TXD1`.
  4. **Chromium `open()` to `setSignals()` window:** Record the state of `DTR` and `RTS` on an oscilloscope or logic analyzer between `port.open()` and `port.setSignals({dataTerminalReady: false, requestToSend: false})` in Chromium.
- **Result:** `[ ] Pass` / `[ ] Fail`
- **Notes (default-open reset behavior, `DTR`-asserted Ethernet TX error count, Chromium `open()` signal trace):**
