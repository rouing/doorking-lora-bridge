#!/usr/bin/env bash
# Merge one built variant into a single flash image: build/<variant>/dks-bridge-<variant>-merged.bin
# Usage: tools/merge-bin.sh <p4-eth|p4-wifi6|p4-nano>
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMAGE="$(tr -d '[:space:]' < "$ROOT_DIR/tools/idf-image.txt")"

v="${1:-}"
case "$v" in
    p4-eth|p4-wifi6|p4-nano) ;;
    *)
        echo "usage: $0 <p4-eth|p4-wifi6|p4-nano>" >&2
        exit 2
        ;;
esac

echo "==> Merging flash image for '$v'"
docker run --rm \
    -u "$(id -u):$(id -g)" \
    --tmpfs /opt/esp/root_managed_components:rw,mode=1777 \
    -e HOME=/tmp \
    -e DKS_VARIANT="$v" \
    -v "$ROOT_DIR:/project" \
    -w /project \
    "$IMAGE" \
    idf.py -B "build/$v" merge-bin -o "dks-bridge-$v-merged.bin"
