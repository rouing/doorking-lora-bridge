#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMAGE="$(tr -d '[:space:]' < "$ROOT_DIR/tools/idf-image.txt")"
CCACHE_DIR="${DKS_CCACHE_DIR:-$HOME/.cache/dks-idf-ccache}"
mkdir -p "$CCACHE_DIR"

VARIANT="${DKS_VARIANT:-p4-eth}"
CLEAN=0
RECORD_PINS=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --variant)
            shift
            if [[ $# -eq 0 ]]; then
                echo "error: --variant requires an argument (p4-eth|p4-wifi6|p4-nano|all)" >&2
                exit 2
            fi
            VARIANT="$1"
            ;;
        --all)
            VARIANT="all"
            ;;
        --clean)
            CLEAN=1
            ;;
        --record-pins)
            RECORD_PINS=1
            ;;
        -h|--help)
            echo "Usage: $0 [--variant p4-eth|p4-wifi6|p4-nano|all] [--all] [--clean] [--record-pins]"
            exit 0
            ;;
        *)
            echo "error: unknown argument '$1'" >&2
            exit 2
            ;;
    esac
    shift
done

declare -a VARIANTS
case "$VARIANT" in
    p4-eth|p4-wifi6|p4-nano)
        VARIANTS=("$VARIANT")
        ;;
    all)
        VARIANTS=("p4-eth" "p4-wifi6" "p4-nano")
        ;;
    *)
        echo "error: invalid variant '$VARIANT' (expected p4-eth, p4-wifi6, p4-nano, or all)" >&2
        exit 2
        ;;
esac

check_no_stock_nvs_flash_init() {
    local matches
    matches="$(python3 - "$ROOT_DIR" <<'PY'
import os, re, sys

root = sys.argv[1]
scan_roots = ["main", "components", "variants", "managed_components"]
call_re = re.compile(r"\bnvs_flash_init\s*\(")
block_comment_re = re.compile(r"/\*.*?\*/", re.DOTALL)
line_comment_re = re.compile(r"//.*")
hits = []

for rel_root in scan_roots:
    base = os.path.join(root, rel_root)
    if not os.path.isdir(base):
        continue
    for dirpath, dirnames, filenames in os.walk(base):
        rel_dir = os.path.relpath(dirpath, root)
        if rel_root == "managed_components":
            dirnames[:] = [
                d for d in dirnames
                if not d.lower().startswith(("test", "example", "benchmark", "ci_examples"))
                and not os.path.join(rel_dir, d).endswith(
                    os.path.join("espressif__esp_hosted", "port", "idf_components", "nvs_flash")
                )
            ]
        for fn in filenames:
            if not fn.endswith((".c", ".h", ".cpp", ".hpp", ".cc")):
                continue
            path = os.path.join(dirpath, fn)
            with open(path, "r", encoding="utf-8", errors="ignore") as f:
                text = f.read()
            stripped = block_comment_re.sub(
                lambda m: "\n" * m.group(0).count("\n"), text
            )
            for idx, line in enumerate(stripped.splitlines(), 1):
                code = line_comment_re.sub("", line)
                if call_re.search(code):
                    hits.append(f"{os.path.relpath(path, root)}:{idx}: {line.strip()}")

if hits:
    print("\n".join(hits))
    sys.exit(1)
PY
)" || {
        echo "error: banned nvs_flash_init() call detected (use dks_nvs_init / nvs_flash_init_partition):" >&2
        echo "$matches" >&2
        exit 1
    }
}

check_no_raw_esp_restart() {
    local matches
    matches="$(python3 - "$ROOT_DIR" <<'PY'
import os, re, sys

root = sys.argv[1]
scan_roots = ["main", "components"]
call_re = re.compile(r"\besp_restart\s*\(")
block_comment_re = re.compile(r"/\*.*?\*/", re.DOTALL)
line_comment_re = re.compile(r"//.*")
hits = []

for rel_root in scan_roots:
    base = os.path.join(root, rel_root)
    if not os.path.isdir(base):
        continue
    for dirpath, _dirnames, filenames in os.walk(base):
        for fn in filenames:
            if not fn.endswith((".c", ".h", ".cpp", ".hpp", ".cc")):
                continue
            path = os.path.join(dirpath, fn)
            rel_path = os.path.relpath(path, root)
            if rel_path == os.path.join("main", "restart_gate.c"):
                continue
            with open(path, "r", encoding="utf-8", errors="ignore") as f:
                text = f.read()
            stripped = block_comment_re.sub(
                lambda m: "\n" * m.group(0).count("\n"), text
            )
            for idx, line in enumerate(stripped.splitlines(), 1):
                code = line_comment_re.sub("", line)
                if call_re.search(code):
                    hits.append(f"{rel_path}:{idx}: {line.strip()}")

if hits:
    print("\n".join(hits))
    sys.exit(1)
PY
)" || {
        echo "error: raw esp_restart() call detected outside main/restart_gate.c (use dks_restart):" >&2
        echo "$matches" >&2
        exit 1
    }
}

