#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMAGE="$(tr -d '[:space:]' < "$ROOT_DIR/tools/idf-image.txt")"

usage() {
    cat <<'EOF'
Usage:
  tools/sign-release.sh --sign <in.bin> <out.bin>
  tools/sign-release.sh --verify <in.bin>

Environment variables:
  DKS_OTA_SIGN_KEYS   Colon-separated list of 1..3 RSA-3072 PEM private key paths
  DKS_OTA_VERIFY_KEY  Optional PEM public/private key path for --verify
                      (defaults to the first key in DKS_OTA_SIGN_KEYS)
EOF
}

if [[ $# -eq 0 ]]; then
    usage >&2
    exit 2
fi

MODE=""
IN_FILE=""
OUT_FILE=""

case "$1" in
    --sign)
        if [[ $# -ne 3 ]]; then
            echo "error: --sign requires <in.bin> <out.bin>" >&2
            exit 2
        fi
        MODE="sign"
        IN_FILE="$2"
        OUT_FILE="$3"
        ;;
    --verify)
        if [[ $# -ne 2 ]]; then
            echo "error: --verify requires <in.bin>" >&2
            exit 2
        fi
        MODE="verify"
        IN_FILE="$2"
        ;;
    -h|--help)
        usage
        exit 0
        ;;
    *)
        echo "error: unknown argument '$1'" >&2
        usage >&2
        exit 2
        ;;
esac

if [[ ! -f "$IN_FILE" ]] || [[ ! -r "$IN_FILE" ]]; then
    echo "error: input file missing or unreadable: $IN_FILE" >&2
    exit 2
fi

abs_path() {
    python3 -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$1"
}

parse_keys() {
    local raw="${DKS_OTA_SIGN_KEYS:-}"
    local -a parsed=()
    local item
    IFS=':' read -r -a raw_parts <<< "$raw"
    for item in "${raw_parts[@]}"; do
        if [[ -n "$item" ]]; then
            parsed+=("$item")
        fi
    done
    if [[ ${#parsed[@]} -eq 0 ]]; then
        echo "error: DKS_OTA_SIGN_KEYS is not set or empty" >&2
        exit 2
    fi
    if [[ ${#parsed[@]} -gt 3 ]]; then
        echo "error: DKS_OTA_SIGN_KEYS supports at most 3 RSA-3072 keys (got ${#parsed[@]})" >&2
        exit 2
    fi
    local k
    for k in "${parsed[@]}"; do
        if [[ ! -f "$k" ]] || [[ ! -r "$k" ]]; then
            echo "error: signing key file missing or unreadable" >&2
            exit 2
        fi
        SIGN_KEYS+=("$(abs_path "$k")")
    done
}

find_host_espsecure() {
    if command -v espsecure >/dev/null 2>&1; then
        echo "espsecure"
        return 0
    fi
    if command -v espsecure.py >/dev/null 2>&1; then
        echo "espsecure.py"
        return 0
    fi
    return 1
}

SIGN_KEYS=()
IN_ABS="$(abs_path "$IN_FILE")"

if [[ "$MODE" == "sign" ]]; then
    parse_keys
    OUT_DIR="$(dirname "$OUT_FILE")"
    mkdir -p "$OUT_DIR"
    OUT_ABS="$(abs_path "$OUT_DIR")/$(basename "$OUT_FILE")"
    OUT_DIR_ABS="$(dirname "$OUT_ABS")"
    TMP_OUT="$(mktemp "${OUT_DIR_ABS}/.sign-release.XXXXXX")"
    trap 'rm -f "${TMP_OUT:-}"' EXIT

    if HOST_TOOL="$(find_host_espsecure)"; then
        KEY_ARGS=()
        for k in "${SIGN_KEYS[@]}"; do
            KEY_ARGS+=(--keyfile "$k")
        done
        "$HOST_TOOL" sign-data --version 2 "${KEY_ARGS[@]}" --output "$TMP_OUT" "$IN_ABS"
    else
        IN_DIR="$(dirname "$IN_ABS")"
        IN_BASE="$(basename "$IN_ABS")"
        TMP_BASE="$(basename "$TMP_OUT")"

        DOCKER_MOUNTS=(-v "$IN_DIR:/work/in:ro" -v "$OUT_DIR_ABS:/work/out")
        KEY_ARGS=()
        idx=0
        for k in "${SIGN_KEYS[@]}"; do
            DOCKER_MOUNTS+=(-v "$k:/work/keys/key_${idx}.pem:ro")
            KEY_ARGS+=(--keyfile "/work/keys/key_${idx}.pem")
            idx=$((idx + 1))
        done

        docker run --rm \
            -u "$(id -u):$(id -g)" \
            -e HOME=/tmp \
            "${DOCKER_MOUNTS[@]}" \
            "$IMAGE" \
            espsecure sign-data --version 2 "${KEY_ARGS[@]}" --output "/work/out/$TMP_BASE" "/work/in/$IN_BASE"
    fi
    mv -f "$TMP_OUT" "$OUT_ABS"
    trap - EXIT
elif [[ "$MODE" == "verify" ]]; then
    VERIFY_KEY="${DKS_OTA_VERIFY_KEY:-}"
    if [[ -z "$VERIFY_KEY" ]]; then
        parse_keys
        VERIFY_KEY="${SIGN_KEYS[0]}"
    else
        if [[ ! -f "$VERIFY_KEY" ]] || [[ ! -r "$VERIFY_KEY" ]]; then
            echo "error: DKS_OTA_VERIFY_KEY file missing or unreadable" >&2
            exit 2
        fi
        VERIFY_KEY="$(abs_path "$VERIFY_KEY")"
    fi

    if HOST_TOOL="$(find_host_espsecure)"; then
        "$HOST_TOOL" verify-signature --version 2 --keyfile "$VERIFY_KEY" "$IN_ABS"
    else
        IN_DIR="$(dirname "$IN_ABS")"
        IN_BASE="$(basename "$IN_ABS")"
        docker run --rm \
            -u "$(id -u):$(id -g)" \
            -e HOME=/tmp \
            -v "$IN_DIR:/work/in:ro" \
            -v "$VERIFY_KEY:/work/keys/verify.pem:ro" \
            "$IMAGE" \
            espsecure verify-signature --version 2 --keyfile "/work/keys/verify.pem" "/work/in/$IN_BASE"
    fi
fi
