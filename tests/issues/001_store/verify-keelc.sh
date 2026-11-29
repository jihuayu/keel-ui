#!/usr/bin/env bash
set -euo pipefail

compiler="${1:-keelc}"
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
staging="$(mktemp -d "${TMPDIR:-/tmp}/kovar-store.XXXXXX")"
trap 'rm -rf -- "$staging"' EXIT

# Stage-1 keelc resolves imported modules by their .keel filenames. Preserve
# the source bytes under that suffix in the temporary import tree.
while IFS= read -r -d '' source; do
    relative="${source#"$repo_root"/}"
    module="$staging/${relative%.kova}.keel"
    mkdir -p "$(dirname "$module")"
    cp "$source" "$module"
done < <(find "$repo_root/x/ui" -type f -name '*.kova' -print0)

fixtures="$staging/tests/issues/001_store"
mkdir -p "$fixtures"
for name in projections keyed_rows grid flex; do
    fixture="$fixtures/$name.kova"
    cp "$repo_root/tests/issues/001_store/$name.kova" "$fixture"
    "$compiler" check "$fixture"
    "$compiler" run "$fixture"
    "$compiler" run "$fixture" --sanitize=mem
    printf '%s passed check, run, and run --sanitize=mem\n' "$name"
done