build_one() {
    local v="$1"
    local rel_bdir="build/$v"
    if [[ "${DKS_BENCH:-0}" == "1" ]]; then
        rel_bdir="build-bench-$v"
    fi
    local bdir="$ROOT_DIR/$rel_bdir"
    if [[ $CLEAN -eq 1 ]]; then
        rm -rf "$bdir"
    fi
    mkdir -p "$bdir"

    if [[ "$v" == "p4-nano" ]]; then
        if [[ ! -d "$ROOT_DIR/managed_components/espressif__esp_hosted/examples/ota/coprocessor_ota/cp" ]]; then
            echo "==> Populating managed_components/espressif__esp_hosted for C6 coprocessor build"
            mkdir -p "$ROOT_DIR/build/p4-wifi6"
            docker run --rm \
                -u "$(id -u):$(id -g)" \
                --tmpfs /opt/esp/root_managed_components:rw,mode=1777 \
                -e HOME=/tmp \
                -e DKS_VARIANT="p4-wifi6" \
                -v "$ROOT_DIR:/project" \
                -w /project \
                "$IMAGE" \
                idf.py -B build/p4-wifi6 reconfigure
        fi
        local -a cp_args=()
        if [[ $CLEAN -eq 1 ]]; then
            cp_args+=(--clean)
        fi
        "$ROOT_DIR/tools/build-c6-cp.sh" "${cp_args[@]}"
    fi

    echo "==> Building variant '$v' (DKS_BENCH=${DKS_BENCH:-0}, dir=$rel_bdir) with $IMAGE"
    local log_file="$bdir/build.log"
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
        -e DKS_VARIANT="$v" \
        -e DKS_BENCH="${DKS_BENCH:-0}" \
        -v "$ROOT_DIR:/project" \
        -v "$CCACHE_DIR:/ccache" \
        -w /project \
        "$IMAGE" \
        idf.py -B "$rel_bdir" build 2>&1 | tee "$log_file"

    if [[ ! -s "$log_file" ]]; then
        echo "error: build log $log_file is missing or empty" >&2
        exit 1
    fi

    local own_warn_count upstream_warn_count
    own_warn_count="$(grep 'warning:' "$log_file" | grep -cvE '((^|/)managed_components/|/opt/esp/idf/|getpwuid\(\): uid not found|ccache:)' || true)"
    upstream_warn_count="$(grep 'warning:' "$log_file" | grep -cE '((^|/)managed_components/|/opt/esp/idf/)' || true)"
    echo "==> [$v] warning count: $own_warn_count first-party ($upstream_warn_count upstream)"
    if [[ "$own_warn_count" -ne 0 ]]; then
        echo "error: non-zero first-party warning count ($own_warn_count) in $log_file:" >&2
        grep 'warning:' "$log_file" | grep -vE '((^|/)managed_components/|/opt/esp/idf/|getpwuid\(\): uid not found|ccache:)' >&2 || true
        exit 1
    fi

    # Link-level check (C-4): verify stock nvs_flash_init() is never linked into the ELF.
    local nm_out
    nm_out="$(docker run --rm \
        -u "$(id -u):$(id -g)" \
        -e HOME=/tmp \
        -v "$ROOT_DIR:/project" \
        -w /project \
        "$IMAGE" \
        riscv32-esp-elf-nm "$rel_bdir/dks-bridge-$v.elf")"
    if printf '%s\n' "$nm_out" | grep -q ' nvs_flash_init$'; then
        echo "error: banned symbol nvs_flash_init linked into $rel_bdir/dks-bridge-$v.elf" >&2
        exit 1
    fi
}

for v in "${VARIANTS[@]}"; do
    build_one "$v"
done

check_no_stock_nvs_flash_init
check_no_raw_esp_restart

PIN_FILES=(
    "managed_components/espressif__esp_websocket_client/esp_websocket_client.c"
    "/opt/esp/idf/components/tcp_transport/transport_ws.c"
    "/opt/esp/idf/components/mbedtls/esp_crt_bundle/esp_crt_bundle.c"
)

if [[ $RECORD_PINS -eq 1 ]]; then
    echo "==> Recording tools/pinned-sources.sha256"
    docker run --rm \
        --entrypoint sha256sum \
        -u "$(id -u):$(id -g)" \
        -e HOME=/tmp \
        -v "$ROOT_DIR:/project" \
        -w /project \
        "$IMAGE" \
        "${PIN_FILES[@]}" > "$ROOT_DIR/tools/pinned-sources.sha256"
    cat "$ROOT_DIR/tools/pinned-sources.sha256"
elif [[ -f "$ROOT_DIR/tools/pinned-sources.sha256" ]]; then
    echo "==> Verifying tools/pinned-sources.sha256"
    docker run --rm \
        --entrypoint sha256sum \
        -u "$(id -u):$(id -g)" \
        -e HOME=/tmp \
        -v "$ROOT_DIR:/project" \
        -w /project \
        "$IMAGE" \
        -c tools/pinned-sources.sha256
fi
