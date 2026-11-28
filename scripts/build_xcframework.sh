#!/bin/bash
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
if [[ $# -gt 1 ]]; then
    echo "Usage: $0 [OUTPUT.xcframework]" >&2
    exit 2
fi
output=${1:-"$root/build/KovarAppleHost.xcframework"}
if [[ "$output" != *.xcframework ]]; then
    echo "Output must end in .xcframework" >&2
    exit 2
fi
mkdir -p "$(dirname "$output")"
parent=$(cd "$(dirname "$output")" && pwd)
output="$parent/$(basename "$output")"
if [[ -e "$output" || -L "$output" ]]; then
    echo "Output already exists: $output" >&2
    exit 1
fi
stage=$(mktemp -d "$parent/.kovar-xcframework.XXXXXX")
trap 'rm -rf "$stage"' EXIT

build_slice() {
    local sdk=$1 host=$2 platform=$3
    shift 3
    local dir="$stage/$sdk"
    local arch triple sysroot
    local archives=()
    sysroot=$(xcrun --sdk "$sdk" --show-sdk-path)
    echo "Building $sdk using $(basename "$sysroot") ($*)"
    mkdir -p "$dir/headers/kovar/"{ui,ui_host,view_backend}
    cp "$root/include/kovar/ui/"{layout_pipeline,mount_batch}.hpp "$dir/headers/kovar/ui/"
    cp "$root/include/kovar/view_backend/view_hir.hpp" "$dir/headers/kovar/view_backend/"
    cp "$root/include/kovar/ui_host/"{apple_common,"${host}_host"}.hpp "$dir/headers/kovar/ui_host/"

    for arch in "$@"; do
        triple="$arch-apple-$platform"
        mkdir -p "$dir/$arch"
        local flags=(-target "$triple" -isysroot "$sysroot" -std=c++20 -fobjc-arc -O2 -DNDEBUG
                     -I "$root/include")
        xcrun --sdk "$sdk" clang++ "${flags[@]}" -c "$root/src/ui_host/apple_common/apple_common.mm" \
            -o "$dir/$arch/apple_common.o"
        xcrun --sdk "$sdk" clang++ "${flags[@]}" -c "$root/src/ui_host/$host/${host}_host.mm" \
            -o "$dir/$arch/host.o"
        xcrun --sdk "$sdk" libtool -static -o "$dir/$arch/libKovarAppleHost.a" \
            "$dir/$arch/apple_common.o" "$dir/$arch/host.o"
        archives+=("$dir/$arch/libKovarAppleHost.a")
    done

    if [[ ${#archives[@]} == 1 ]]; then
        cp "${archives[0]}" "$dir/libKovarAppleHost.a"
    else
        xcrun --sdk "$sdk" lipo -create "${archives[@]}" -output "$dir/libKovarAppleHost.a"
    fi
    python3 "$root/scripts/inspect_public_api.py" --sdk "$sdk" "$dir/libKovarAppleHost.a"
}

build_slice iphoneos ios ios16.0 arm64
build_slice iphonesimulator ios ios16.0-simulator arm64 x86_64
build_slice macosx macos macos14.0 arm64 x86_64

package_args=()
for sdk in iphoneos iphonesimulator macosx; do
    package_args+=(-library "$stage/$sdk/libKovarAppleHost.a" -headers "$stage/$sdk/headers")
done
xcodebuild -create-xcframework "${package_args[@]}" -output "$stage/KovarAppleHost.xcframework"
mv "$stage/KovarAppleHost.xcframework" "$output"
echo "$output"
