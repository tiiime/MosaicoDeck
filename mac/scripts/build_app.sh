#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
swift build -c release
APP="build/MosaicoDeck.app"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp .build/release/MosaicoDeck "$APP/Contents/MacOS/MosaicoDeck"
cp Info.plist "$APP/Contents/Info.plist"
cp Assets/AppIcon.icns "$APP/Contents/Resources/AppIcon.icns"
echo "Built $APP"
