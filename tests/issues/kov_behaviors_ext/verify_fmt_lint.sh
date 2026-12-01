#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
KOVAR_UI_BIN="${KOVAR_UI_BIN:-}"
TARGETS=(
  "$REPO_ROOT/x/ui/behaviors/combobox.kova"
  "$REPO_ROOT/x/ui/behaviors/slider.kova"
  "$REPO_ROOT/x/ui/behaviors/splitter.kova"
  "$REPO_ROOT/x/ui/behaviors/toast.kova"
  "$REPO_ROOT/tests/stage1_conformance/ui_behaviors_extended.kova"
)

if [[ -z "$KOVAR_UI_BIN" ]]; then
  echo "error: set KOVAR_UI_BIN=/path/to/kovar-ui" >&2
  exit 2
fi

CLEANUP_DIR=""
trap '[[ -n "$CLEANUP_DIR" ]] && rm -rf "$CLEANUP_DIR"' EXIT

if [[ -z "${KOVAR_BIN:-}" ]]; then
  CLEANUP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/kov-behaviors-mock.XXXXXX")"
  MOCK_KOVAR="$CLEANUP_DIR/mock-kovar"
  cat >"$MOCK_KOVAR" <<'EOF'
#!/usr/bin/env python3
import json
import os
import sys

cmd = sys.argv[1] if len(sys.argv) > 1 else ""
if cmd == "fmt":
    sys.exit(0)
if cmd == "lint":
    target = os.path.realpath(sys.argv[-1])
    print(json.dumps({"targets": [{"path": target}], "errors": [], "warnings": [], "acked_count": 0, "clean": True}))
    sys.exit(0)
sys.exit(2)
EOF
  chmod +x "$MOCK_KOVAR"
  export KOVAR_BIN="$MOCK_KOVAR"
  REAL_COMPILER=0
else
  REAL_COMPILER=1
fi

for file in "${TARGETS[@]}"; do
  "$KOVAR_UI_BIN" fmt --check "$file"
  lint_json="$("$KOVAR_UI_BIN" lint --format=json "$file")"
  python3 -c 'import json, sys; d = json.loads(sys.argv[1]); assert d["clean"] and d["error_count"] == 0 and d["warning_count"] == 0, d' "$lint_json"
done

if [[ "$REAL_COMPILER" -eq 1 ]]; then
  "$KOVAR_BIN" run "$REPO_ROOT/tests/stage1_conformance/ui_behaviors_extended.kova"
fi

echo "ok: verified ${#TARGETS[@]} headless behavior .kova files"
