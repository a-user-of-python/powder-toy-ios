#!/bin/bash
# Generate the Meson cross file (plus compiler/pkg-config wrapper scripts)
# for building The Powder Toy for iOS arm64.
#
#   usage: bash ios/gen-cross.sh <output-dir> <deps-prefix>
#
# The cross file marks the host as darwin/aarch64 (so upstream's macOS code
# paths are reused) and sets the external property tpt_ios=true, which the
# port's Meson patch uses to enable iOS-specific behaviour. See CHANGES.md.
set -euo pipefail

OUT="${1:?usage: gen-cross.sh <output-dir> <deps-prefix>}"
PREFIX="${2:?usage: gen-cross.sh <output-dir> <deps-prefix>}"
MINVER="15.0"

mkdir -p "$OUT"
SDKROOT="$(xcrun --sdk iphoneos --show-sdk-path)"

cat > "$OUT/clang-ios" <<EOF
#!/bin/sh
exec clang -arch arm64 -miphoneos-version-min=$MINVER -isysroot "$SDKROOT" "\$@"
EOF
cat > "$OUT/clang++-ios" <<EOF
#!/bin/sh
exec clang++ -arch arm64 -miphoneos-version-min=$MINVER -isysroot "$SDKROOT" "\$@"
EOF
cat > "$OUT/pkg-config-ios" <<EOF
#!/bin/sh
export PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig"
export PKG_CONFIG_SYSTEM_LIBRARY_PATH="$SDKROOT/usr/lib"
export PKG_CONFIG_SYSTEM_INCLUDE_PATH="$SDKROOT/usr/include"
exec pkg-config "\$@"
EOF
cat > "$OUT/clang-objc-ios" <<EOF
#!/bin/sh
exec clang -x objective-c -arch arm64 -miphoneos-version-min=$MINVER -isysroot "$SDKROOT" "\$@"
EOF
cat > "$OUT/clang-objcpp-ios" <<EOF
#!/bin/sh
exec clang++ -x objective-c++ -arch arm64 -miphoneos-version-min=$MINVER -isysroot "$SDKROOT" "\$@"
EOF
chmod +x "$OUT/clang-ios" "$OUT/clang++-ios" "$OUT/pkg-config-ios" "$OUT/clang-objc-ios" "$OUT/clang-objcpp-ios"

cat > "$OUT/ios-arm64.ini" <<EOF
[binaries]
c = '$OUT/clang-ios'
cpp = '$OUT/clang++-ios'
objc = '$OUT/clang-objc-ios'
objcpp = '$OUT/clang-objcpp-ios'
ar = '$(xcrun --sdk iphoneos -f ar)'
ranlib = '$(xcrun --sdk iphoneos -f ranlib)'
strip = '$(xcrun --sdk iphoneos -f strip)'
pkgconfig = '$OUT/pkg-config-ios'

[properties]
tpt_ios = true
needs_exe_wrapper = true
cmake_prefix_path = '$PREFIX'

[host_machine]
system = 'darwin'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
EOF

echo "cross file written to $OUT/ios-arm64.ini"
cat "$OUT/ios-arm64.ini"
