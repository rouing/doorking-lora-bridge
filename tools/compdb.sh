#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORKSPACE_DIR="$(cd "$ROOT_DIR/.." && pwd)"
VARIANT="${1:-p4-eth}"

case "$VARIANT" in
    p4-eth|p4-wifi6|p4-nano)
        ;;
    *)
        echo "Usage: $0 [p4-eth|p4-wifi6|p4-nano]" >&2
        exit 2
        ;;
esac

BUILD_DIR="$ROOT_DIR/build/$VARIANT"
if [[ ! -f "$BUILD_DIR/compile_commands.json" ]]; then
    echo "error: $BUILD_DIR/compile_commands.json not found; run tools/build.sh --variant $VARIANT first" >&2
    exit 1
fi

COMPDB_TOOL="$WORKSPACE_DIR/.augment/tools/firmware-compdb.py"
if [[ ! -f "$COMPDB_TOOL" ]]; then
    echo "error: $COMPDB_TOOL not found" >&2
    exit 1
fi

python3 "$COMPDB_TOOL" "$BUILD_DIR" "$ROOT_DIR" --out "$ROOT_DIR/compile_commands.json"
