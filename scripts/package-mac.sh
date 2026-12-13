#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
app=out/Kitebar.app
helper="$app/Contents/Helpers/invar-updater"
version="${KITEBAR_VERSION:-0.1.0}"
build="${KITEBAR_BUILD:-1}"
archive="${KITEBAR_ARCHIVE_NAME:-Kitebar-macOS-arm64.zip}"

cp packaging/macos/Info.plist "$app/Contents/"
cp packaging/macos/Kitebar.icns "$app/Contents/Resources/"
/usr/libexec/PlistBuddy -c "Set :CFBundleShortVersionString $version" "$app/Contents/Info.plist"
/usr/libexec/PlistBuddy -c "Set :CFBundleVersion $build" "$app/Contents/Info.plist"
plutil -lint "$app/Contents/Info.plist"

lipo "$app/Contents/MacOS/Kitebar" -verify_arch arm64
if [ ! -x "$helper" ]; then
  echo "Missing executable updater helper: $helper" >&2
  exit 1
fi
lipo "$helper" -verify_arch arm64

# Sign inside-out: helper binary first, then outer .app bundle.
codesign --force --sign - --timestamp=none "$helper"
codesign --force --sign - --timestamp=none "$app"
codesign --verify --deep --strict --verbose=2 "$app"
ditto -c -k --keepParent "$app" "out/$archive"
