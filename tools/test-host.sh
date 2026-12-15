#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMAGE="$(tr -d '[:space:]' < "$ROOT_DIR/tools/idf-image.txt")"

SELFTEST=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --selftest)
            SELFTEST=1
            ;;
        -h|--help)
            echo "Usage: $0 [--selftest]"
            exit 0
            ;;
        *)
            echo "error: unknown argument '$1'" >&2
            exit 2
            ;;
    esac
    shift
done

run_in_image() {
    docker run --rm \
        -u "$(id -u):$(id -g)" \
        -e HOME=/tmp \
        -e ASAN_OPTIONS=detect_leaks=1:detect_stack_use_after_return=1:detect_invalid_pointer_pairs=2:check_initialization_order=1:symbolize=1:abort_on_error=0 \
        -e LSAN_OPTIONS=report_objects=1 \
        -e UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
        -v "$ROOT_DIR:/project" \
        -w /project \
        "$IMAGE" \
        bash -euo pipefail -c "$1"
}

if [[ $SELFTEST -eq 1 ]]; then
    echo "==> Building and running sanitizer self-tests (ASan + UBSan)"
    # shellcheck disable=SC2016
    run_in_image '
        cmake -S test/host -B build-host -G Ninja
        cmake --build build-host --target dks_selftest_asan dks_selftest_ubsan

        set +e
        asan_out="$(./build-host/dks_selftest_asan 2>&1)"
        asan_rc=$?
        ubsan_out="$(./build-host/dks_selftest_ubsan 2>&1)"
        ubsan_rc=$?
        set -e

        if [[ $asan_rc -eq 0 ]] || ! grep -q "AddressSanitizer" <<<"$asan_out"; then
            echo "error: ASan selftest failed to catch heap overflow (rc=$asan_rc)" >&2
            echo "$asan_out" >&2
            exit 1
        fi
        echo "ASan selftest caught heap overflow (rc=$asan_rc)"

        if [[ $ubsan_rc -eq 0 ]] || ! grep -Eq "runtime error:|UndefinedBehaviorSanitizer" <<<"$ubsan_out"; then
            echo "error: UBSan selftest failed to catch signed integer overflow (rc=$ubsan_rc)" >&2
            echo "$ubsan_out" >&2
            exit 1
        fi
        echo "UBSan selftest caught signed integer overflow (rc=$ubsan_rc)"
    '
else
    echo "==> Building and running host unit tests"
    run_in_image '
        cmake -S test/host -B build-host -G Ninja
        cmake --build build-host --target dks_host_tests
        ctest --test-dir build-host --output-on-failure
    '
fi
