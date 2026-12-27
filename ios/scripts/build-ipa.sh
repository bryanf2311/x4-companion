#!/usr/bin/env bash
# Builds an installable IPA of X4Companion. Requires macOS, Xcode, and xcodegen.
#   TEAM_ID=ABCDE12345 ./scripts/build-ipa.sh
# Optional: BUNDLE_ID=com.yourname.x4companion
set -euo pipefail

cd "$(dirname "$0")/.."

: "${TEAM_ID:?Set TEAM_ID to your 10-character Apple Team ID}"
BUNDLE_ID="${BUNDLE_ID:-com.example.x4companion}"
OUT="build"

command -v xcodegen >/dev/null || { echo "Install xcodegen: brew install xcodegen"; exit 1; }

rm -rf "$OUT" && mkdir -p "$OUT"
xcodegen generate

xcodebuild \
  -project X4Companion.xcodeproj \
  -scheme X4Companion \
  -configuration Release \
  -destination 'generic/platform=iOS' \
  -archivePath "$OUT/X4Companion.xcarchive" \
  DEVELOPMENT_TEAM="$TEAM_ID" \
  PRODUCT_BUNDLE_IDENTIFIER="$BUNDLE_ID" \
  -allowProvisioningUpdates \
  archive

sed "s/YOUR_TEAM_ID/$TEAM_ID/" ExportOptions.plist > "$OUT/ExportOptions.plist"

xcodebuild \
  -exportArchive \
  -archivePath "$OUT/X4Companion.xcarchive" \
  -exportOptionsPlist "$OUT/ExportOptions.plist" \
  -exportPath "$OUT/ipa" \
  -allowProvisioningUpdates

echo "IPA: $(ls "$OUT"/ipa/*.ipa)"
