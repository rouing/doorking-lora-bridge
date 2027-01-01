<div align="center">
  <img src="docs/icon.png" alt="DoorKing Gate Manager" width="96" />
  <h1>DoorKing Gate Manager — LoRa &amp; RS-232 Network Bridge</h1>
  <p><em>ESP-IDF v6.1.1 firmware (<code>v1.21.0</code>) for Waveshare ESP32-P4 bridges connecting DoorKing Series 30 controllers to <code>doorking-api</code> over outbound TLS WebSockets.</em></p>
  <p>
    <a href="https://github.com/rouing/doorking-lora-bridge/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/rouing/doorking-lora-bridge/ci.yml?branch=main&amp;style=flat-square&amp;logo=githubactions&amp;logoColor=white&amp;label=CI" alt="CI status" /></a>
    <a href="https://github.com/rouing/doorking-lora-bridge/releases/tag/v1.21.0"><img src="https://img.shields.io/badge/release-v1.21.0-0078D4?style=flat-square" alt="Release v1.21.0" /></a>
    <img src="https://img.shields.io/badge/C-ESP--IDF%20v6.1.1-A8B9CC?style=flat-square&amp;logo=c&amp;logoColor=white" alt="C / ESP-IDF v6.1.1" />
    <a href="https://doorking-docs.docs7.io/bridge/overview-and-variants"><img src="https://img.shields.io/badge/Docs-Docs7-0090ff?style=flat-square" alt="Documentation" /></a>
    <img src="https://img.shields.io/github/last-commit/rouing/doorking-lora-bridge?style=flat-square&amp;color=2EA44F" alt="Last commit" />
    <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue?style=flat-square" alt="MIT License" /></a>
  </p>
  <p>
    <img src="https://img.shields.io/badge/MCU-ESP32--P4%20Rev%203.x-E7352C?style=flat-square&amp;logo=riscv&amp;logoColor=white" alt="ESP32-P4 Rev 3.x" />
    <img src="https://img.shields.io/badge/Serial-19200%208N1-2EA44F?style=flat-square" alt="Serial 19200 8N1" />
    <img src="https://img.shields.io/badge/Variants-p4--eth%20%C2%B7%20p4--wifi6%20%C2%B7%20p4--nano-0078D4?style=flat-square" alt="Variants" />
  </p>
</div>

---

## Overview

