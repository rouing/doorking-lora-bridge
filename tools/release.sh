#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMAGE="$(tr -d '[:space:]' < "$ROOT_DIR/tools/idf-image.txt")"

"$ROOT_DIR/tools/build.sh" --clean --all

for v in p4-eth p4-wifi6 p4-nano; do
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
done

python3 "$ROOT_DIR/tools/release.py" "$@"
