#!/bin/bash
# Assemble the unsigned .app bundle and .ipa from the Meson build output.
#
#   usage: bash ios/package-ipa.sh <build-dir> <output-ipa>
set -euo pipefail

BUILD_DIR="${1:?usage: package-ipa.sh <build-dir> <output-ipa>}"
OUT_IPA="${2:?usage: package-ipa.sh <build-dir> <output-ipa>}"
SRC_DIR="$(cd "$(dirname "$0")/.." && pwd)"

rm -rf Payload
mkdir -p "Payload/Powder.app"

cp "$BUILD_DIR/powder" "Payload/Powder.app/powder"
chmod +x "Payload/Powder.app/powder"
cp "$SRC_DIR/ios/Info.plist" "Payload/Powder.app/Info.plist"
printf 'APPL????' > "Payload/Powder.app/PkgInfo"

# App icons, rendered from upstream's pre-rendered 256px icon with sips.
ICON_SRC="$SRC_DIR/resources/generated_icons/icon_exe.png"
sips -z 180 180 "$ICON_SRC" --out "Payload/Powder.app/Icon-60@3x.png" >/dev/null
sips -z 152 152 "$ICON_SRC" --out "Payload/Powder.app/Icon-76@2x.png" >/dev/null
sips -z 167 167 "$ICON_SRC" --out "Payload/Powder.app/Icon-83.5@2x.png" >/dev/null

rm -f "$OUT_IPA"
zip -qr "$OUT_IPA" Payload
echo "IPA written to $OUT_IPA"
ls -la "$OUT_IPA"
unzip -l "$OUT_IPA" | head -20
