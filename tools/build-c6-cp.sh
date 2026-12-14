#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMAGE="$(tr -d '[:space:]' < "$ROOT_DIR/tools/idf-image.txt")"
CCACHE_DIR="${DKS_CCACHE_DIR:-$HOME/.cache/dks-idf-ccache}"
mkdir -p "$CCACHE_DIR"

CLEAN=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --clean)
            CLEAN=1
            ;;
        -h|--help)
            echo "Usage: $0 [--clean]"
            exit 0
            ;;
        *)
            echo "error: unknown argument '$1'" >&2
            exit 2
            ;;
    esac
    shift
done

CP_SRC="$ROOT_DIR/managed_components/espressif__esp_hosted/examples/ota/coprocessor_ota/cp"
SRC_DIR="$ROOT_DIR/build/c6-cp-src"
BUILD_DIR="$ROOT_DIR/build/c6-cp"
STAMP_FILE="$BUILD_DIR/.c6_cp.stamp"

if [[ ! -d "$CP_SRC" ]]; then
    echo "error: esp_hosted coprocessor_ota/cp example not found at $CP_SRC" >&2
    echo "hint: populate managed_components/espressif__esp_hosted first (e.g. idf.py reconfigure on p4-wifi6)" >&2
    exit 1
fi

STAMP_HASH="$(
    sha256sum \
        "$ROOT_DIR/tools/idf-image.txt" \
        "$ROOT_DIR/tools/build-c6-cp.sh" \
        "$ROOT_DIR/managed_components/espressif__esp_hosted/.component_hash" \
        | sha256sum | awk '{print $1}'
)"

if [[ $CLEAN -eq 0 && -s "$BUILD_DIR/c6_cp_fw.bin" && -f "$STAMP_FILE" ]] && \
   [[ "$(cat "$STAMP_FILE")" == "$STAMP_HASH" ]]; then
    echo "==> Reusing up-to-date $BUILD_DIR/c6_cp_fw.bin ($(wc -c < "$BUILD_DIR/c6_cp_fw.bin") bytes)"
    exit 0
fi

if [[ $CLEAN -eq 1 ]]; then
    rm -rf "$BUILD_DIR" "$SRC_DIR"
fi

rm -rf "$SRC_DIR"
mkdir -p "$ROOT_DIR/build" "$BUILD_DIR"
cp -a "$CP_SRC" "$SRC_DIR"

cat > "$SRC_DIR/main/idf_component.yml" <<'EOF'
dependencies:
  espressif/esp_hosted:
    override_path: /project/managed_components/espressif__esp_hosted
  idf:
    version: '>=5.5'
EOF

cat > "$SRC_DIR/sdkconfig.defaults.dks_bt" <<'EOF'
# Enable BLE HCI over SDIO/RAM on the ESP32-C6 coprocessor so NimBLE on the
# ESP32-P4 host can advertise and accept BLE provisioning connections.
CONFIG_BT_ENABLED=y
CONFIG_BT_CONTROLLER_ONLY=y
CONFIG_BT_LE_HCI_INTERFACE_USE_RAM=y
CONFIG_ESP_HOSTED_CP_BT_ENABLED=y
CONFIG_ESP_HOSTED_CP_FEAT_BT=y
EOF

echo "==> Building ESP32-C6 coprocessor firmware (Wi-Fi + BLE HCI) from pinned esp_hosted with $IMAGE"
docker run --rm \
    -u "$(id -u):$(id -g)" \
    --tmpfs /opt/esp/root_managed_components:rw,mode=1777 \
    -e HOME=/tmp \
    -e GIT_CONFIG_COUNT=1 \
    -e GIT_CONFIG_KEY_0=safe.directory \
    -e GIT_CONFIG_VALUE_0='*' \
    -e IDF_CCACHE_ENABLE=1 \
    -e CCACHE_DIR=/ccache \
    -e CCACHE_BASEDIR=/project \
    -e CCACHE_NOHASHDIR=1 \
    -v "$ROOT_DIR:/project" \
    -v "$CCACHE_DIR:/ccache" \
    -w /project/build/c6-cp-src \
    "$IMAGE" \
    idf.py -B /project/build/c6-cp \
        -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.esp32c6;sdkconfig.defaults.dks_bt' \
        set-target esp32c6 build

if [[ ! -s "$BUILD_DIR/eh_cp_ota_coprocessor_ota.bin" ]]; then
    echo "error: expected coprocessor binary missing at $BUILD_DIR/eh_cp_ota_coprocessor_ota.bin" >&2
    exit 1
fi

cp -f "$BUILD_DIR/eh_cp_ota_coprocessor_ota.bin" "$BUILD_DIR/c6_cp_fw.bin"
printf '%s\n' "$STAMP_HASH" > "$STAMP_FILE"
echo "==> Wrote $BUILD_DIR/c6_cp_fw.bin ($(wc -c < "$BUILD_DIR/c6_cp_fw.bin") bytes)"
