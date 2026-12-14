# DoorKing RS-232 USB Bridge (`DKS-RS232-USB-BRIDGE`)

ESP-IDF v6.1.1 firmware for Waveshare ESP32-P4 Rev 3.x (`ESP32-P4NRW32X`) network bridges. The bridge hosts a Waveshare USB-TO-LoRa stick (`1A86:55D3`) on its USB 2.0 High-Speed OTG port at 19200 8N1, connects to the DoorKing server over an outbound `wss://` WebSocket on port 443, and forwards Series 30 RS-232 bytes between the server and the gate radio link.

## Supported Hardware Variants

A single repository builds two board variants (`DKS_VARIANT`), sharing the ESP32-P4's internal 100 Mbps EMAC + IP101GRI RMII PHY (`CRS_DV=28`, `RXD0=29`, `RXD1=30`, `MDC=31`, `TXD0=34`, `TXD1=35`, `TX_EN=49`, `REF_CLK=50` external 50 MHz input, `PHY_RST=51`, `MDIO=52`, PHY address `1`), 32 MB HEX PSRAM, and dedicated USB-C CH343P UART0 console (`GPIO37` TX / `GPIO38` RX):

| Variant (`DKS_VARIANT`) | Waveshare Board | Flash / PSRAM | Network & Radio Interfaces | USB 2.0 HS OTG Port (LoRa Stick) | `CONFIG_DKS_ENABLE_WIRELESS` |
|---|---|---|---|---|---|
| `p4-eth` (default) | `ESP32-P4-POE-ETH` | 32 MB flash / 32 MB HEX PSRAM | 100M Ethernet with PoE (wired-only; `wifi_mgr.c` and `prov_ble.c` are compiled out) | 4-pin MX1.25 connector (requires the included MX1.25-to-USB-A female adapter cable for the USB LoRa stick) | `n` |
| `p4-wifi6` | `ESP32-P4-NANO-WIFI6-DB` | 16 MB flash / 32 MB HEX PSRAM | 100M Ethernet + onboard `ESP32-C5-MINI-1U` (dual-band 2.4/5 GHz Wi-Fi 6 + BLE 5 over 4-bit SDIO slot 1: `D0=14`, `D1=15`, `D2=16`, `D3=17`, `CLK=18`, `CMD=19`, `RST=54`) | Onboard USB Type-A female port | `y` |

### Hardware Notes
- **Silicon revision:** Both variants set `CONFIG_ESP32P4_REV_MIN_300=y` so ESP32-P4 Rev v3.0, v3.1, and v3.2 (`ESP32-P4NRW32X`) boot cleanly.
- **External antenna required on `p4-wifi6`:** The `ESP32-C5-MINI-1U` module has no PCB trace antenna. Attach an external dual-band U.FL / IPEX antenna before enabling Wi-Fi or BLE.
- **No runtime BOOT button or onboard user LED:** `GPIO35` (BOOT) is shared with Ethernet RMII `TXD1` and cannot be polled while Ethernet is active. Local reset actions use USB-C console commands (`reset-settings`, `factory-reset`), and optional external header GPIOs can be configured via `CONFIG_DKS_EXT_BTN_GPIO` and `CONFIG_DKS_EXT_LED_GPIO` (both `-1` by default).

## USB-C Console & DTR/RTS Rule (`PC-3`)

Both boards expose a dedicated **USB-C CH343P UART0** port (`GPIO37` TX / `GPIO38` RX) at **115200 8N1** for console interaction, NDJSON provisioning (`{...}` lines), and flashing. This port is completely separate from the USB 2.0 High-Speed OTG host port used by the LoRa stick.

### Why DTR and RTS Must Stay De-Asserted
On both Waveshare boards, the CH343P's `DTR` and `RTS` pins drive the auto-download transistor circuit:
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
- **Web Serial clients:** Call `await port.setSignals({ dataTerminalReady: false, requestToSend: false })` immediately after `port.open()`.

## Setting it up

By default, `CONFIG_DKS_DEFAULT_SERVER_URL` is `""` (empty) in git so a newly flashed or reset bridge does not dial anywhere until configured locally (`PC-11`). All local provisioning carriers share one JSON command contract (`info`, `identify`, `configure`) documented in [`docs/PROTOCOL.md`](docs/PROTOCOL.md) (`PC-1` through `PC-15` and `PC-21`).

