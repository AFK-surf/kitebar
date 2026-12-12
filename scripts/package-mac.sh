#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
app=out/Kitebar.app
cp packaging/macos/Info.plist "$app/Contents/"
cp packaging/macos/Kitebar.icns "$app/Contents/Resources/"
plutil -lint "$app/Contents/Info.plist"
lipo "$app/Contents/MacOS/Kitebar" -verify_arch arm64
codesign --force --sign - --timestamp=none "$app"
codesign --verify --strict --verbose=2 "$app"
ditto -c -k --keepParent "$app" out/Kitebar-macOS-arm64.zip
