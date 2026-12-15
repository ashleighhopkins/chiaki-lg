#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
build=build-webos
lib=${COUCH_LIB:-$build/ng/lib}
pb=$build/ng/third-party/nanopb
gen=$build/chiaki_lib
tmp=$(mktemp -d "$build/couch.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cc -std=gnu11 -O1 -g -Wall -fsanitize=address,undefined -Wl,-dead_strip \
  -Isrc -I"$gen/include" -I"$lib/include" -I"$lib/src" -I"$pb" -I"$gen/protobuf" \
  -I/opt/homebrew/include tests/couch.c tests/couch_wire.c src/couch.c "$lib/src/controller.c" \
  "$lib/src/feedback.c" "$lib/src/thread.c" "$lib/src/log.c" \
  "$gen/protobuf/takion.pb.c" "$pb/pb_encode.c" "$pb/pb_decode.c" "$pb/pb_common.c" \
  -o "$tmp/couch"
"$tmp/couch"
cc -std=gnu11 -O1 -g -Wall -fsanitize=address,undefined -Wl,-dead_strip \
  -Isrc -Ithird-party/vendor -I"$gen/include" -I"$lib/include" -I/opt/homebrew/include \
  $(pkg-config --cflags sdl2) tests/players.c src/players.c src/paint.c src/couch.c \
  "$lib/src/base64.c" $(pkg-config --libs sdl2) -o "$tmp/players"
DYLD_FALLBACK_LIBRARY_PATH="/opt/homebrew/lib:/usr/local/lib:/usr/lib" "$tmp/players"
