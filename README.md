<div align="center">
  <img src="docs/icon.png" alt="DoorKing Gate Manager" width="96" />
  <h1>DoorKing Gate Manager — LoRa &amp; RS-232 Network Bridge</h1>
  <p><em>Multi-variant ESP-IDF v6.1.1 firmware (<code>v1.21.0</code>) for Waveshare ESP32-P4 PoE Ethernet and Wi-Fi 6 bridges connecting DoorKing Series-30 gate controllers to <a href="https://github.com/rouing/doorking-api"><code>doorking-api</code></a> over outbound TLS WebSockets.</em></p>
  <p>
    <a href="https://github.com/rouing/doorking-lora-bridge/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/rouing/doorking-lora-bridge/ci.yml?branch=main&style=flat-square&logo=githubactions&logoColor=white&label=CI%20build" alt="CI Build" /></a>
    <a href="https://github.com/rouing/doorking-lora-bridge/actions/workflows/release.yml"><img src="https://img.shields.io/github/actions/workflow/status/rouing/doorking-lora-bridge/release.yml?style=flat-square&logo=githubactions&logoColor=white&label=release%20build" alt="Release Build" /></a>
    <a href="https://github.com/rouing/doorking-lora-bridge/releases/tag/v1.21.0"><img src="https://img.shields.io/badge/release-v1.21.0-0078D4?style=flat-square" alt="Release v1.21.0" /></a>
    <a href="https://github.com/rouing/doorking-lora-bridge"><img src="https://img.shields.io/github/languages/top/rouing/doorking-lora-bridge?style=flat-square&logo=c&logoColor=white&color=A8B9CC" alt="Top Language: C" /></a>
    <a href="https://github.com/rouing/doorking-lora-bridge/commits/main"><img src="https://img.shields.io/github/last-commit/rouing/doorking-lora-bridge?style=flat-square&color=2EA44F" alt="Last Commit" /></a>
    <a href="LICENSE"><img src="https://img.shields.io/github/license/rouing/doorking-lora-bridge?style=flat-square&color=blue" alt="License: MIT" /></a>
  </p>
  <p>
    <a href="https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/"><img src="https://img.shields.io/badge/ESP--IDF-v6.1.1-E7352C?style=flat-square&logo=espressif&logoColor=white" alt="ESP-IDF v6.1.1" /></a>
    <img src="https://img.shields.io/badge/MCU-ESP32--P4%20Rev%203.x%20(RISC--V)-E7352C?style=flat-square&logo=riscv&logoColor=white" alt="ESP32-P4 Rev 3.x (RISC-V)" />
    <img src="https://img.shields.io/badge/Boards-P4--POE--ETH%20%C2%B7%20P4--NANO--WIFI6%20%C2%B7%20P4--NANO-0078D4?style=flat-square" alt="Boards: P4-POE-ETH · P4-NANO-WIFI6 · P4-NANO" />
    <img src="https://img.shields.io/badge/Serial-19200%208N1%20%C2%B7%20LoRa%20USB-2EA44F?style=flat-square" alt="Serial: 19200 8N1 · LoRa USB" />
  </p>
</div>

---

## About

