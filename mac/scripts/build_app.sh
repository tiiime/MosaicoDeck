#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
if [ "${UNIVERSAL:-0}" = "1" ]; then
  swift build -c release --arch arm64 --arch x86_64
  BIN=".build/apple/Products/Release/MosaicoDeck"
else
  swift build -c release
  BIN=".build/release/MosaicoDeck"
fi
APP="build/MosaicoDeck.app"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp "$BIN" "$APP/Contents/MacOS/MosaicoDeck"
cp Info.plist "$APP/Contents/Info.plist"
cp Assets/AppIcon.icns "$APP/Contents/Resources/AppIcon.icns"
echo "Built $APP"
