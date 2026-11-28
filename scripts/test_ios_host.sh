#!/bin/bash
set -euo pipefail

if [[ $# != 2 ]]; then
    echo "Usage: $0 SIMULATOR APP_BUNDLE" >&2
    exit 2
fi
device=$1
app=$2
bundle=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$app/Info.plist")

xcrun simctl install "$device" "$app"
container=$(xcrun simctl get_app_container "$device" "$bundle" data)
report="$container/Documents/result"
rm -f "$report"
xcrun simctl launch --terminate-running-process "$device" "$bundle"
trap 'xcrun simctl terminate "$device" "$bundle" >/dev/null 2>&1 || true' EXIT

for ((attempt = 0; attempt < 120; attempt++)); do
    if [[ -f "$report" ]] && grep -Eq '^RESULT (PASS|FAIL)$' "$report"; then
        cat "$report"
        grep -q '^RESULT PASS$' "$report"
        exit
    fi
    sleep 0.5
done
if [[ -f "$report" ]]; then cat "$report"; fi
echo "Timed out waiting for UIKit host test results from $device" >&2
exit 1
