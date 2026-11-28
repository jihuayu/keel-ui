#!/bin/sh
set -eu

repo_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd -P)
if [ -z "${KEELC:-}" ]; then
    KEELC=$(command -v keelc || true)
    KEELC=${KEELC:-/Users/jihuayu/code/keel/build/keelc}
fi
if ! compiler=$(command -v "$KEELC"); then
    printf 'Cannot find keelc at %s. Set KEELC to the compiler executable.\n' "$KEELC" >&2
    exit 1
fi
compiler=$(CDPATH= cd -- "$(dirname -- "$compiler")" && pwd -P)/$(basename -- "$compiler")

build_dir=$(mktemp -d "${TMPDIR:-/tmp}/keel-ui-test.XXXXXXXX")
trap 'cmake -E rm -r "$build_dir"' EXIT

cmake -S "$repo_dir" -B "$build_dir" -DCMAKE_BUILD_TYPE=Debug "-DKEEL_UI_KEELC=$compiler"
cmake --build "$build_dir" --config Debug --parallel

test_status=0
ctest --test-dir "$build_dir" -C Debug --output-on-failure || test_status=$?

keel_ui="$build_dir/keel-ui"
if [ ! -x "$keel_ui" ]; then
    keel_ui="$build_dir/Debug/keel-ui"
fi
verify_status=0
"$keel_ui" verify --fixtures "$repo_dir/conformance/fixtures" \
    --evidence "$build_dir/.keel-cache/ui-evidence.jsonl" \
    --record-host sim --require-hosts sim --format=json || verify_status=$?
help=$("$keel_ui" --help)
printf '%s\n' "$help" | grep -F 'usage: keel-ui <command>'
printf '%s\n' "$help" | grep -F 'verify  Verify RFC-0010/0011'
if [ "$test_status" -ne 0 ]; then
    exit "$test_status"
fi
exit "$verify_status"