`doorking-lora-bridge` (`DKS-RS232-USB-BRIDGE`) is the embedded ESP-IDF v6.1.1 firmware (`v1.21.0`) for Waveshare ESP32-P4 Rev 3.x (`ESP32-P4NRW32X`) network bridges in the **[DoorKing Gate Manager](https://github.com/rouing/doorking-api)** ecosystem.

The bridge hosts a DSD TECH `SH-L1A` USB-to-LoRa adapter (`0x10C4:0xEA60`, Silicon Labs CP210x, paired with a DSD TECH `SH-LM10A` DIN-rail DTU at the gate) or a Waveshare `USB-TO-LoRa-HF` stick (`0x1A86:0x55D3`, CH343, paired with an `SX1262-LoRa-DTU-HF`) on its USB 2.0 High-Speed OTG port at a fixed **19200 8N1** serial rate, dials out to [`doorking-api`](https://github.com/rouing/doorking-api) over an ECDSA P-256 authenticated `wss://` WebSocket on port `443`, and forwards DoorKing Series-30 RS-232 bytes between the server and the gate radio link (`serial_bridge`) without requiring site VPNs, static public IPs, or inbound port forwarding.

> **Hardware safety warning:** Before field installation, both the bridge's USB LoRa stick and the gate's DIN-rail LoRa DTU must be configured to **19200 8N1 transparent stream mode** on a PC.
> - **DSD TECH `SH-L1A` (`CP210x` `0x10C4:0xEA60`):** Uses a physical slide switch for configuration (no in-band `+++` AT escape and no `KEY` button). Configure it to `19200 8N1` on a PC, flip the switch to data mode, and plug it into the bridge.
> - **Waveshare `USB-TO-LoRa-HF` / `SX1262-LoRa-DTU-HF`:** Do **not** press the `KEY` button on the gate DTU after installation (a short tap switches it off RS-232; holding > 3 s factory-resets it to RS-485 9600 baud).

---

## Features

- **Three ESP32-P4 Hardware Variants:** Single codebase targeting the wired PoE **`ESP32-P4-POE-ETH`** (`p4-eth`, zero wireless ELF symbols), the dual-band Wi-Fi 6 + BLE 5 **`ESP32-P4-NANO-WIFI6-DB`** (`p4-wifi6`, with onboard `ESP32-C5-MINI-1U` over SDIO), and the Wi-Fi 6 + BLE 5 **`ESP32-P4-NANO`** (`p4-nano`, with onboard `ESP32-C6-MINI-1` over SDIO and automatic SDIO coprocessor OTA on version mismatch), sharing 100 Mbps RMII Ethernet, 32 MB 200 MHz HEX PSRAM, and a dedicated USB-C CH343P UART0 console.
- **Outbound ECDSA P-256 WebSocket Tunnel (`DC-1`–`DC-21`, `DC-27`):** Connects to `wss://<host>/api/bridge/v1` on TCP port `443` with CA-bundle TLS verification and hardware-sealed eFuse (`ecdsa_efuse` in `BLOCK_KEY5`) or NVS (`nvs_sw`) P-256 challenge-response signatures, credit-based flow control, and a unified 8 msg/s (burst 16) outgoing text pacer.
- **Gate-Owned Bridge Claiming & 8-Char Local Claim Code (`DC-15`, `CC-11`–`CC-13`):** Unlinked bridges generate a 40-bit Crockford Base32 Local Claim Code (`XXXX-XXXX` in `RTC_NOINIT_ATTR`) and send only `claimCodeHash` on the wire. Admins claim bridges directly into a gate from the [Web UI](https://github.com/rouing/doorking-webui), [Android app](https://github.com/rouing/doorking-android), or [Windows client](https://github.com/rouing/doorking-win) (**System Settings → Bridge devices** or **Add Gate**), with support for **Active** and **Standby** gate-owned bridges—or claim and assign on-site from the USB-C `dks> ` console via password-less `login` + the VT100 arrow-key gate menu.
- **Hardened Local Provisioning & Protocomm Security 2 (`PC-1`–`PC-21`):** Embedded `GET /` LAN setup page with build-time SHA-256 CSP hashes, `?serverHost=` handoff, USB-C UART0 / Web Serial NDJSON provisioning (`PC-3`), conditional BLE 5 recovery on `p4-wifi6` and `p4-nano` (`PC-2`, `PC-18`, `PC-19`), and pure-JS Protocomm Security 2 (`ESP_NG_3072` SRP6a + AES-256-GCM) with single-use online grants (`local_auth_grant`) and offline break-glass verifiers (`local_user_set`).
- **BetterCLI Serial Console (`esp_console` + `linenoise`):** Staged configuration workflow (`save [--no-restart]` / `discard` with a `dks*> ` dirty prompt), per-command `-h`/`--help` (`USAGE` + `EXAMPLES`), edit-distance `"Did you mean?"` command and subcommand suggestions, and rich runtime diagnostics (`tasks`, `heap`, `nvs dump|get` with automatic secret redaction, `loglevel [tag] <level>`, `diag`, `uptime`, `net`, `ntp`, `rtc`, `ota`).
- **Remote Administration & 300 s Auto-Revert Trial (`DC-21`, `RC-1`–`RC-14`):** Server-driven inspection of live status, heap/stack watermarks, sequence-numbered RAM logs (`logs_get`), radio recovery, and network/server reconfiguration (`config_set`) guarded by a 300-second auto-revert trial timer if the new configuration fails to reach `welcome`.
- **Cloud & Local Firmware Updates (`DC-25`, `RC-24`–`RC-26`):** Same-host HTTPS OTA (`ota_start`), **Local LAN HTTP OTA** (`POST /api/ota` via the embedded `GET /` setup page with pure-JS SHA-256 over plain `http://`), **BLE GATT OTA** (`d9a40003-7b3c-4f2e-9a1d-6c8e5f102b00` on `p4-wifi6` / `p4-nano`), and **USB-C App-Only Web Serial flash** (`0x30000`, preserving NVS, Wi-Fi, `deviceId`, and Security 2 keys). OTA updates check the board variant, size, SHA-256, and ESP-IDF image format, with 30-minute bootloader rollback protection. The bridge verifies RSA-3072 signatures only in builds configured to require signed updates; the default build configuration does not enable this.
- **Reproducible Containerized Toolchain:** All firmware builds, ASan/UBSan host unit tests (`components/dks_core`), libFuzzer parser harnesses (`test/fuzz/fuzz_parsers.c`), and release packaging run inside the digest-pinned ESP-IDF v6.1.1 Docker image (`tools/idf-image.txt`) with SHA-256 source tree verification (`tools/pinned-sources.sha256`).

---

## Supported Hardware Variants

A single repository builds three board variants (`DKS_VARIANT`), sharing the ESP32-P4's internal 100 Mbps EMAC + IP101GRI RMII PHY (`CRS_DV=28`, `RXD0=29`, `RXD1=30`, `MDC=31`, `TXD0=34`, `TXD1=35`, `TX_EN=49`, `REF_CLK=50` external 50 MHz input, `PHY_RST=51`, `MDIO=52`, PHY address `1`), 32 MB HEX PSRAM, and dedicated USB-C CH343P UART0 console (`GPIO37` TX / `GPIO38` RX):

| Variant (`DKS_VARIANT`) | Waveshare Board | Flash / PSRAM | Network & Radio Interfaces | USB 2.0 HS OTG Port (LoRa Stick) | `CONFIG_DKS_ENABLE_WIRELESS` |
|---|---|---|---|---|---|
| `p4-eth` *(default)* | `ESP32-P4-POE-ETH` | 32 MB flash / 32 MB HEX PSRAM | 100M Ethernet with PoE (wired-only; `wifi_mgr.c` and `prov_ble.c` are compiled out, zero wireless ELF symbols) | 4-pin MX1.25 connector (requires the included MX1.25-to-USB-A female adapter cable for the USB LoRa stick) | `n` |
| `p4-wifi6` | `ESP32-P4-NANO-WIFI6-DB` | 16 MB flash / 32 MB HEX PSRAM | 100M Ethernet + onboard `ESP32-C5-MINI-1U` (dual-band 2.4/5 GHz Wi-Fi 6 + BLE 5 over 4-bit SDIO slot 1: `D0=14`, `D1=15`, `D2=16`, `D3=17`, `CLK=18`, `CMD=19`, `RST=54`) | Onboard USB Type-A female port | `y` |
| `p4-nano` | `ESP32-P4-NANO` | 16 MB flash / 32 MB HEX PSRAM | 100M Ethernet + onboard `ESP32-C6-MINI-1` (2.4 GHz Wi-Fi 6 + BLE 5 over 4-bit SDIO slot 1: `D0=14`, `D1=15`, `D2=16`, `D3=17`, `CLK=18`, `CMD=19`, `RST=54`, with embedded SDIO coprocessor auto-OTA on version mismatch) | Onboard USB Type-A female port | `y` |

### Hardware Notes

- **Silicon revision:** All three variants set `CONFIG_ESP32P4_REV_MIN_300=y` so ESP32-P4 Rev v3.0, v3.1, and v3.2 (`ESP32-P4NRW32X`) boot cleanly.
- **USB 2.0 HS OTG host port:** `p4-eth` (`ESP32-P4-POE-ETH`) connects to the DSD TECH `SH-L1A` (`0x10C4:0xEA60`, CP210x) or Waveshare `USB-TO-LoRa-HF` (`0x1A86:0x55D3`, CH343) through the included **4-pin MX1.25-to-USB-A female adapter cable**. `p4-wifi6` (`ESP32-P4-NANO-WIFI6-DB`) and `p4-nano` (`ESP32-P4-NANO`) use their onboard **USB Type-A female port**.
- **External antenna required on `p4-wifi6` and `p4-nano`:** The `ESP32-C5-MINI-1U` (`p4-wifi6`) and `ESP32-C6-MINI-1` (`p4-nano`) modules require an external U.FL / IPEX antenna before enabling Wi-Fi or BLE.
- **ESP32-C6 automatic coprocessor OTA (`p4-nano`, `c6_ota.c`):** During `p4-nano` builds, `tools/build-c6-cp.sh` compiles the `esp_hosted` ESP32-C6 coprocessor firmware (`c6_cp_fw.bin`, with Wi-Fi + BLE HCI over SDIO) and embeds it into the ESP32-P4 image. At boot, `c6_ota_ensure_updated()` queries the onboard ESP32-C6 version over SDIO and automatically streams an update if the slave firmware is older than the embedded host version (capped at 2 attempts in `RTC_NOINIT_ATTR`, and deferred whenever the ESP32-P4 app slot is in `ESP_OTA_IMG_PENDING_VERIFY` so a host OTA never triggers an early reboot before `welcome`).
- **No mandatory runtime BOOT button or RGB LED (`UD-F22`, `INV-30`):** `GPIO35` (`BOOT`) is wired directly to Ethernet RMII `TXD1` on all boards and cannot be polled while Ethernet is active, and no `led_strip` driver is compiled in. First-time claiming uses the Local Claim Code (`DC-15`), local network setup uses the embedded `GET /` page (`PC-21`) or USB-C UART0 / BLE, and local resets use the USB-C UART0 console commands `reset-settings` and `factory-reset` (`CC-14`). Optional external header pins can be enabled via `CONFIG_DKS_EXT_BTN_GPIO` and `CONFIG_DKS_EXT_LED_GPIO` (both `-1` by default).

---

## Quick Start

```bash
# 1. Build all ESP32-P4 variants (p4-eth, p4-wifi6, and p4-nano) in the pinned ESP-IDF v6.1.1 Docker image
./tools/build.sh --all

# 2. Run the pure-C host unit test suite (Unity + cJSON + ASan + UBSan) and Node 24 simulator suite
./tools/test-host.sh
./tools/test-host.sh --selftest

# 3. Flash a brand-new board over the dedicated USB-C CH343P UART0 port
IMAGE="$(cat tools/idf-image.txt)"
PORT=/dev/ttyACM0
VARIANT=p4-eth   # or p4-wifi6 or p4-nano
docker run --rm -u "$(id -u):$(id -g)" \
  --tmpfs /opt/esp/root_managed_components:rw,mode=1777 \
  --group-add "$(stat -c %g "$PORT")" --device "$PORT" \
  -e HOME=/tmp -v "$PWD":/project -w /project "$IMAGE" \
  idf.py -B "build/$VARIANT" -p "$PORT" flash -a

# 4. Build signed release artifacts + manifests in dist/1.21.0/
DKS_OTA_SIGN_KEYS=/path/to/rsa3072-key.pem ./tools/release.sh
```

---

## Provisioning & Gate-Owned Bridge Claiming

By default, `CONFIG_DKS_DEFAULT_SERVER_HOST` is empty, so a newly flashed or reset bridge does not dial until configured locally (`PC-11`). Provision a bare host with optional `:443`, without a scheme or path. All local provisioning carriers share one JSON command contract (`info`, `identify`, `configure`, `ota_begin`, `ota_finish`, `ota_abort`) documented in [`docs/PROTOCOL.md`](docs/PROTOCOL.md).

**Upgrading from firmware that stored a server URL:** Do not install this upgrade as an OTA update. Use an app-only USB-C flash, then reprovision the server host (for example, `server set bridge.example.test` and `save`). Legacy server-URL settings are not read or migrated, and there is no rollback path to the older firmware.

### 1. Minimal Embedded Local Setup Page (`GET /`, `PC-21`)

All three variants (`p4-eth`, `p4-wifi6`, and `p4-nano`) serve a self-contained setup page on LAN HTTP port `80` and advertise `_http._tcp` + `_dks-bridge._tcp` (`id`, `fw`, `variant`) over mDNS (`PC-4`):

- **Direct browser access:** Open `http://192.0.2.10/` (the bridge's LAN IPv4 address) or `http://dks-bridge-cdef.local/` in any desktop or mobile browser (Chrome, Safari, iOS Safari, Firefox, Edge).
- **`?serverHost=` handoff from the DoorKing web app:** Navigating to `http://192.0.2.10/?serverHost=bridge.example.test` validates the host against `DC-1`, pre-fills the server host input without auto-submitting, and strips the query string from the address bar. Clicking **Save** applies the change and restarts the bridge (`PC-7`).
- **Hardened HTTP & CSP (`PC-14`, `PC-21`):** Requests must carry a `Host` header matching the bridge's IPv4 literal or `<hostname>.local`, an `Origin` header that is either absent or exact same-origin `http://<Host>`, and `X-DKS-Bridge: 1` on `POST`. The page is served with `Cache-Control: no-store`, zero CORS headers, and a strict Content-Security-Policy (`default-src 'none'; script-src 'sha256-...'; style-src 'sha256-...'; connect-src 'self'; ...`) whose SHA-256 script and style hashes are generated and linted at build time by `tools/gen_setup_csp.py`.
- **No Wi-Fi over plain HTTP (`PC-7`):** Plain LAN HTTP configures `serverHost`, `hostname`, and Ethernet DHCP/static IPv4 settings. Wi-Fi credentials are never accepted over unencrypted HTTP (`field_not_allowed`).
- **Linked `GET /` pure-JS Security 2 local sign-in (`PC-17`, `PC-21`):** Once `linked == 1`, plain `POST /api/prov/cmd` returns HTTP `401 auth_required`. Because browsers disable `window.crypto.subtle` on plain `http://` LAN IPs and `.local` hosts, `GET /` implements Protocomm Security 2 (`ESP_NG_3072` SRP6a + AES-256-GCM with `patch_ver = 1` nonce counter) in pure JS using `BigInt` and `crypto.getRandomValues()` over `POST /api/prov/sec2/session` and `POST /api/prov/sec2/cmd` (sending one `/sec2/cmd` at a time and discarding the session key on any error). On `p4-wifi6` and `p4-nano`, Wi-Fi credentials may be updated inside this encrypted Security 2 session; on `p4-eth`, Wi-Fi controls remain hidden.
- **Local LAN HTTP OTA (`POST /api/ota` via `GET /`):** The embedded `GET /` setup page includes a **Local Firmware Update (LAN OTA)** card (available unauthenticated while `linked == 0`, or after Security 2 sign-in when `linked == 1`). Because `window.crypto.subtle` is unavailable over plain `http://`, the page hashes the selected `.bin` image in pure JS (`sha256Hex`), calls `ota_begin` (`{op: "ota_begin", boardVariant, size, sha256}`) to mint a one-time upload token, and streams the image to `POST /api/ota` (`X-DKS-OTA-Token`, `Content-Type: application/octet-stream`), where `ota_mgr` verifies the SHA-256 digest and ESP-IDF image format before switching the boot partition and restarting. RSA-3072 signatures are verified only in builds configured to require signed updates.

### 2. Dedicated USB-C CH343P UART0 & Web Serial (`PC-3`)

Connect the board's **USB-C UART0** port (`GPIO37/38`, `115200 8N1`) to a computer for direct serial provisioning (used by both the human console and Chromium **Web Serial** in `web-ui/`):

- **Non-reset open rule:** Always de-assert both `DTR` and `RTS` immediately on open (`picocom -b 115200 --noreset --lower-dtr --lower-rts /dev/ttyACM0`, or `await port.setSignals({ dataTerminalReady: false, requestToSend: false })` right after `await port.open({ baudRate: 115200 })` in Web Serial) so `RTS` does not reset `EN` and `DTR` does not pull `GPIO35` (`RMII TXD1`) low.
- **NDJSON provisioning lines:** Any line starting with `{` is handled as a provisioning command without echoing the input line (keeping `wifiPass` off the serial echo) and answered with one JSON line:
  ```json
  {"op":"info"}
  {"op":"configure","serverHost":"bridge.example.test","hostname":"dks-bridge-cdef"}
  ```
- On `p4-wifi6` and `p4-nano`, UART0 also accepts `wifiSsid`, `wifiPass`, and `wifiClear: true`. On `p4-eth`, any Wi-Fi field returns `field_not_allowed`.

### 3. Bluetooth Availability Rules & BLE GATT OTA (`p4-wifi6` & `p4-nano`, `PC-2`, `PC-18`, `PC-19`, `UD-F26 = B`)

On `p4-wifi6` (`ESP32-P4-NANO-WIFI6-DB`) and `p4-nano` (`ESP32-P4-NANO`), where `CONFIG_DKS_ENABLE_WIRELESS=y`, NimBLE runs host-only over `esp_hosted` SDIO VHCI to the onboard `ESP32-C5-MINI-1U` or `ESP32-C6-MINI-1` coprocessor (compiled out completely on `p4-eth`). Per `UD-F26 = B`, the Hosted controller and NimBLE host initialize once at boot and are gated by advertising and connection control (`ble_gap_adv_start()` / `ble_gap_adv_stop()` / `ble_gap_terminate()`):

- **Always on while unlinked (`linked == 0`):** Advertises as `DKS-Bridge-XXXX` with GATT service `d9a40000-7b3c-4f2e-9a1d-6c8e5f102b00` (`bleReason: "unlinked"`).
- **Off while linked and connected (`linked == 1`):** Advertising stops and open BLE connections terminate once `welcome` is received (after any active Security 2 session closes or a `30 s` grace window).
- **10-minute offline auto-start & manual `ble start`:** If `linked == 1` and `600 s` elapse without `welcome`, BLE advertising starts automatically (`bleReason: "offline"`); an on-site operator can also run `ble start` on USB-C UART0 (`CC-13`, `bleReason: "manual"`). Post-link BLE writes require framed Protocomm Security 2 (`0x01`/`0x02` binary channels, `PC-18`) authenticated with the break-glass local user.
- **Characteristics:**
  - **Info (`d9a40001-7b3c-4f2e-9a1d-6c8e5f102b00`, Read):** Returns the cached per-connection `info` JSON (`PC-5`), with `claimCode` omitted so an unauthenticated bystander in radio range cannot read the claim code over the air (`UD-F27 = B`).
  - **Control (`d9a40002-7b3c-4f2e-9a1d-6c8e5f102b00`, Write + Notify):** Omits `BLE_GATT_CHR_F_WRITE_ENC` so Windows Chrome Web Bluetooth can connect and write while unlinked without OS pairing failures (NimBLE enables LE Secure Connections only, Just Works, no bonding). Uses `\n`-delimited JSON while unlinked, or `[0x01|0x02][2-byte BE length][payload]` Protocomm Security 2 frames (`MTU 517`, up to `2,048`-byte reassembly; SRP6a 3072-bit + AES-256-GCM) when `linked == 1`, disconnecting immediately if a notification fails. If you need confidential initial Wi-Fi setup without exposing credentials over radio, use **USB-C UART0** (plain LAN HTTP rejects Wi-Fi fields, and LAN Wi-Fi changes require a signed-in Security 2 session).
  - **OTA Data (`d9a40003-7b3c-4f2e-9a1d-6c8e5f102b00`, Write + Notify):** Bulk BLE GATT OTA streaming characteristic (`BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY`). Writes are accepted only while an `ota_begin` session is active (gated by Security 2 when `linked == 1`). After starting a session via `ota_begin` on the Control characteristic (`maxChunk: 496`), the client writes packets formatted as `[4-byte little-endian offset][payload]` (up to `512` bytes per write), receives progress notifications (`{"ok":true,"offset":N}`) every `16 KiB` window (`16,384` bytes) or on error (`{"ok":false,"error":"...","expectedOffset":N}`), and finalizes the update with `ota_finish` on the Control characteristic, which checks the SHA-256 and ESP-IDF image format. RSA-3072 signatures are verified only in builds configured to require signed updates.

### 4. 8-Char Local Claim Code, Gate-Owned Bridge Claiming & Break-Glass Recovery (`DC-15`, `RC-22`, `RC-23`)

Because `GPIO35` (`BOOT`) is shared with Ethernet RMII `TXD1`, local possession proof for claiming an unlinked bridge (`linked == 0`) uses an 8-character Crockford Base32 **Local Claim Code** (`XXXX-XXXX`, 40-bit entropy):

- **Where to read it:** Displayed on the embedded `GET /` setup page, returned in `claimCode` by LAN HTTP `GET /api/prov/info` and USB-C UART0 `{"op":"info"}`, and printed on the USB-C UART0 console at boot or via `claim-code` (`Claim Code: XXXX-XXXX`). Never included in BLE `info` replies.
- **Gate-Owned Bridge claiming:** Once the bridge dials `wss://<host>/api/bridge/v1` and enters `pending` state, a gate administrator claims it directly into a gate (via **System Settings → Bridge devices** or inline during **Add Gate** across Web UI, Android, and Windows) using its 16-hex `deviceId` and 8-character `claimCode` (`XXXX-XXXX`), or claims and assigns it from the on-site USB-C console using `login` (`CC-11`, `CC-12`). Each gate can own an **Active** `serial_bridge` and one or more **Standby** bridges for instant 1-click failover, remote administration, and revocation.
- **Survives software restarts (`UD-F27 = B`):** Held in `RTC_NOINIT_ATTR` memory with a CRC-32 so the code stays valid across the `1.2 s` restart triggered by `configure`. Regenerated on power-on reset, `reset-settings`, `factory-reset`, or when the server closes a pending connection with WebSocket code `4004` after 5 failed claim attempts.
- **Wire hash & zeroization on link:** Only `claimCodeHash = sha256("dks-claim-v1\n" + deviceId + "\n" + claimCode)` is sent in `hello` (`DC-6`). Once `local_user_set` (`RC-23`) is persisted (`linked == 1`), the claim code is zeroized in RAM and omitted from `info`, `GET /`, and `hello`.
- **Online grants & break-glass offline recovery (`PC-20`, `RC-22`, `RC-23`):** While online, the server can issue a single-use RAM-only `local_auth_grant` (TTL `30..600 s`, cleared on use or WS disconnect). For offline recovery, the server pushes a break-glass verifier (`local_user_set`, persisted in NVS `bridge_cfg` and reported as `localUserGen` in `hello`/`status`), which the server reveals and audit-logs only when the bridge is offline and re-rolls on reconnect. Five consecutive failed Security 2 `Cmd1` attempts on a transport trigger a `60 s` lockout (`auth_locked_out`) on that transport.

### 5. Local Surface Boundaries (`FW-1`–`FW-3`, `LS-1`, `PC-21`)

The local surface is restricted to provisioning and local OTA:

- **Local OTA sessions:** `POST /api/ota` requires a one-time `X-DKS-OTA-Token` minted by `ota_begin`, and BLE GATT OTA (`d9a40003-7b3c-4f2e-9a1d-6c8e5f102b00`) requires an active `ota_begin` session. When `linked == 1`, `ota_begin` requires a signed-in Protocomm Security 2 session. While `linked == 0`, no sign-in is required, so link the bridge promptly. Every upload is checked for board variant, size, SHA-256, and ESP-IDF image format; RSA-3072 signatures are verified only in builds configured to require signed updates.
- **No AT-command HTTP endpoint** (`/api/lora/at` is removed; radio AT commands never run over local HTTP).
- **No local log viewer, reboot, or factory-reset HTTP routes** (`/api/logs`, `/api/reboot`, `/api/factory-reset`, and `/api/config` are removed; local resets use the physical USB-C UART0 console).
- **No Wi-Fi SoftAP hotspot** (no fallback AP is ever started, and Wi-Fi credentials on `p4-wifi6` and `p4-nano` use `WIFI_STORAGE_RAM` in the driver).

---

## On-Site USB-C Console (`dks> ` / `dks*> `)

All three board variants provide an interactive BetterCLI console (`esp_console` + `linenoise`) and NDJSON provisioning endpoint (`main/console.c`, [`docs/PROTOCOL.md`](docs/PROTOCOL.md) `CC-1`–`CC-9`, `CC-11`–`CC-14`) on the dedicated **USB-C CH343P UART0** port (`GPIO37` TX / `GPIO38` RX) at **115200 8N1**. No external 3.3 V UART header adapter is needed, and this USB-C port is completely separate from the USB 2.0 High-Speed OTG host port used by the LoRa stick.

### Direct USB-C CH343P UART0 Connection & DTR/RTS Non-Reset Rule (`CC-1`, `PC-3`)

On all Waveshare ESP32-P4 boards, the CH343P's `DTR` and `RTS` pins drive the auto-download transistor circuit:

- **`RTS` drives `EN` (chip reset):** Asserting `RTS` when opening the serial port resets the ESP32-P4 and drops any active gate session.
- **`DTR` drives `GPIO35` (shared with Ethernet RMII `TXD1`):** Holding `DTR` asserted while `RTS` is released pulls `GPIO35` low and corrupts Ethernet transmit traffic.

Always open the USB-C UART0 console with **both DTR and RTS de-asserted** and hardware flow control disabled:

```bash
# picocom (recommended)
picocom -b 115200 --noreset --lower-dtr --lower-rts /dev/ttyACM0

# stty + cat / raw terminal (clear hupcl so close/open does not toggle DTR/RTS)
stty -F /dev/ttyACM0 115200 cs8 -cstopb -parenb -crtscts -hupcl raw -echo
```

- **PuTTY:** Under *Connection -> Serial*, set Speed to `115200`, Data bits `8`, Stop bits `1`, Parity `None`, and **Flow control: `None`** (ensure DTR/RTS are not asserted by your serial profile).
- **Web Serial clients (`web-ui/`):** Call `await port.setSignals({ dataTerminalReady: false, requestToSend: false })` immediately after `await port.open({ baudRate: 115200 })`.
- **Line discipline, staged prompt & log sharing (`CC-2`, `CC-3`, `AD-37`):**
  - **BetterCLI help & typo suggestions:** Every command supports `-h` / `--help` (or `help <command>` / `? <command>`) with `USAGE` and `EXAMPLES` blocks, plus edit-distance `"Did you mean?"` suggestions for mistyped commands and subcommands.
  - **Staged configuration (`dks*> ` prompt):** Configuration mutations (`net`, `server`, `ntp`, `wifi`) stage changes in RAM, switch the prompt from `dks> ` to `dks*> `, and print a reminder until committed atomically to NVS with `save` (or `save --no-restart`) or reverted with `discard`.
  - **Web Serial NDJSON (`CC-4`):** Any line whose first non-blank character is `{` is dispatched to the provisioning handler (`info`, `identify`, `configure`, `ota_begin`, `ota_finish`, `ota_abort`) with **zero input echo** (so `wifiPass` never echoes on UART0) and returns a single JSON line without a `dks> ` prompt.
  - **Shared output mutex (`AD-37`):** Console output and `ESP_LOG*` lines share a single-line mutex so lines never interleave. The log hook waits at most `5 ms` before falling back to the 16 KiB RAM `log_ring` buffer and incrementing the held-back counter. `log off` silences live UART0 logs (`log on` restores them), and interactive dialogs (`wifi setup`, `wifi eap set`, `reset-settings`, `factory-reset`, `radio at` / `radio recover`, `login`, `ota watch`) hold back UART0 log lines while running and print `(N log lines held)` on completion.

### Console Commands (`CC-6`, `CC-7`, `CC-11`–`CC-14`)

Wireless commands (`wifi`, `ble`) are compiled in only on `p4-wifi6` and `p4-nano` (`CONFIG_DKS_ENABLE_WIRELESS=y`). On `p4-eth`, they are omitted from `help` and rejected as unknown commands (`UD-F21`):

| Command | Group | Board Variant | Description |
|---|---|---|---|
| `help [cmd]` / `? [cmd]` | System | All | Lists grouped commands or shows `USAGE` and `EXAMPLES` for `<cmd>` (all commands also accept `-h` / `--help`) |
| `id` | System | All | Shows `Bridge ID`, `boardVariant`, `keySource`, and claim code state |
| `claim-code` | System | All | Prints `Claim Code: XXXX-XXXX` directly to UART0 while unlinked (`linked == 0`, never written to `log_ring`), or reports that the bridge is already linked (`CC-13`) |
| `status` | System | All | Prints firmware, `boardVariant`, `chipRev`, `keySource`, `linked`, uptime, reset reason, network link/IPv4, server host/stage/state, serial ready (`19200`), USB VID:PID, and `radio` state |
| `uptime` | System | All | Prints formatted uptime, local/UTC time, reset reason, and free internal/PSRAM memory |
| `diag` | Diagnostics | All | Prints heap watermarks, task stack minimums, security state (`flashEncryptionEnabled`, `nvsEncrypted`), and cached core-dump crash summary (auto-erased after display) |
| `tasks` | Diagnostics | All | Prints FreeRTOS task states (`Run`/`Rdy`/`Blk`/`Sus`), priorities, core affinity, and stack high-water marks in bytes |
| `heap` | Diagnostics | All | Prints free, minimum-free, largest free block, and fragmentation percentage across `Internal SRAM`, `DMA SRAM`, and `PSRAM` |
| `nvs dump [namespace]` | Diagnostics | All | Dumps NVS keys, types, and non-secret values across all namespaces or `[namespace]` (secret keys and namespaces are always masked) |
| `nvs get <namespace> <key>` | Diagnostics | All | Reads a single NVS entry (`<namespace>.<key>`), masking any secret key (`pass`, `priv`, `secret`, `key`, `ver`, `salt`, `tok`, `lu_user`, `prev_net`, `claim`, `nvs_keys`) |
| `loglevel [tag] <level>` | Diagnostics | All | Sets runtime `ESP_LOG` verbosity (`none\|error\|warn\|info\|debug\|verbose`) for a specific tag or `*` (all tags) |
| `logs` | Diagnostics | All | Prints buffered console and system log lines from the 16 KiB `log_ring` |
| `log <on\|off>` | Diagnostics | All | Enables or disables live `ESP_LOG*` output on UART0 (`log_ring` always records) |
| `save [--no-restart]` | Configuration | All | Commits staged configuration changes (`dks*> `) to NVS and restarts in `2 s` if required (unless `--no-restart` is passed) |
| `discard` | Configuration | All | Discards staged configuration changes (`dks*> `) and restores persisted runtime settings |
| `net` | Network | All | Manages Ethernet (`dhcp`, `static <ip> <mask> [gw] [dns]`, `hostname [name]`, `eth [status\|auto\|100full\|100half\|10full\|10half]`), `mdns`, `dns`, `syslog`, `watchdog`, and diagnostics (`info`, `ping`, `lookup`, `test`) |
| `ntp` | Network | All | Configures SNTP time sync (`status`, `server [host]`, `clear`, `enable`, `disable`, `sync`, `tz [tz]`) |
| `rtc` | Network | All | Views or sets the system clock (`status`, `set <YYYY-MM-DD> <HH:MM:SS>`, `sync`) subject to the monotonic clock floor |
| `server [set <host[:443]>\|clear]` | Network | All | Shows or stages the server host (`DC-1`) or clears it to default |
| `wifi` | Network | `p4-wifi6` & `p4-nano` | Shows Wi-Fi status, runs interactive `wifi setup` (scan, hidden password prompt, `20 s` test join), stages `wifi off`, or configures 802.1X Enterprise (`wifi eap [status\|set <peap\|ttls> <ssid> <user> [identity]\|clear]`) |
| `ble [status\|start\|stop]` | Network | `p4-wifi6` & `p4-nano` | Shows BLE provisioning status or manually starts/stops offline Bluetooth recovery (`CC-13`) |
| `radio [at <cmd...>\|recover]` | Radio & Cloud | All | Shows USB radio state (`19200 8N1`), runs a guarded Radio Command Transaction (`1..8` `RC-9` AT commands), or recovers stream mode |
| `login` | Radio & Cloud | All | Password-less device-code sign-in over the server WebSocket (`CC-11`) followed by the GRUB-style VT100 arrow-key gate picker menu (`CC-12`) |
| `ota [status\|watch\|update <latest\|ver>]` | Maintenance | All | Shows running partition/OTA state, watches live progress bar (`Ctrl-C`/`q` detaches), or requests a server OTA update |
| `restart` | Maintenance | All | Checks the restart gate (`session_open` / `busy`) and reboots |
| `reset-settings [-y\|--yes]` | Maintenance | All | Erases `bridge_cfg`, clears `RTC_NOINIT_ATTR` state, rotates to a fresh Local Claim Code, preserves the P-256 identity key, and restarts (`CC-14`) |
| `factory-reset [-y\|--yes]` | Maintenance | All | Erases `bridge_cfg` and `bridge_id`, clears `RTC_NOINIT_ATTR` state, and restarts (`CC-14`) |

### Console Sign-In & Gate Menu (`login`, `CC-11`, `CC-12`)

An on-site operator connected over the USB-C CH343P UART0 console (`GPIO37/38`) can claim an unlinked bridge and/or assign it to a gate without typing an account password on the bridge (`INV-29`):

1. **Run `login`:** If the bridge is offline (no active `welcome`), `login` prints `Offline: server sign-in unavailable (local settings still work without sign-in)` and returns to `dks> `.
2. **Approve device code:** When online, the console holds back live UART0 logs (`AD-37`) and prints an 8-character code (`XXXX-XXXX`) and approval URL (`https://<host>/approve`). Open the URL in your browser or DoorKing app to approve (or press `Esc`, `q`, or `Ctrl-C` on the console to cancel).
3. **Pick a gate:** Once approved, the console renders a GRUB-style reverse-video gate menu:
   - **ANSI terminals (`minicom`, `picocom`, `screen`, PuTTY):** Use **Up/Down** arrow keys (`ESC [ A`/`B` or `ESC O A`/`B`) to highlight a gate and press **Enter** to assign (`Esc`/`q`/`Ctrl-C` cancels).
   - **Dumb terminals:** Type the gate number **`1..N`** and press **Enter**.
4. **Audit & resume:** The server verifies `gate-admin` permission, updates the assignment, writes an audit log entry with the operator's identity, and the console prints `(N log lines held)` if any logs arrived during the dialog.

### Claiming and Local Resets (`claim-code`, `reset-settings`, `factory-reset`)

Because `GPIO35` (`BOOT`) is shared with Ethernet RMII `TXD1` on all three ESP32-P4 boards, claiming and local resets run from the USB-C UART0 console (`CC-13`, `CC-14`):

- **`claim-code`:** Prints the unlinked 8-character Crockford Base32 Local Claim Code (`XXXX-XXXX`) directly to UART0 without writing it to `log_ring`. Once `linked == 1`, the claim code is zeroized in RAM and `claim-code` reports `Bridge is already linked; claim code cleared. Run 'reset-settings' to unlink.`
- **`reset-settings` (replaces 5 s BOOT hold):** Refuses if a board session (`session_open`) or RCT (`busy`) is active, then prompts `Type RESET to erase settings (keeps identity key): ` (or accepts `--yes`). Wipes NVS `bridge_cfg` and restores the server host to `CONFIG_DKS_DEFAULT_SERVER_HOST`, clears the persisted backoff wait, generates a fresh Local Claim Code on reboot, and keeps the device's P-256 identity key.
- **`factory-reset` (replaces 15 s BOOT hold):** Refuses if a board session or RCT is active, then prompts `Type FACTORY-RESET to erase settings and software identity key: ` (or accepts `--yes`). Wipes both `bridge_cfg` and `bridge_id` and clears the `RTC_NOINIT_ATTR` record:
  - On **unlocked bench units (`keySource == "nvs_sw"`)**, a new P-256 software key pair and `deviceId` are generated on next boot.
  - On **locked production units (`keySource == "ecdsa_efuse"`)**, the hardware-sealed P-256 private key in eFuse `BLOCK_KEY5` is permanent and cannot be erased; the console prints `Warning: hardware ECDSA eFuse key in BLOCK_KEY5 is immutable; NVS settings erased, hardware identity unchanged. Restarting.`

---

## Hardware & Radio Safety Notes

### Fixed 19200 8N1 Serial Rate, Radio AT Control & `KEY` Button Safety (`UD-F4 = A`, `AD-17`, `U-30`)

- **Fixed 19200 8N1 serial rate (`UD-F4 = A`, `DC-18`):** The bridge opens allow-listed USB LoRa sticks—either the DSD TECH `SH-L1A` (`0x10C4:0xEA60`, Silicon Labs CP210x) or the Waveshare `USB-TO-LoRa-HF` (`0x1A86:0x55D3`, CH343)—exclusively at **19200 8N1**. Both the bridge's USB stick and the gate's DIN-rail DTU must be configured to **19200 8N1 transparent stream mode** on a PC before field installation (`9600` baud and dynamic speed-change commands `radio baud` / `serial_baud_set` are not supported).
- **DSD TECH `SH-L1A` (`CP210x` `0x10C4:0xEA60`, paired with `SH-LM10A` DIN DTU):** Uses a physical slide switch for configuration (it has **no** in-band `+++` AT escape sequence and **no** `KEY` button). On a PC, slide the switch to configuration mode, set both the `SH-L1A` stick and the gate's `SH-LM10A` DTU to `19200 8N1` with matching RF parameters, flip the slide switch back to data mode, and plug the `SH-L1A` into the bridge. Because it has no in-band `+++` escape or `KEY` bootloader button, in-band `radio at` / `radio recover` and Wave F9 stick firmware updates do not apply to the `SH-L1A`.
- **Waveshare `USB-TO-LoRa-HF` (`CH343` `0x1A86:0x55D3`, paired with `SX1262-LoRa-DTU-HF`):** Ships from the factory at `115200 8N1` while the `SX1262-LoRa-DTU-HF` DIN-rail unit ships at `RS485 9600 8N1`; configure both to `19200 8N1` transparent stream mode (`AT+MODE=1`, `AT+COMM="8N1"`, `AT+RSSI=0`, `AT+KEY=0`, matching channel/SF/BW/NETID) on a PC before installation.
- **Far gate DTU is configured on site only:** The gate DTU parses configuration commands only on its local interface and never over RF. Changing channel, spreading factor, bandwidth, network ID, or address on the bridge's USB stick requires matching changes on the gate DTU on site. `AT+KEY=0` is required on both radios (non-zero keys corrupt Series 30 framing with AES padding bytes).
- **`RC-9` radio AT commands disabled until bench check `B-2` (`s_default_profile.verified = false`), no raw AT console mode:** There is no raw AT console mode (`radio raw` is removed). For sticks that support in-band `+++`, `radio at` and `radio recover` use guarded Radio Command Transactions (RCT) with the exclusive `RCT` serial owner token, a `20,000 ms` total time budget, a quiet-line pre-check (`10 s` idle, `60 s` after any cut session, `60 s` since USB stick open), exact `+++\r\n` entry reply confirmation plus `300 ms` silence (and when entry echoes `+++\r\n`, a second `+++\r\n` confirm probe requiring `\r\nERROR\r\n` + `300 ms` silence) before sending any `AT+...` command, and no `AT+EXIT\r\n` after a silent command timeout (`INV-12`). The `RC-9` grammar allow-lists `SF`, `BW`, `CR`, `PWR`, `NETID`, `LBT`, `MODE=1`, `TXCH`, `RXCH`, `RSSI=0`, `ADDR`, `KEY=0`, `COMM="8N1"`, bare `AT+VER` / `AT+HELP`, and query-only `AT+BAUD?`, while refusing `AT+BAUD=`, `EXIT`, `+++`, `ATE`, `ALLP`, `RESTORE`, `REBOOT`, and `PORT`. Until bench check `B-2` in [`docs/BENCH.md`](docs/BENCH.md) verifies the stick's exact AT replies at 19200 8N1 and populates `components/dks_core/src/at_profile.c`, `"radio_at"` is omitted from `hello.features` and every `radio at` / `radio recover` or remote `radio_at` / `radio_recover` request fails closed before writing any byte:
  ```text
  error: radio_profile_unverified: AT control is disabled until the radio's replies are verified on the bench.
  ```
- **Waveshare stick plugged in with `KEY` held -> `radio_update_mode` (`WF-1`, `DC-11`):** Holding `KEY` during the 4 s boot window erases app flash and enters bootloader firmware-update mode at `115200 8N1`. Because the bridge speaks `19200 8N1`, it normally sees framing garbage or silence and returns `radio_no_entry_reply`; the `3F 3E` (`?>`) latch remains as a fail-closed safeguard that writes nothing further, sets `radio` to `"unknown"`, latches `update_mode = true` in `RTC_NOINIT_ATTR`, returns `radio_update_mode` on RCTs, and **refuses all board sessions** (`session_ack` `state: "busy"`, `reason: "radio_update_mode"`). Unplugging and replugging clears only the bridge's software latch, not erased flash; recovery requires reflashing the stick on a computer at `115200 8N1`.
- **Waveshare USB stick `KEY` button hazard (4 s power-on window):** On the Waveshare stick, holding `KEY` during the **4 s boot window** immediately erases app flash (recovery requires reflashing on a computer at `115200 8N1`). Holding `KEY` for **`>= 1 s` while the app is running** factory-resets the stick back to `115200 8N1`, breaking the bridge's fixed `19200 8N1` serial link until the stick is reconfigured on a computer.
- **Waveshare gate DTU `KEY` button hazard on site (`SX1262-LoRa-DTU-HF`):** Do not press `KEY` on the Waveshare gate DTU after installation:
  - A **short tap** after boot cycles the DTU's physical serial interface through `RS485 -> RS232 -> RS422`, moving it off `RS-232`.
  - A **long hold** (> 3 s after boot) factory-resets the DTU to `RS485 9600 8N1`.
  - Either action immediately cuts RS-232 communication with the DoorKing gate board until reconfigured on site.
- **Stick firmware updates (not supported through the bridge):** **USB LoRa stick firmware is never updated through the bridge.** The DSD TECH `SH-L1A` has no `KEY` bootloader button, and Wave F9 (Waveshare stick updates through the bridge) was dropped on `2026-12-27` after static analysis proved the bootloader erases app flash on entry and never emits `3F 3E 01 0A` unprompted (`INV-20`). Update radio hardware on a computer away from the gate before installation. In [`docs/PROTOCOL.md`](docs/PROTOCOL.md), `DC-22` and `RC-15` through `RC-21` (and `CC-10`) remain reserved.

---

## Server Protocol & Remote Administration

### How the Bridge Talks to `doorking-api`

Full wire specification, message schemas, and state machines are documented in [`docs/PROTOCOL.md`](docs/PROTOCOL.md) (`DC-1` through `DC-21`, `DC-23` through `DC-27`, `PC-1` through `PC-21`, `CC-1` through `CC-9`, `CC-11` through `CC-14`, `RC-1` through `RC-14`, `RC-22` through `RC-26`, and RCT).

- **Outbound TLS WebSocket (`DC-1`, `DC-4`, `DC-20`):** Dials `wss://<host>/api/bridge/v1` on port `443` (any valid hostname, no compiled-in allow-list) with CA-bundle TLS verification, `Authorization: DKS-Bridge <deviceId>`, and `User-Agent: dks-bridge/<version>`. Built on ESP-IDF v6.1.1, which delivers WebSocket frames coalesced into the same TLS record as the HTTP `101 Switching Protocols` response.
- **ECDSA P-256 Challenge / Auth (`DC-2`, `DC-3`, `DC-5`):** On connect, the server sends a `challenge` nonce; within 10 s the bridge signs `dks-bridge-auth-v1\n<host>\n<deviceId>\n<nonce>` (`<host>` lowercase without `:443`) using its hardware eFuse key (`ecdsa_efuse` in `BLOCK_KEY5`) or bench NVS key (`nvs_sw`) and replies with `auth` carrying its 91-byte SPKI DER public key and ASN.1 DER ECDSA-SHA256 signature.
- **`hello` Hardware Metadata & Local Claim Code (`DC-6`, `DC-15`, `DC-27`):** After `welcome`, the bridge sends `hello` with `board`, `boardVariant` (`"p4-eth"` | `"p4-wifi6"` | `"p4-nano"`), `chipRev`, `keySource` (`"ecdsa_efuse"` | `"nvs_sw"`), `serialBaud: 19200`, and dynamic `features`. While unlinked (`linked == 0`), firmware keeps a 40-bit Crockford Base32 Local Claim Code (`XXXX-XXXX`) in `RTC_NOINIT_ATTR` across software restarts (`UD-F27 = B`, omitted on BLE `info`, regenerated on power-on reset, `reset-settings`, `factory-reset`, or close code `4004`) and sends only `claimCodeHash = sha256("dks-claim-v1\n" + deviceId + "\n" + claimCode)` on the wire.
- **Sessions, Credits & Unified Text Pacer (`DC-10`–`DC-12`):** Raw Series 30 RS-232 bytes travel in binary frames (`<= 1,024` bytes) at fixed `19200 8N1` (`DC-18`). Sessions use integer `uint32` IDs, discard stale buffers in both directions before sending `session_ack` (`open`), and bound session close drain to `4,000 ms` (or first serial write timeout). Cumulative `credit` frames (`200 ms` active / `100 ms` min zero-gap) and all other outgoing JSON text frames pass through a single token-bucket pacer at **8 messages/s, burst 16** (`UD-F7 = B`).
- **Telemetry, Errors & Back-Off (`DC-4`, `DC-7`, `DC-13`, `DC-14`):** Periodic `status` reports `RTC_NOINIT_ATTR`-backed radio state (`"ok"`, `"busy"`, `"unknown"`), byte counters, and `dropped` count. Every dropped byte or USB unplug is reported via `error` (`overflow`, `serial_unavailable`, `serial_write_timeout`, `usb_disconnected`, `radio_command_mode`), and HTTP/WebSocket refusals follow deterministic back-off (`1013 -> 60 s`, `3xx -> 30 min`, `4001 -> 5 min`, `4003 -> 1 h`, `4004 -> 5 min` + claim code rotation).

### Remote Administration & 300 s Auto-Revert Trial (`DC-21`, `RC-1`–`RC-14`)

Once authenticated in server state `unassigned` or `assigned`, the bridge advertises `"admin"` in `hello.features` and handles server-driven `admin` / `admin_result` requests (`DC-21`, [`docs/PROTOCOL.md`](docs/PROTOCOL.md) `RC-1`–`RC-14`) within a 4,096-byte JSON frame limit and single in-flight concurrency gate:

- **Diagnostics & logs (`status_get`, `config_get`, `logs_get`):** Report hardware/security metadata (`boardVariant`, `chipRev`, `keySource`, `flashEncryptionEnabled`, `nvsEncrypted`), heap/stack watermarks, network/serial/radio/clock state, current configuration (omitting Wi-Fi fields on `p4-eth`), and sequence-numbered `log_ring` paging (`since`/`next`/`lost`, never logging secrets or `claimCode`). These read-only ops continue to work while a gate session is open.
- **Configuration with 300 s auto-revert trial (`config_set`):** Updates `hostname`, Ethernet DHCP/static IPv4 settings, and `serverHost` (`DC-1`), saves the prior values to NVS, and restarts with a 300 s trial timer (`{"restarting":true,"trial":true,"trialSeconds":300}`). A non-trial reply includes `"trial":false`. Reaching authenticated `welcome` within 300 s commits the change; otherwise the bridge reverts and restarts.
- **Radio & lifecycle (`radio_at`, `radio_recover`, `restart`):** Refused with `session_open` while a gate session is active or `busy` while another op/RCT is in flight. `radio_at` and `radio_recover` share the guarded RCT state machine and `RC-9` AT allow-list (`19200 8N1` only), and `restart` passes through `dks_restart` without opening a local provisioning window.

---

## Reliability, OTA Updates & Security Limits

### Runtime Reliability & Recovery

- **RISC-V task stack budgets & 32 MB HEX PSRAM ring buffer (`D-2`, `D-12`):** Task stacks are sized for ESP32-P4 RISC-V (`riscv32-esp-elf-gcc` 15.2, Picolibc, Mbed TLS 4.1.1 / PSA Crypto, and USB 2.0 HS OTG host): `console` uses 12,288 bytes (with static line/menu buffers); `main`, WebSocket client, remote admin (`dks_admin`, using static off-stack buffers), `dks_ota`, `httpd`, and (on `p4-wifi6` / `p4-nano`) `nimble_host` run with 8,192-byte stacks; `ws_supervisor` uses 6,144 bytes; `supervisor`, `ws_serial_writer`, `ws_serial_reader`, `ws_text_tx`, and `sys_evt` (`CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE=4096`) use 4,096 bytes. Runtime diagnostics (`diag.c`) track stack high-water marks across application and system tasks (`sys_evt`, `esp_timer`, `tcpip`, `emac_rx`, USB host, `httpd`, and `nimble_host` / `esp_hosted` on `p4-wifi6` and `p4-nano`) along with minimum free internal SRAM. All three boards provide 32 MB of 200 MHz HEX PSRAM (`CONFIG_SPIRAM_MODE_HEX=y`); the 512 KiB server-to-serial ring buffer is allocated strictly in PSRAM with no silent 32 KiB internal-SRAM fallback (`WS_FALLBACK_RINGBUF_BYTES` is removed, and a PSRAM allocation failure is treated as a fatal hardware fault).
- **30 s Task Watchdog & 5 s sliced waits (`D-7`):** `esp_task_wdt` is configured with a 30 s panic timeout (`CONFIG_ESP_TASK_WDT_TIMEOUT_S=30`, `CONFIG_ESP_TASK_WDT_PANIC=y`). The system supervisor, WebSocket link supervisor (`ws_supervisor`), serial reader (`ws_serial_reader`), serial writer (`ws_serial_writer`), outgoing text pacer (`ws_text_tx`), remote admin worker (`dks_admin`), and UART0 console (`console`) all subscribe to the Task Watchdog and slice blocking waits into at most 5 s intervals (`<= 5 s` per wait slice, no single blocking call `> 10 s`) with `esp_task_wdt_reset()` between slices. Blocking WebSocket client teardown (`esp_websocket_client_stop` / `esp_websocket_client_destroy`) runs in a dedicated unsubscribed helper task while `ws_supervisor` waits in 5 s slices up to 60 s before triggering a gated recovery restart (`AD-38`).
- **OTA rollback protection (`D-5`, `AD-26`, `AD-42`):** Bootloader rollback is enabled (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`). A newly booted OTA image enters `ESP_OTA_IMG_PENDING_VERIFY` and is marked valid via `esp_ota_mark_app_valid_cancel_rollback()` only after the bridge completes its first authenticated server handshake and receives `welcome`. If a new image crashes or trips the Task Watchdog before `welcome`, the bootloader automatically rolls back to the previous 4 MiB OTA slot (`ota_0` / `ota_1`); if it keeps running for `30` minutes without reaching `welcome`, the firmware self-rolls back via `esp_ota_mark_app_invalid_rollback_and_reboot()`.

### Cloud HTTPS OTA & Local OTA Options (`DC-25`, `RC-24`–`RC-26`, Wave F12)

- **Cloud HTTPS OTA (`ota_start` / `ota update`):** `ota_start` sends `{releaseId, version, boardVariant, sha256, size, otaToken, pqSig?}` without a URL (or an on-site operator runs `ota update latest|<version>` on the USB-C console). The bridge constructs `https://<serverHost>/api/bridge/v1/ota/<releaseId>` itself, authenticates with `Authorization: Bearer <otaToken>`, refuses any `3xx` redirect (`ota_redirect_refused`, zero requests to redirect targets), and streams `ota_progress` / `ota_result`.
- **Local LAN HTTP OTA (`POST /api/ota` via `GET /`):** From the embedded `GET /` setup page over plain `http://` (unauthenticated while `linked == 0`, or after pure-JS Protocomm Security 2 sign-in when `linked == 1`), the browser computes a pure-JS SHA-256 digest of the selected `-ota.bin` image, calls `ota_begin` (`{op: "ota_begin", boardVariant, size, sha256}`) to obtain a one-time 32-hex `uploadToken`, and streams the binary to `POST /api/ota` (`X-DKS-OTA-Token`).
- **BLE GATT OTA (`d9a40003-7b3c-4f2e-9a1d-6c8e5f102b00` on `p4-wifi6` & `p4-nano`):** Over Web Bluetooth in `web-ui/` (or any BLE client), the client sends `ota_begin` on the Control characteristic (`d9a40002-...`, inside Security 2 when `linked == 1`), streams `[4-byte LE offset][payload]` chunks (`<= 496` payload bytes) to the OTA Data characteristic (`d9a40003-7b3c-4f2e-9a1d-6c8e5f102b00`) with 16 KiB window ACK notifications, and commits via `ota_finish`.
- **USB-C App-Only Web Serial Flash (`0x30000`, preserves NVS & Wi-Fi):** In the DoorKing Web UI (**System Settings → Bridge devices → Flash Firmware over USB-C**), administrators can choose between a **Full Merged Flash (`0x0`, factory erase)** using `dks-bridge-<variant>-merged.bin` or an **App-Only Update (`0x30000`)** using `dks-bridge-<variant>-ota.bin` with `eraseAll: false`, which writes only the `ota_0` application partition and preserves NVS. When upgrading from URL-based firmware, reprovision the server host after flashing.
- **Multi-variant safety (`RC-26`):** Both cloud and local OTA reject any mismatched `boardVariant` (`ota_variant_mismatch` / `variant_mismatch`) before writing to flash, and the downloader inspects `esp_app_desc_t.project_name` (`dks-bridge-p4-eth`, `dks-bridge-p4-wifi6`, or `dks-bridge-p4-nano`) at offset `80` in the first `288` bytes before calling `esp_ota_begin()`.
- **RSA-3072 signing & reserved `pqSig`:** `tools/sign-release.sh` wraps `espsecure sign-data --version 2` and `espsecure verify-signature --version 2` for up to 3 RSA-3072 keys supplied via `DKS_OTA_SIGN_KEYS`. `ota-manifest.json` and `ota_start` also reserve an optional `pqSig` metadata slot (`{alg, keyId, sigB64}` or `null`).
- **Flash ELF core dump & auto-erase (`AD-26`):** Panic core dumps are written in ELF format with SHA-256 integrity checks (`CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y`) to the dedicated `coredump` flash partition (`AD-26`, 64 KiB budget in `0x40000` partition at `0x830000`, marked `encrypted` so dumps are XTS-AES-256 encrypted under Flash Encryption on locked production units and stored in plain flash on unlocked bench units). At boot, `diag_init()` caches the ELF summary into RAM via `esp_core_dump_get_summary()`; `diag_get_crash_summary()` serves it once to console `diag` or server `status_get` and schedules `diag_poll_pending_erase()` to erase the flash partition outside the mutex when no session is active.
- **Identity diagnostics (`D-6`, `UD-F22`, `UD-F23`):** `device_identity_init()` reports both `keySource` (`"ecdsa_efuse"` when using the hardware-sealed ECDSA P-256 key in eFuse `BLOCK_KEY5` on locked production units vs. `"nvs_sw"` when using the PSA Crypto P-256 key in NVS `bridge_id` on unlocked bench units) and the boot initialization/regeneration reason (`loaded`, `generated_first_boot`, `regenerated_corrupt`, `generated_nvs_erased`, or `efuse_hardware`). Both `keySource` and the init/regeneration reason are logged at boot, displayed in console `status`/`diag` and server `status_get`, and indicated on the optional external LED when `CONFIG_DKS_EXT_LED_GPIO >= 0`.

### Security Limits

- **Physical key extraction (`SEC-2`):** Production units lock down flash, PSRAM, and the hardware-sealed ECDSA P-256 identity key in eFuse (`BLOCK_KEY5`, never readable by software) with Flash-Encryption-protected `nvs_keys` in Wave F13. Unlocked bench units burn zero eFuses (`nvs_sw` + plain NVS), so physical extraction of NVS secrets remains an accepted limit on bench hardware.
- **Radio hop (`SEC-6`):** The LoRa RF hop relies on the radios' configured link encryption (`UD-B6 = A`). The bridge writes `+++\r\n` and `RC-9` AT commands only inside guarded Radio Command Transactions (`INV-12`), and the far DIN-rail radio on site is never reachable over RF.
- **Certificate expiry & clock floor (`SEC-10`, `DC-19`):** TLS checks certificate `notAfter` against `max(DKS_BUILD_EPOCH, clk_floor)` at boot and advances the clock after `welcome` by at most 7 days per 24 h of uptime, capped at `leaf_not_after - 1 day`. Certificates that expired after the stored floor (about 1 day for a unit reaching the server daily, or the remaining catch-up after a long power-off) remain accepted until the floor catches up, and an attacker who holds a valid certificate for the configured host can advance the floor up to the day before that certificate's expiry.

---

## Build, Test, Release & Flashing (ESP-IDF v6.1.1 in Docker)

All firmware builds and host tests run inside the digest-pinned ESP-IDF **v6.1.1** container (`espressif/idf@sha256:2b4f966c37eaedc19542b0637a5f850b2eff9478d8e858192aa0073d92c2dc91`, recorded in `tools/idf-image.txt`). No local ESP-IDF installation or PlatformIO setup is required.

### Build Firmware Variants

```bash
# Build all variants sequentially (build/p4-eth/, build/p4-wifi6/, and build/p4-nano/)
./tools/build.sh --all

# Clean-build all variants sequentially
./tools/build.sh --clean --all

# Build a single variant during iteration
./tools/build.sh --variant p4-eth
./tools/build.sh --variant p4-wifi6
./tools/build.sh --variant p4-nano
```

- `tools/build.sh` compiles with zero warnings permitted, verifies `tools/pinned-sources.sha256` against the container's ESP-IDF tree and managed components, builds the embedded ESP32-C6 coprocessor image (`tools/build-c6-cp.sh`) when targeting `p4-nano`, and keeps tracked lockfiles (`dependencies.lock.p4-eth` and `dependencies.lock.p4-wifi6`, shared by `p4-nano`).
- Because ESP-IDF's component manager shares `managed_components/` across the working tree, `p4-eth`, `p4-wifi6`, and `p4-nano` are built sequentially (`--all`), never in parallel on the same checkout.

### Optional Local Build Overrides (`sdkconfig.defaults.local`)

By default, `CONFIG_DKS_DEFAULT_SERVER_HOST` is empty, so the bridge boots unprovisioned until configured locally. To compile in a default server host for local bench or desk-claim builds:

```bash
cp sdkconfig.defaults.local.example sdkconfig.defaults.local
# Edit sdkconfig.defaults.local to set CONFIG_DKS_DEFAULT_SERVER_HOST="bridge.example.test"
./tools/build.sh --clean --all
```

`sdkconfig.defaults.local` is gitignored and only takes effect on a clean build (`--clean`).

### Bench Builds & Reference Simulator (`tools/sim/`)

`tools/sim/` contains a Node 24 reference implementation of the wire contract (`protocol.mjs`), a programmable test server (`sim-server.mjs`) with fault-injection switches (coalesced `101` + `challenge` in one TLS write for `DC-20`, `302` redirect, `1013` close, withheld acks, message floods, expired certs), a simulated bridge (`sim-device.mjs`), and hand-written golden vectors (`tools/sim/vectors/*.json`) shared with the C host tests.

```bash
# Run the reference simulator and vector suite inside node:24-slim
docker run --rm -v "$PWD/tools/sim":/sim -w /sim node:24-slim sh -c "npm ci && node --test"
```

To build bench firmware that trusts the simulator's local test CA without modifying production code paths:

1. Copy `sdkconfig.defaults.bench.example` to untracked `sdkconfig.defaults.bench`:
   ```bash
   cp sdkconfig.defaults.bench.example sdkconfig.defaults.bench
   ```
   `sdkconfig.defaults.bench` enables `CONFIG_DKS_BENCH_TRUST_TEST_CA=y` and ESP-IDF's custom certificate bundle pointing to the untracked test CA in `tools/sim/certs/`. It can optionally set `CONFIG_DKS_DEFAULT_SERVER_HOST="bridge.example.test"`.
2. Run the bench build (`DKS_BENCH=1`):
   ```bash
   DKS_BENCH=1 ./tools/build.sh --clean --all
   ```
   When `DKS_BENCH=1` is set, `tools/build.sh` appends `sdkconfig.defaults.bench` and writes isolated build outputs to `build-bench-<variant>/`. Any build with custom CA bundle flags without `CONFIG_DKS_BENCH_TRUST_TEST_CA=y` fails at compile time (`#error`), and `tools/release.py` refuses any build with either bench flag enabled.
3. **Port 443 bench resolution (`DC-1`):** Because `DC-1` permits port `443` only, `sim-server.mjs` listens on TCP port `443` on the bench host (for example `192.0.2.10`). Configure your bench DHCP/DNS server (or router static host entry) so the test hostname (such as `bridge.example.test`) resolves to `192.0.2.10` for the bridge under test.

### Run Host Unit Tests (`dks_core`)

Pure-C protocol, URL, IPv4, backoff, and NVS-policy modules live in `components/dks_core/` and run on the host inside the pinned container with Unity, cJSON, AddressSanitizer, and UndefinedBehaviorSanitizer (`-fno-sanitize-recover=all`):

```bash
# Run the host unit test suite
./tools/test-host.sh

# Verify that ASan and UBSan catch deliberate faults
./tools/test-host.sh --selftest
```

### Formatting & Static Analysis (`static-analysis.yml`)

`.github/workflows/static-analysis.yml` runs formatting, static analysis, and rule checks on CI:

```bash
# Check C formatting (pinned LLVM 21)
git ls-files -z 'main/*.[ch]' 'components/dks_core/*.[ch]' 'test/*/*.[ch]' \
  | xargs -0 clang-format-21 --dry-run --Werror

# Run cppcheck across firmware and host tests
cppcheck --inline-suppr \
  --enable=warning,performance,portability \
  --error-exitcode=1 \
  --suppress=missingIncludeSystem \
  -I components/dks_core/include \
  -I main \
  -i test/host/selftest_asan.c \
  -i test/host/selftest_ubsan.c \
  main components/dks_core test/host

# Host clang-tidy (dks_core + test/host)
CC=clang-21 cmake -S test/host -B build-host-clang -G Ninja \
  -DUNITY_DIR=/tmp/deps/unity/src \
  -DCJSON_DIR=/tmp/deps/cjson
git ls-files 'components/dks_core/src/*.c' 'test/host/*.c' \
  | grep -Ev '^test/host/selftest_(asan|ubsan)\.c$' \
  | xargs clang-tidy-21 -p build-host-clang

# Generate clang-friendly compile_commands.json for firmware main/ (after tools/build.sh)
./tools/compdb.sh p4-eth   # or p4-wifi6 or p4-nano (override resource dir via CLANG_RESOURCE_DIR)

# Check simulator formatting with Prettier
npx --yes prettier@3.10.3 --check tools/sim

# Run ast-grep rule tests and scan
npx --yes --package=@ast-grep/cli@0.51.3 -- ast-grep test --skip-snapshot-tests
npx --yes --package=@ast-grep/cli@0.51.3 -- ast-grep scan
```

- **Firmware `clang-tidy`:** CI runs `clang-tidy` on `main/` inside the pinned ESP-IDF container using `esp-clang` (`esp-21.1.3_20260408`) and `tools/firmware-compdb.py`.
- **`main/setup_page.html` formatting exemption:** `main/setup_page.html` is excluded from Prettier (`.prettierignore`) and documented in `.editorconfig` because `tools/gen_setup_csp.py` hashes its exact `<script>` and `<style>` bytes into `setup_page_csp.h` at build time. Never auto-format it.
- **Ignore formatting commits in `git blame`:** Run `git config blame.ignoreRevsFile .git-blame-ignore-revs`.

### Build & Sign Release Artifacts

```bash
DKS_OTA_SIGN_KEYS=/path/to/rsa3072-key1.pem[:/path/to/key2.pem] ./tools/release.sh
```

`tools/release.sh` runs a clean build of `p4-eth`, `p4-wifi6`, and `p4-nano`, verifies `build/<variant>/sdkconfig` against `tools/release-flags.txt` (rejecting any bench test-CA overrides), merges flash images, signs all three `ota.bin` images with RSA-3072 via `tools/sign-release.sh` (refusing unsigned builds when `CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT=y` unless `--allow-unsigned-dev` is passed), and writes flat release outputs to `dist/1.21.0/`:

- `dks-bridge-p4-eth-merged.bin` and `dks-bridge-p4-eth-ota.bin`
- `dks-bridge-p4-wifi6-merged.bin` and `dks-bridge-p4-wifi6-ota.bin`
- `dks-bridge-p4-nano-merged.bin` and `dks-bridge-p4-nano-ota.bin`
- `ota-manifest.json` (`{version, variants: {"p4-eth": ..., "p4-wifi6": ..., "p4-nano": ...}}`, with `pqSig: null`)
- `webtools-manifest-p4-eth.json`, `webtools-manifest-p4-wifi6.json`, and `webtools-manifest-p4-nano.json` (`chipFamily: "ESP32-P4"`, offset `0`)
- `build-flags-p4-eth.txt`, `build-flags-p4-wifi6.txt`, `build-flags-p4-nano.txt`, and `SHA256SUMS`

### Flashing Over USB-C UART0 (esptool & Web Serial)

Connect the board's **USB-C UART0** port to your workstation and run `idf.py flash` inside the pinned Docker image:

```bash
IMAGE="$(cat tools/idf-image.txt)"
PORT=/dev/ttyACM0
VARIANT=p4-eth   # or p4-wifi6 or p4-nano

docker run --rm \
  -u "$(id -u):$(id -g)" \
  --tmpfs /opt/esp/root_managed_components:rw,mode=1777 \
  --group-add "$(stat -c %g "$PORT")" \
  --device "$PORT" \
  -e HOME=/tmp \
  -v "$PWD":/project \
  -w /project \
  "$IMAGE" \
  idf.py -B "build/$VARIANT" -p "$PORT" flash
```

- **Full factory flash (`0x0` / `-a`):** For a brand-new or fully erased chip, pass `-a` (`idf.py -B "build/$VARIANT" -p "$PORT" flash -a`) or flash `dks-bridge-<variant>-merged.bin` at offset `0x0` from the DoorKing Web UI (**Full Flash**).
- **App-only update (`0x30000`, preserves NVS & Wi-Fi):** To update firmware over USB-C without wiping `nvs` (`0x12000`), Wi-Fi credentials, `deviceId`, or Security 2 keys, choose **App-Only Update (`0x30000`)** in the DoorKing Web UI Web Serial flasher (writes `dks-bridge-<variant>-ota.bin` directly to `ota_0` at `0x30000` with `eraseAll: false`).

---

## 16 MB Flash Partition Layout (`partitions.csv`)

All three boards (`16 MB` `p4-wifi6` / `p4-nano` and `32 MB` `p4-eth`) use the same 16 MB flash layout (`CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y`). On ESP32-P4, the ROM bootloader starts at `0x2000` (`ESP_ROM_BOOTLOADER_OFFSET_FLASH = 0x2000`), and `CONFIG_PARTITION_TABLE_OFFSET=0x10000` reserves `0x2000..0xFFFF` (56 KiB) for the bootloader:

| Name | Type | SubType | Offset | Size | Flags | Purpose |
|---|---|---|---|---|---|---|
| `nvs_keys` | `data` | `nvs_keys` | `0x11000` | `0x1000` (4 KiB) | `encrypted` | XTS-AES NVS encryption keys on locked production units (0 eFuse blocks consumed) |
| `nvs` | `data` | `nvs` | `0x12000` | `0x10000` (64 KiB) | — | Device configuration (`bridge_cfg`), 802.1X credentials (`bridge_eap`), and bench software key (`bridge_id`); NVS-encrypted on locked prod, plain on unlocked bench |
| `otadata` | `data` | `ota` | `0x22000` | `0x2000` (8 KiB) | — | Active OTA slot selection and rollback state |
| `ota_0` | `app` | `ota_0` | `0x30000` | `0x400000` (4 MiB) | — | Primary application slot (64 KiB aligned; target of USB-C App-Only Web Serial flash at `0x30000`) |
| `ota_1` | `app` | `ota_1` | `0x430000` | `0x400000` (4 MiB) | — | Secondary application slot (64 KiB aligned) |
| `coredump` | `data` | `coredump` | `0x830000` | `0x40000` (256 KiB) | `encrypted` | Flash ELF core dump storage (64 KiB budget, read once at boot and auto-erased after first display) |
| `c5_fw` | `data` | `0x40` | `0x870000` | `0x200000` (2 MiB) | — | Reserved staging partition for SDIO co-processor firmware (`p4-nano` embeds `c6_cp_fw.bin` directly in the app image for automatic SDIO OTA) |

Unused `phy_init` is omitted because the ESP32-P4 has no internal RF PHY.

---

## Documentation

| Document | Audience | Contents |
|---|---|---|
| [`docs/PROTOCOL.md`](docs/PROTOCOL.md) | Firmware & Server Developers | Complete wire specification (`DC-1`–`DC-21`, `DC-23`–`DC-27`), local provisioning (`PC-1`–`PC-21`), USB-C console (`CC-1`–`CC-9`, `CC-11`–`CC-14`), Radio Command Transactions (`RC-9`), and remote administration (`RC-1`–`RC-14`, `RC-22`–`RC-26`; `DC-22`, `CC-10`, and `RC-15`–`RC-21` reserved) |
| [`docs/BENCH.md`](docs/BENCH.md) | Hardware & QA Engineers | Hardware bench verification checklist (`B-1`–`B-39`, with `B-2` gating `RC-9` AT control; `B-16`–`B-21` retired, Wave F9 dropped) |

---

## Privacy & Repository Hygiene

This repository enforces strict privacy rules so private deployment details never enter git history:

- **Zero private hostnames, IPs, site names, or secrets:** The tracked default server host is empty. Any private server host or bench test-CA configuration belongs only in untracked `sdkconfig.defaults.local` or `sdkconfig.defaults.bench`.
- **Automated privacy scanner (`tools/privacy-check.sh`):** Scans the working tree (including untracked files), staged index, all commits, and all commit/tag messages against the untracked pattern list in `tools/privacy-patterns.local` (minimum 3 non-blank lines, mode `0600`), printing only file names and match counts.
- **Git hooks (`tools/githooks/`):** Configured via `git config core.hooksPath tools/githooks`. Both `pre-commit` and `commit-msg` run `tools/privacy-check.sh` and fail closed (exit code `2`) if `tools/privacy-patterns.local` is missing or invalid.

```bash
# Run the repository privacy check manually
./tools/privacy-check.sh

# Check an external report or commit message file before sharing
./tools/privacy-check.sh --file /path/to/file.txt
```

---

## Related Repositories

| Repository | Description |
|---|---|
| [`rouing/doorking-api`](https://github.com/rouing/doorking-api) | Headless Fastify REST API, PostgreSQL 18 store, DKS Cloud SOAP & direct transports, Series 30 / 4E / 1812 binary codecs, and OpenAPI docs |
| [`rouing/doorking-webui`](https://github.com/rouing/doorking-webui) | React 19 + Material 3 (`floor/material`) + Vite 8 PWA with Web Serial (`local_serial`) and live bridge provisioning |
| [`rouing/doorking-mcp`](https://github.com/rouing/doorking-mcp) | REST-backed MCP server (`@rouing/doorking-mcp`) with stdio & Streamable HTTP, OAuth 2.1, and per-relay scopes |
| [`rouing/doorking-protocol`](https://github.com/rouing/doorking-protocol) | Shared browser-safe TypeScript package (`@rouing/doorking-protocol`) for Series 30/4E & 1812 byte streams, bridge-host helpers, and API contracts |
| [`rouing/doorking-android`](https://github.com/rouing/doorking-android) | Native Kotlin + Jetpack Compose Material 3 app for Android, Wear OS widgets, Android Auto, and AppFunctions |
| [`rouing/doorking-win`](https://github.com/rouing/doorking-win) | Native Windows 11 WinUI 3 + Windows App SDK + .NET 10 desktop client (ARM64 & x64) |
| **[`rouing/doorking-lora-bridge`](https://github.com/rouing/doorking-lora-bridge)** | ESP32-P4 Rev 3.x RS-232/LoRa USB-to-WSS bridge firmware (ESP-IDF v6.1.1; `p4-eth`, `p4-wifi6`, `p4-nano`) |
| [`rouing/doorking-docker`](https://github.com/rouing/doorking-docker) | Public Docker Compose + Caddy On-Demand TLS deployment consuming multi-arch GHCR images |

## Disclaimer

This is an independent open-source project and is not affiliated with, endorsed by, or supported by DoorKing, Inc. or Waveshare Electronics. "DoorKing", "DKS", and "DoorKing32" are trademarks of DoorKing, Inc., referenced solely to describe hardware compatibility. This repository contains no proprietary DoorKing software or documentation.

## License

Licensed under the [MIT License](LICENSE).

*Last reviewed: 2026-12-25*
