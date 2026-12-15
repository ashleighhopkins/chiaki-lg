#!/bin/bash
# Mac host tests. Uses the ARM SDK headers as fixtures; no television or account access.
set -euo pipefail
cd "$(dirname "$0")/.."
out=build-webos
lib="$out/ng/lib"
sdk="${TOOLCHAIN_DIR:?Set TOOLCHAIN_DIR to the webOS SDK}/arm-webos-linux-gnueabi/sysroot"
tmp=$(mktemp -d "$out/feature-test.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
export SDL_VIDEODRIVER=dummy
export DYLD_FALLBACK_LIBRARY_PATH="/opt/homebrew/lib:/usr/local/lib:/usr/lib"
flags=(-std=gnu11 -Wall -Wextra -Werror -g -Isrc -I"$lib/include" -I"$out/chiaki_lib/include" -I/opt/homebrew/include -Ithird-party/ss4s/include -isystem third-party/vendor)
san=(-fsanitize=address,undefined -Wl,-dead_strip)
cc "${flags[@]}" "${san[@]}" tests/hdr_test.c src/hdr.c -o "$tmp/hdr"
"$tmp/hdr"
echo "PASS HDR10 VUI/SEI, SDR transition and malformed headers"
cc "${flags[@]}" "${san[@]}" tests/pairing.c src/pairing.c "$lib/src/base64.c" -o "$tmp/pair"
"$tmp/pair"
cc "${flags[@]}" "${san[@]}" tests/consoles.c src/consoles.c src/config.c $(pkg-config --libs json-c) -o "$tmp/consoles"
"$tmp/consoles"
mkdir -p "$out/pairing-test"
cc "${flags[@]}" $(pkg-config --cflags sdl2) tests/pairing_ui.c src/paint.c src/art.c $(pkg-config --libs sdl2) -o "$tmp/pair-ui"
PAIRING_TEST_DIR="$out/pairing-test" "$tmp/pair-ui"
echo "PASS discovery, pairing, switch, profile retention and failure rollback"
cc "${flags[@]}" -I/opt/homebrew/opt/openssl@3/include tests/internet.c src/internet.c -L/opt/homebrew/opt/openssl@3/lib -lcrypto $(pkg-config --libs sdl2) -o "$tmp/internet"
"$tmp/internet"
echo "PASS simulated PSN selection, cancellation and transport cleanup"
mkdir "$tmp/linux"
cp "$sdk"/usr/include/linux/{hidraw,hid,input}.h "$tmp/linux/"
cat >"$tmp/linux/types.h" <<'TYPES'
#include <stdint.h>
typedef uint8_t __u8; typedef int8_t __s8;
typedef uint16_t __u16; typedef int16_t __s16;
typedef uint32_t __u32; typedef int32_t __s32;
typedef uint64_t __u64; typedef int64_t __s64;
TYPES
for flag in '' '-DCHIAKI_ENABLE_COUCH'; do
    cc "${flags[@]}" -Wno-error "${san[@]}" -D_IOC_READ=0 -D_IOC_WRITE=0 -I"$tmp" $flag \
      tests/input.c src/ds5_out.c "$lib/src/controller.c" -o "$tmp/input"
    "$tmp/input"
done
echo "PASS single and multiple controller mapping, hotplug and modal isolation"
PLAYERS_PREVIEW=1 tests/couch.sh
