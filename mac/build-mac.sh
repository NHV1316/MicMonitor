#!/bin/sh
# Builds MicMonitor.app (Apple Silicon + Intel) on a Mac with Xcode command line tools:
#   xcode-select --install   (once)
#   ./mac/build-mac.sh
set -e
cd "$(dirname "$0")/.."
OUT=build-mac
APP="$OUT/MicMonitor.app"
rm -rf "$OUT"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
clang++ -std=c++17 -O2 -Wall -Wno-unused-parameter -fobjc-arc -mmacosx-version-min=12.0 \
  -arch arm64 -arch x86_64 \
  mac/MicMonitorMac.mm -o "$APP/Contents/MacOS/MicMonitor" \
  -framework Cocoa -framework CoreAudio -framework AVFoundation -framework ServiceManagement -framework Carbon
cp mac/Info.plist "$APP/Contents/Info.plist"
cp res/AppIcon.icns "$APP/Contents/Resources/AppIcon.icns"
# Ad-hoc signature: required to run on Apple Silicon. Not an Apple Developer ID signature.
codesign --force --deep --sign - "$APP"
mkdir -p dist
ditto -c -k --keepParent "$APP" dist/MicMonitor-macOS.zip
echo "Built $APP and dist/MicMonitor-macOS.zip"