`doorking-lora-bridge` (`DKS-RS232-USB-BRIDGE`) targets Waveshare ESP32-P4 Rev 3.x (`ESP32-P4NRW32X`) boards. It attaches a USB-to-LoRa adapter (DSD TECH `SH-L1A` or Waveshare `USB-TO-LoRa-HF`) at fixed **19200 8N1**, opens an ECDSA P-256 authenticated `wss://` WebSocket to [`doorking-api`](https://github.com/rouing/doorking-api) on port `443`, and relays Series 30 RS-232 bytes without VPNs or inbound port forwarding.

> **Safety warning:** Configure both the USB LoRa stick and gate DIN-rail DTU to **19200 8N1 transparent stream mode** before field install. On `SX1262-LoRa-DTU-HF`, do not press `KEY` after install (short tap exits RS-232; > 3 s resets to RS-485 9600). On `SH-L1A`, flip the slide switch to data mode.

## Documentation

- **Docs7 Bridge Guide:** [doorking-docs.docs7.io/bridge/overview-and-variants](https://doorking-docs.docs7.io/bridge/overview-and-variants)
- **AI Agent Index:** [doorking-docs.docs7.io/llms.txt](https://doorking-docs.docs7.io/llms.txt)
- **Wire Specification:** [`docs/PROTOCOL.md`](docs/PROTOCOL.md)
- **Bench Checklist:** [`docs/BENCH.md`](docs/BENCH.md)

## Features

- **Three ESP32-P4 variants:** `p4-eth` (`ESP32-P4-POE-ETH`, PoE, no wireless symbols), `p4-wifi6` (`ESP32-P4-NANO-WIFI6-DB` + `ESP32-C5-MINI-1U`), and `p4-nano` (`ESP32-P4-NANO` + `ESP32-C6-MINI-1` with SDIO coprocessor auto-OTA). Shared internal 100 Mbps EMAC + **IP101GRI RMII PHY**, 32 MB PSRAM, and CH343P UART0 console.
- **ECDSA P-256 WebSocket tunnel:** `wss://<host>/api/bridge/v1` on port `443` via `serverHost`, TLS CA verification, eFuse or NVS key challenge-response, and credit-based flow control.
- **Gate-owned claiming (`DC-15`):** Unlinked bridges show an 8-char claim code (`XXXX-XXXX`) and send only `claimCodeHash`. Claim via Web UI, Android, Windows, or USB-C `login`.
- **Hardened provisioning (`PC-1`–`PC-21`):** Embedded `GET /` LAN setup page (build-time CSP hashes), USB-C / Web Serial NDJSON, and BLE 5 recovery on wireless variants (`ESP_NG_3072` Security 2).
- **Staged console & remote admin:** `save`/`discard` CLI (`dks*> `), secret-redacted `nvs dump|get`, diagnostics, and 300 s auto-revert trial on `config_set`.
- **Cloud & local OTA:** Same-host HTTPS OTA, LAN HTTP OTA (`POST /api/ota`), BLE GATT OTA, and USB-C app-only flash (`0x30000`) with 30-min rollback protection.

## Requirements

- Docker Engine (no local ESP-IDF install required)
- Waveshare ESP32-P4 Rev 3.x board (`p4-eth`, `p4-wifi6`, or `p4-nano`)
- External U.FL antenna for `p4-wifi6` / `p4-nano`; MX1.25-to-USB-A cable for `p4-eth`

## Quick Start

```bash
# Build all variants inside the pinned ESP-IDF v6.1.1 Docker image
./tools/build.sh --all

# Or build a single variant
./tools/build.sh --variant p4-eth   # or p4-wifi6 or p4-nano
```

Flash over USB-C CH343P UART0:

```bash
IMAGE="$(cat tools/idf-image.txt)"
PORT=/dev/ttyACM0
VARIANT=p4-eth
docker run --rm -u "$(id -u):$(id -g)" \
  --tmpfs /opt/esp/root_managed_components:rw,mode=1777 \
  --group-add "$(stat -c %g "$PORT")" --device "$PORT" \
  -e HOME=/tmp -v "$PWD":/project -w /project "$IMAGE" \
  idf.py -B "build/$VARIANT" -p "$PORT" flash -a
```

## Development & Tests

```bash
./tools/test-host.sh              # C unit tests (Unity + ASan + UBSan)
./tools/test-host.sh --selftest   # Verify sanitizer traps
docker run --rm -v "$PWD/tools/sim":/sim -w /sim node:26-slim sh -c "npm ci && node --test"
git ls-files -z 'main/*.[ch]' 'components/dks_core/*.[ch]' 'test/*/*.[ch]' \
  | xargs -0 clang-format-21 --dry-run --Werror
npx --yes prettier@3.10.3 --check tools/sim
DKS_OTA_SIGN_KEYS=/path/to/rsa3072-key.pem ./tools/release.sh
```

Never auto-format `main/setup_page.html` (`tools/gen_setup_csp.py` hashes its exact bytes).

## Contributing

Keep `sdkconfig.defaults.local`, `sdkconfig.defaults.bench`, and `tools/privacy-patterns.local` untracked. If your global git hooks also run `.git/hooks`, symlink `.git/hooks/pre-commit -> ../../tools/githooks/pre-commit` and `.git/hooks/commit-msg -> ../../tools/githooks/commit-msg`. Otherwise run `git config core.hooksPath tools/githooks`.

## Related Repositories

| Repository | Docs | Description |
|---|---|---|
| [`rouing/doorking-api`](https://github.com/rouing/doorking-api) | [Docs](https://doorking-api.docs7.io) | Fastify REST API, PostgreSQL 18, Series 30/4E/1812 codecs, OpenAPI 3.1 |
| [`rouing/doorking-webui`](https://github.com/rouing/doorking-webui) | [Docs](https://doorking-docs.docs7.io/web-ui/overview) | React 19 + `floor/material` + Vite 8 PWA with Web Serial |
| [`rouing/doorking-mcp`](https://github.com/rouing/doorking-mcp) | [Docs](https://doorking-mcp.docs7.io) | `@rouing/doorking-mcp` stdio & Streamable HTTP server |
| [`rouing/doorking-protocol`](https://github.com/rouing/doorking-protocol) | [Docs](https://doorking-protocol.docs7.io) | Browser-safe `@rouing/doorking-protocol` stream & contract package |
| [`rouing/doorking-android`](https://github.com/rouing/doorking-android) | [Docs](https://doorking-docs.docs7.io/android/overview) | Kotlin + Compose app for Android, Wear OS, and Android Auto |
| [`rouing/doorking-win`](https://github.com/rouing/doorking-win) | [Docs](https://doorking-docs.docs7.io/windows/overview) | Windows 11 WinUI 3 + .NET 10 desktop client (ARM64 & x64) |
| **[`rouing/doorking-lora-bridge`](https://github.com/rouing/doorking-lora-bridge)** | [Docs](https://doorking-docs.docs7.io/bridge/overview-and-variants) | ESP32-P4 RS-232/LoRa USB-to-WSS bridge firmware (ESP-IDF v6.1.1) |
| [`rouing/doorking-docker`](https://github.com/rouing/doorking-docker) | [Docs](https://doorking-docs.docs7.io/deploy/docker-compose-and-caddy) | Docker Compose + Caddy TLS deployment with GHCR images |
| [`rouing/doorking-alexa`](https://github.com/rouing/doorking-alexa) | [Docs](https://doorking-docs.docs7.io/alexa/overview) | Stateless AWS Lambda (`nodejs26.x`, `arm64`) Alexa Smart Home v3 |
| [`rouing/doorking-docs`](https://github.com/rouing/doorking-docs) | [Docs](https://doorking-docs.docs7.io) | Unified Docs7 portal for the DoorKing Gate Manager ecosystem |

## Disclaimer

DoorKing Gate Manager is an independent open-source project and is not affiliated with, endorsed by, or sponsored by DoorKing, Inc. (DKS) or Waveshare Electronics.

## License

Licensed under the [MIT License](LICENSE).

*Last reviewed: 2026-12-31*
