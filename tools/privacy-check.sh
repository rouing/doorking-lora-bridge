#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/.." && pwd)"
PATTERNS_FILE="${DKS_PRIVACY_PATTERNS:-$REPO_ROOT/tools/privacy-patterns.local}"

files=()
while [ "$#" -gt 0 ]; do
    case "$1" in
        --file)
            if [ "$#" -lt 2 ]; then
                echo "privacy-check: --file requires a path argument" >&2
                exit 2
            fi
            files+=("$2")
            shift 2
            ;;
        *)
            echo "privacy-check: unknown argument: $1" >&2
            exit 2
            ;;
    esac
done

if [ ! -f "$PATTERNS_FILE" ] || [ ! -r "$PATTERNS_FILE" ]; then
    echo "privacy-check: patterns file missing or unreadable: $PATTERNS_FILE" >&2
    exit 2
fi

tmp_patterns="$(mktemp)"
tmp_meta="$(mktemp)"
trap 'rm -f -- "$tmp_patterns" "$tmp_meta"' EXIT

line_num=0
non_blank_count=0
while IFS= read -r line || [ -n "$line" ]; do
    line_num=$((line_num + 1))
    if [ -z "$line" ]; then
        continue
    fi
    case "$line" in
        ' '*|$'\t'*|$'\r'*|*' '|*$'\t'|*$'\r')
            echo "privacy-check: invalid pattern on line $line_num (leading/trailing space, tab, or CR)" >&2
            exit 2
            ;;
    esac
    printf '%s\n' "$line" >>"$tmp_patterns"
    non_blank_count=$((non_blank_count + 1))
done <"$PATTERNS_FILE"

if [ "$non_blank_count" -lt 3 ]; then
    echo "privacy-check: patterns file must contain at least 3 non-blank lines (found $non_blank_count)" >&2
    exit 2
fi

hits=0

if [ "${#files[@]}" -gt 0 ]; then
    for path in "${files[@]}"; do
        if [ ! -f "$path" ] || [ ! -r "$path" ]; then
            echo "privacy-check: target file missing or unreadable: $path" >&2
            exit 2
        fi
        rc=0
        count="$(grep -c -F -f "$tmp_patterns" -- "$path")" || rc=$?
        if [ "$rc" -ge 2 ]; then
            echo "privacy-check: grep failed on $path (exit $rc)" >&2
            exit 2
        elif [ "$rc" -eq 0 ] && [ "${count:-0}" -gt 0 ]; then
            printf '%s: %s\n' "$path" "$count"
            hits=1
        fi
    done
    exit "$hits"
fi

run_git_grep() {
    local label="$1"
    shift
    local out=""
    local rc=0
    out="$(git -C "$REPO_ROOT" grep -c -F -f "$tmp_patterns" "$@")" || rc=$?
    if [ "$rc" -ge 2 ]; then
        echo "privacy-check: git grep failed ($label, exit $rc)" >&2
        exit 2
    elif [ "$rc" -eq 0 ] && [ -n "$out" ]; then
        printf '%s\n' "$out"
        hits=1
    fi
}

# 1. Working tree (tracked + untracked, honoring .gitignore)
run_git_grep "untracked" --untracked

# 2. Index (staged changes)
run_git_grep "cached" --cached

# 3 & 4. All commits and commit/tag messages (when history exists)
revs=""
if ! revs="$(git -C "$REPO_ROOT" rev-list --all)"; then
    echo "privacy-check: git rev-list --all failed" >&2
    exit 2
fi

if [ -n "$revs" ]; then
    while IFS= read -r rev; do
        [ -n "$rev" ] || continue
        run_git_grep "commit $rev" "$rev"
    done <<<"$revs"

    if ! git -C "$REPO_ROOT" log --all --format=%B >"$tmp_meta"; then
        echo "privacy-check: git log failed" >&2
        exit 2
    fi
    if ! git -C "$REPO_ROOT" for-each-ref refs/tags --format='%(contents)' >>"$tmp_meta"; then
        echo "privacy-check: git for-each-ref failed" >&2
        exit 2
    fi

    rc=0
    meta_count="$(grep -c -F -f "$tmp_patterns" -- "$tmp_meta")" || rc=$?
    if [ "$rc" -ge 2 ]; then
        echo "privacy-check: grep failed on commit/tag messages (exit $rc)" >&2
        exit 2
    elif [ "$rc" -eq 0 ] && [ "${meta_count:-0}" -gt 0 ]; then
        printf 'git-commit-and-tag-messages: %s\n' "$meta_count"
        hits=1
    fi
fi

exit "$hits"
