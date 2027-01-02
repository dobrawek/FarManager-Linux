#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/mac-build"
VENDOR="$BUILD/vendor/SwiftTerm"
EXPECTED=4f6daccd1c63da27deac354d112472d3299627a1
[[ "$(uname -m)" == arm64 ]] || { echo 'Build on native Apple Silicon (arm64).' >&2; exit 1; }
[[ "$(git -C "$VENDOR" rev-parse HEAD)" == "$EXPECTED" ]] || { echo 'SwiftTerm checkout must be v1.99.8 at the documented commit.' >&2; exit 1; }
[[ -x "$BUILD/Far" ]] || { echo 'Build the original mac-build/Far first.' >&2; exit 1; }
/usr/bin/lipo -verify_arch arm64 "$BUILD/Far"
for resource in "$BUILD/Plugins" "$BUILD/FarEng.lng" "$BUILD/FarEng.hlf"; do
    [[ -e "$resource" ]] || { echo "Missing resource: $resource" >&2; exit 1; }
done
# Keep SwiftPM's workspace, lockfile, checkouts, module cache and outputs in mac-build.
PACKAGE="$BUILD/app-package"
mkdir -p "$PACKAGE" "$BUILD/app-cache" "$BUILD/app-config" "$BUILD/app-security" "$BUILD/app-module-cache"
cp "$ROOT/macos/Package.swift" "$PACKAGE/Package.swift"
# Same local dependency; the staged manifest lives one directory deeper.
sed -i '' 's|../mac-build/vendor/SwiftTerm|../vendor/SwiftTerm|' "$PACKAGE/Package.swift"
for directory in Sources Tests; do
    if [[ ! -e "$PACKAGE/$directory" ]]; then ln -s "$ROOT/macos/$directory" "$PACKAGE/$directory"; fi
done
export CLANG_MODULE_CACHE_PATH="$BUILD/app-module-cache"
COMMON=(--package-path "$PACKAGE" --scratch-path "$BUILD/app-build" --cache-path "$BUILD/app-cache" --config-path "$BUILD/app-config" --security-path "$BUILD/app-security")
if [[ "${1:-}" == --prepare ]]; then
    echo "Ready: swift build ${COMMON[*]} -c release --arch arm64"
    exit 0
fi
swift build "${COMMON[@]}" -c release --arch arm64
swift test "${COMMON[@]}" --arch arm64
BIN="$(swift build "${COMMON[@]}" -c release --arch arm64 --show-bin-path)"
STAGE="$(mktemp -d "$BUILD/Far-app.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT
APP="$STAGE/Far.app"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources/Far"
cp "$BIN/FarApp" "$APP/Contents/MacOS/FarApp"
cp "$ROOT/macos/Info.plist" "$APP/Contents/Info.plist"
cp "$BUILD/Far" "$APP/Contents/Resources/Far/Far"
cp "$BUILD/"*.lng "$BUILD/"*.hlf "$APP/Contents/Resources/Far/"
cp -R "$BUILD/Plugins" "$APP/Contents/Resources/Far/Plugins"
# Preserve any SwiftPM resource bundles next to the executable.
for bundle in "$BIN/"*.bundle; do
    [[ ! -d "$bundle" ]] || cp -R "$bundle" "$APP/Contents/MacOS/"
done
# Sign nested Mach-O code first, then the outer bundle. No installation or identity needed.
while IFS= read -r -d '' file; do
    if /usr/bin/file -b "$file" | /usr/bin/grep -q 'Mach-O'; then
        /usr/bin/codesign --force --sign - "$file"
    fi
done < <(find "$APP/Contents" -type f -print0)
/usr/bin/codesign --force --sign - "$APP"
/usr/bin/codesign --verify --deep --strict "$APP"
# Replace only the generated app after all build and signing checks succeeded.
if [[ -e "$BUILD/Far.app" ]]; then mv "$BUILD/Far.app" "$STAGE/previous.app"; fi
mv "$APP" "$BUILD/Far.app"
echo "Built $BUILD/Far.app"
if [[ "${1:-}" == --smoke-test ]]; then
    "$BUILD/Far.app/Contents/MacOS/FarApp" --smoke-test
fi
