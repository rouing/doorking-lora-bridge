#!/usr/bin/env bash
# Local all-in-one release build. CI builds the variants in parallel instead (see .github/workflows/release.yml)
# using the same steps: build.sh --variant, merge-bin.sh, then release.py.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

"$ROOT_DIR/tools/build.sh" --clean --all

for v in p4-eth p4-wifi6 p4-nano; do
    "$ROOT_DIR/tools/merge-bin.sh" "$v"
done

python3 "$ROOT_DIR/tools/release.py" "$@"