### 1. Minimal Embedded Local Setup Page (`GET /`, `PC-21`)
Both `p4-eth` and `p4-wifi6` serve a self-contained setup page on LAN HTTP port `80` and advertise `_http._tcp` + `_dks-bridge._tcp` (`id`, `fw`, `variant`) over mDNS (`PC-4`):

- **Direct browser access:** Open `http://192.0.2.10/` (the bridge's LAN IPv4 address) or `http://dks-bridge-cdef.local/` in any desktop or mobile browser (Chrome, Safari, iOS Safari, Firefox, Edge).
- **`?serverUrl=` handoff from the DoorKing web app:** Navigating to `http://192.0.2.10/?serverUrl=wss%3A%2F%2Fbridge.example.test%2Fapi%2Fbridge%2Fv1` validates the URL against `DC-1`, pre-fills the server address input without auto-submitting, and strips the query string from the address bar via `history.replaceState`. Clicking **Save** sends a same-origin `POST /api/prov/cmd` (`X-DKS-Bridge: 1`), after which the bridge restarts in `1.2 s` (`PC-7`).
- **Hardened HTTP & CSP (`PC-14`, `PC-21`):** Requests must carry a `Host` header matching the bridge's IPv4 literal or `<hostname>.local`, an `Origin` header that is either absent or exact same-origin `http://<Host>`, and `X-DKS-Bridge: 1` on `POST`. The page is served with `Cache-Control: no-store`, zero CORS headers, and a strict Content-Security-Policy (`default-src 'none'; script-src 'sha256-...'; style-src 'sha256-...'; connect-src 'self'; ...`) whose SHA-256 script and style hashes are generated and linted at build time by `tools/gen_setup_csp.py`.
- **No Wi-Fi over plain HTTP (`PC-7`):** Plain LAN HTTP configures `serverUrl`, `hostname`, and Ethernet DHCP/static IPv4 settings. Wi-Fi credentials are never accepted over unencrypted HTTP (`field_not_allowed`).

### 2. Dedicated USB-C CH343P UART0 & Web Serial (`PC-3`)
Connect the board's **USB-C UART0** port (`GPIO37/38`, `115200 8N1`) to a computer for direct serial provisioning (used by both the human console and Chromium **Web Serial** in `web-ui/`):

- **Non-reset open rule:** Always de-assert both `DTR` and `RTS` immediately on open (`picocom -b 115200 --noreset --lower-dtr --lower-rts /dev/ttyACM0`, or `await port.setSignals({ dataTerminalReady: false, requestToSend: false })` right after `await port.open({ baudRate: 115200 })` in Web Serial) so `RTS` does not reset `EN` and `DTR` does not pull `GPIO35` (`RMII TXD1`) low.
- **NDJSON provisioning lines:** Any line starting with `{` is handled as a provisioning command without echoing the input line (keeping `wifiPass` off the serial echo) and answered with one JSON line:
  ```json
  {"op":"info"}
  {"op":"configure","serverUrl":"wss://bridge.example.test/api/bridge/v1","hostname":"dks-bridge-cdef"}
  ```
- On `p4-wifi6`, UART0 also accepts `wifiSsid`, `wifiPass`, and `wifiClear: true`. On `p4-eth`, any Wi-Fi field returns `field_not_allowed`.

### 3. Bluetooth Low Energy First-Time Setup (`p4-wifi6` only, `PC-2`)
On `p4-wifi6` (`ESP32-P4-NANO-WIFI6-DB`, `CONFIG_DKS_ENABLE_WIRELESS=y`), NimBLE runs host-only over `esp_hosted` SDIO VHCI to the onboard `ESP32-C5-MINI-1U` (compiled out completely on `p4-eth`):

- **Always on while unlinked (`linked == 0`):** Advertises as `DKS-Bridge-XXXX` with GATT service `d9a40000-7b3c-4f2e-9a1d-6c8e5f102b00`.
- **Characteristics:**
  - **Info (`d9a40001-7b3c-4f2e-9a1d-6c8e5f102b00`, Read):** Returns the cached per-connection `info` JSON (`PC-5`), with `claimCode` omitted so an unauthenticated bystander in radio range cannot read the claim code over the air (`UD-F27 = B`).
  - **Control (`d9a40002-7b3c-4f2e-9a1d-6c8e5f102b00`, Write + Notify):** Requires BLE link encryption (`BLE_GATT_CHR_F_WRITE_ENC`, LE Secure Connections Just Works, no bonding) so `wifiPass` and `serverUrl` are encrypted over the air during first-time setup. Uses `\n`-delimited JSON frames (`MTU 517`, up to `2,048`-byte reassembly) and disconnects immediately if a notification fails.

### 4. Unlinked Local Claim Code (`XXXX-XXXX`, `DC-15`, `PC-5`)
Because `GPIO35` (`BOOT`) is shared with Ethernet RMII `TXD1`, local possession proof for claiming an unlinked bridge (`linked == 0`) uses an 8-character Crockford Base32 **Local Claim Code** (`XXXX-XXXX`, 40-bit entropy):

- **Where to read it:** Displayed on the embedded `GET /` setup page, returned in `claimCode` by LAN HTTP `GET /api/prov/info` and USB-C UART0 `{"op":"info"}`, and printed on the USB-C UART0 console at boot (`Claim Code: XXXX-XXXX`). Never included in BLE `info` replies.
- **Survives software restarts (`UD-F27 = B`):** Held in `RTC_NOINIT_ATTR` memory with a CRC-32 so the code stays valid across the `1.2 s` restart triggered by `configure`. Regenerated on power-on reset, `reset-settings`, `factory-reset`, or when the server closes a pending connection with WebSocket code `4004` after 5 failed claim attempts.
- **Wire hash & zeroization on link:** Only `claimCodeHash = sha256("dks-claim-v1\n" + deviceId + "\n" + claimCode)` is sent in `hello` (`DC-6`). Once the bridge is linked (`linked == 1`, Wave F10), the claim code is zeroized in RAM and omitted from `info`, `GET /`, and `hello`.

### 5. What Is Never Local (`FW-1` – `FW-3`, `LS-1`, `PC-21`)
The local surface is strictly for provisioning:
- **No local firmware / OTA upload** (`/api/ota` is removed; signed HTTPS OTA updates are delivered solely from the linked server in Wave F12).
- **No AT-command HTTP endpoint** (`/api/lora/at` is removed; radio AT commands never run over local HTTP).
- **No local log viewer, reboot, or factory-reset HTTP routes** (`/api/logs`, `/api/reboot`, `/api/factory-reset`, and `/api/config` are removed; local resets use the physical USB-C UART0 console).
- **No Wi-Fi SoftAP hotspot** (no fallback AP is ever started, and Wi-Fi credentials on `p4-wifi6` use `WIFI_STORAGE_RAM` in the driver).

## How It Talks to the Server

Full wire specification, message schemas, and state machines are documented in [`docs/PROTOCOL.md`](docs/PROTOCOL.md) (`DC-1` through `DC-21`, `DC-27`, `PC-1` through `PC-15`, and `PC-21`).

- **Outbound TLS WebSocket (`DC-1`, `DC-4`, `DC-20`):** Dials `wss://<host>/api/bridge/v1` on port `443` (any valid hostname, no compiled-in allow-list) with CA-bundle TLS verification, `Authorization: DKS-Bridge <deviceId>`, and `User-Agent: dks-bridge/<version>`. Built on ESP-IDF v6.1.1, which delivers WebSocket frames coalesced into the same TLS record as the HTTP `101 Switching Protocols` response.
- **ECDSA P-256 Challenge / Auth (`DC-2`, `DC-3`, `DC-5`):** On connect, the server sends a `challenge` nonce; within 10 s the bridge signs `dks-bridge-auth-v1\n<host>\n<deviceId>\n<nonce>` (`<host>` lowercase without `:443`) using its hardware eFuse key (`ecdsa_efuse` in `BLOCK_KEY5`) or bench NVS key (`nvs_sw`) and replies with `auth` carrying its 91-byte SPKI DER public key and ASN.1 DER ECDSA-SHA256 signature.
- **`hello` Hardware Metadata & Local Claim Code (`DC-6`, `DC-15`, `DC-27`):** After `welcome`, the bridge sends `hello` with `board`, `boardVariant` (`"p4-eth"` | `"p4-wifi6"`), `chipRev`, `keySource` (`"ecdsa_efuse"` | `"nvs_sw"`), `serialBaud: 19200`, and dynamic `features`. While unlinked (`linked == 0`), firmware keeps a 40-bit Crockford Base32 Local Claim Code (`XXXX-XXXX`) in `RTC_NOINIT_ATTR` across software restarts (`UD-F27 = B`, omitted on BLE `info`, regenerated on power-on reset, `reset-settings`, `factory-reset`, or close code `4004`) and sends only `claimCodeHash = sha256("dks-claim-v1\n" + deviceId + "\n" + claimCode)` on the wire.
- **Sessions, Credits & Unified Text Pacer (`DC-10`–`DC-12`):** Raw Series 30 RS-232 bytes travel in binary frames (`<= 1,024` bytes) at fixed `19200 8N1` (`DC-18`). Sessions use integer `uint32` IDs, discard stale buffers in both directions before sending `session_ack` (`open`), and bound session close drain to `4,000 ms` (or first serial write timeout). Cumulative `credit` frames (`200 ms` active / `100 ms` min zero-gap) and all other outgoing JSON text frames pass through a single token-bucket pacer at **8 messages/s, burst 16** (`UD-F7 = B`).
- **Telemetry, Errors & Back-Off (`DC-4`, `DC-7`, `DC-13`, `DC-14`):** Periodic `status` reports `RTC_NOINIT_ATTR`-backed radio state (`"ok"`, `"busy"`, `"unknown"`), byte counters, and `dropped` count. Every dropped byte or USB unplug is reported via `error` (`overflow`, `serial_unavailable`, `serial_write_timeout`, `usb_disconnected`, `radio_command_mode`), and HTTP/WebSocket refusals follow deterministic back-off (`1013 -> 60 s`, `3xx -> 30 min`, `4001 -> 5 min`, `4003 -> 1 h`, `4004 -> 5 min` + claim code rotation). Remote administration (`DC-21`) is reserved for Wave F6.

## Reliability and recovery

- **RISC-V task stack budgets & 32 MB HEX PSRAM ring buffer (`D-2`, `D-12`):** Task stacks are sized for ESP32-P4 RISC-V (`riscv32-esp-elf-gcc` 15.2, Picolibc, Mbed TLS 4.1.1 / PSA Crypto, and USB 2.0 HS OTG host): `main`, WebSocket client, UART0 console (`prov_serial`, using static line buffers), `httpd`, and (on `p4-wifi6`) `nimble_host` run with 8,192-byte stacks; `ws_supervisor` uses 6,144 bytes; `supervisor`, `ws_serial_writer`, `ws_serial_reader`, `ws_text_tx`, and `sys_evt` (`CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE=4096`) use 4,096 bytes. Runtime diagnostics (`diag.c`) track stack high-water marks across application and system tasks (`sys_evt`, `esp_timer`, `tcpip`, `emac_rx`, USB host, `httpd`, and `nimble_host` / `esp_hosted` on `p4-wifi6`) along with minimum free internal SRAM. Both boards provide 32 MB of 200 MHz HEX PSRAM (`CONFIG_SPIRAM_MODE_HEX=y`); the 512 KiB server-to-serial ring buffer is allocated strictly in PSRAM with no silent 32 KiB internal-SRAM fallback (`WS_FALLBACK_RINGBUF_BYTES` is removed, and a PSRAM allocation failure is treated as a fatal hardware fault).
- **30 s Task Watchdog & 5 s sliced waits (`D-7`):** `esp_task_wdt` is configured with a 30 s panic timeout (`CONFIG_ESP_TASK_WDT_TIMEOUT_S=30`, `CONFIG_ESP_TASK_WDT_PANIC=y`). The system supervisor, WebSocket link supervisor (`ws_supervisor`), serial reader (`ws_serial_reader`), serial writer (`ws_serial_writer`), outgoing text pacer (`ws_text_tx`), and UART0 console (`prov_serial`) all subscribe to the Task Watchdog and slice blocking waits into at most 5 s intervals (`<= 5 s` per wait slice, no single blocking call `> 10 s`) with `esp_task_wdt_reset()` between slices. Blocking WebSocket client teardown (`esp_websocket_client_stop` / `esp_websocket_client_destroy`) runs in a dedicated unsubscribed helper task while `ws_supervisor` waits in 5 s slices up to 60 s before triggering a gated recovery restart (`AD-38`).
- **OTA rollback protection (`D-5`, `AD-26`, `AD-42`):** Bootloader rollback is enabled (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`). A newly booted OTA image is not marked valid in `app_main`; instead, `esp_ota_mark_app_valid_cancel_rollback()` is called only once the bridge completes its first authenticated server handshake and receives `welcome`. If a new image crashes, triggers the Task Watchdog, or resets before reaching `welcome`, the bootloader automatically rolls back to the previous working 4 MiB OTA slot (`ota_0` / `ota_1`) (30-minute self-rollback arrives in Wave F12).
- **Flash ELF core dump & auto-erase (`AD-26`):** Panic core dumps are written in ELF format with SHA-256 integrity checks (`CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y`) to the dedicated `coredump` flash partition (`AD-26`, 64 KiB budget in `0x40000` partition at `0x830000`, marked `encrypted` so dumps are XTS-AES-256 encrypted under Flash Encryption on locked production units and stored in plain flash on unlocked bench units). At boot, `diag_init()` caches the ELF summary into RAM via `esp_core_dump_get_summary()`; `diag_get_crash_summary()` serves it and schedules `diag_poll_pending_erase()` to erase the flash partition outside the mutex when no session is active. Console `status` and server `status_get` display/auto-erase wire up in Waves F5/F6.
- **Identity diagnostics (`D-6`, `UD-F22`, `UD-F23`):** `device_identity_init()` reports both `keySource` (`"ecdsa_efuse"` when using the hardware-sealed ECDSA P-256 key in eFuse `BLOCK_KEY5` on locked production units vs. `"nvs_sw"` when using the PSA Crypto P-256 key in NVS `bridge_id` on unlocked bench units) and the boot initialization/regeneration reason (`loaded`, `generated_first_boot`, `regenerated_corrupt`, `generated_nvs_erased`, or `efuse_hardware`). Both `keySource` and the init/regeneration reason are logged at boot and will be exposed in console `status` and server `status_get` in Waves F5/F6 (and are indicated on the optional external LED when `CONFIG_DKS_EXT_LED_GPIO >= 0`).

## Build, Test, and Release (ESP-IDF v6.1.1 in Docker)

All firmware builds and host tests run inside the digest-pinned ESP-IDF **v6.1.1** container (`espressif/idf@sha256:2b4f966c37eaedc19542b0637a5f850b2eff9478d8e858192aa0073d92c2dc91`, recorded in `tools/idf-image.txt`). No local ESP-IDF installation or PlatformIO setup is used.

### Build Firmware Variants

```bash
# Clean-build both variants sequentially (build/p4-eth/ and build/p4-wifi6/)
./tools/build.sh --clean --all

# Build a single variant during iteration
./tools/build.sh --variant p4-eth
./tools/build.sh --variant p4-wifi6
```

- `tools/build.sh` compiles with zero warnings permitted, verifies `tools/pinned-sources.sha256` against the container's ESP-IDF tree and managed components, and keeps separate tracked lockfiles (`dependencies.lock.p4-eth` and `dependencies.lock.p4-wifi6`).
- Because ESP-IDF's component manager shares `managed_components/` across the working tree, `p4-eth` and `p4-wifi6` are built sequentially (`--all`), never in parallel on the same checkout.

### Optional Local Build Overrides (`sdkconfig.defaults.local`)

By default, `CONFIG_DKS_DEFAULT_SERVER_URL` is `""` (empty) in git so the bridge boots unprovisioned until configured locally. To compile in a default `wss://` server URL for local bench or desk-claim builds:

```bash
cp sdkconfig.defaults.local.example sdkconfig.defaults.local
# Edit sdkconfig.defaults.local to set CONFIG_DKS_DEFAULT_SERVER_URL="wss://bridge.example.test/api/bridge/v1"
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
   `sdkconfig.defaults.bench` enables `CONFIG_DKS_BENCH_TRUST_TEST_CA=y` and ESP-IDF's custom certificate bundle (`CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE=y`, `CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE_PATH`) pointing to the untracked test CA in `tools/sim/certs/`, and can optionally set `CONFIG_DKS_DEFAULT_SERVER_URL="wss://bridge.example.test/api/bridge/v1"`.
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

### Build Release Artifacts

```bash
./tools/release.sh
```

`tools/release.sh` runs a clean build of both `p4-eth` and `p4-wifi6`, verifies `build/<variant>/sdkconfig` against `tools/release-flags.txt` (rejecting any bench test-CA overrides), merges flash images, and writes flat release outputs to `dist/<version>/`:
- `dks-bridge-p4-eth-merged.bin` and `dks-bridge-p4-eth-ota.bin`
- `dks-bridge-p4-wifi6-merged.bin` and `dks-bridge-p4-wifi6-ota.bin`
- `ota-manifest.json`
- `webtools-manifest-p4-eth.json` and `webtools-manifest-p4-wifi6.json`
- `build-flags-p4-eth.txt`, `build-flags-p4-wifi6.txt`, and `SHA256SUMS`

## Flashing Over USB-C UART0

Connect the board's **USB-C UART0** port to your workstation and run `idf.py flash` inside the pinned Docker image:

```bash
IMAGE="$(cat tools/idf-image.txt)"
PORT=/dev/ttyACM0
VARIANT=p4-eth   # or p4-wifi6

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

For a brand-new or fully erased chip, pass `-a` (`idf.py -B "build/$VARIANT" -p "$PORT" flash -a`) so `esptool` flashes all required bootloader, partition table, and application binaries.

## 16 MB Flash Partition Layout (`partitions.csv`)

Both the 16 MB `p4-wifi6` and 32 MB `p4-eth` boards use the same 16 MB flash layout (`CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y`). On ESP32-P4, the ROM bootloader starts at `0x2000` (`ESP_ROM_BOOTLOADER_OFFSET_FLASH = 0x2000`), and `CONFIG_PARTITION_TABLE_OFFSET=0x10000` reserves `0x2000..0xFFFF` (56 KiB) for the bootloader:

| Name | Type | SubType | Offset | Size | Flags | Purpose |
|---|---|---|---|---|---|---|
| `nvs_keys` | `data` | `nvs_keys` | `0x11000` | `0x1000` (4 KiB) | `encrypted` | XTS-AES NVS encryption keys on locked production units (0 eFuse blocks consumed) |
| `nvs` | `data` | `nvs` | `0x12000` | `0x10000` (64 KiB) | — | Device configuration (`bridge_cfg`) and bench software key (`bridge_id`); NVS-encrypted on locked prod, plain on unlocked bench |
| `otadata` | `data` | `ota` | `0x22000` | `0x2000` (8 KiB) | — | Active OTA slot selection and rollback state |
| `ota_0` | `app` | `ota_0` | `0x30000` | `0x400000` (4 MiB) | — | Primary application slot (64 KiB aligned) |
| `ota_1` | `app` | `ota_1` | `0x430000` | `0x400000` (4 MiB) | — | Secondary application slot (64 KiB aligned) |
| `coredump` | `data` | `coredump` | `0x830000` | `0x40000` (256 KiB) | `encrypted` | Flash ELF core dump storage (64 KiB budget, read once at boot and auto-erased after first display) |
| `c5_fw` | `data` | `0x40` | `0x870000` | `0x200000` (2 MiB) | — | Reserved staging partition for future `ESP32-C5-MINI-1U` SDIO co-processor firmware updates |

Unused `phy_init` is omitted because the ESP32-P4 has no internal RF PHY.

## Privacy & Repository Hygiene

This repository enforces strict privacy rules so private deployment details never enter git history:

- **Zero private hostnames, IPs, site names, or secrets:** `CONFIG_DKS_DEFAULT_SERVER_URL` is `""` in all tracked files. Any local server URL or bench test-CA configuration belongs only in untracked `sdkconfig.defaults.local` or `sdkconfig.defaults.bench`.
- **Automated privacy scanner (`tools/privacy-check.sh`):** Scans the working tree (including untracked files), staged index, all commits, and all commit/tag messages against the untracked pattern list in `tools/privacy-patterns.local` (minimum 3 non-blank lines, mode `0600`), printing only file names and match counts.
- **Git hooks (`tools/githooks/`):** Configured via `git config core.hooksPath tools/githooks`. Both `pre-commit` and `commit-msg` run `tools/privacy-check.sh` and fail closed (exit code `2`) if `tools/privacy-patterns.local` is missing or invalid.

```bash
# Run the repository privacy check manually
./tools/privacy-check.sh

# Check an external report or commit message file before sharing
./tools/privacy-check.sh --file /path/to/file.txt
```
