#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
out=build-webos
ng=${CHIAKI_SOURCE_DIR:-$out/ng}
crypto=${OPENSSL_PREFIX:-$(brew --prefix openssl@3)}
mkdir -p "$out/screens"
compile() {
    cc -std=gnu11 -O1 -Wall -Wextra -Wno-deprecated-declarations \
        -I"$ng/lib/include" -I"$out/chiaki_lib/include" -Ithird-party/vendor -Isrc \
        -I"$crypto/include" $(pkg-config --cflags sdl2 json-c) "$@" \
        $(pkg-config --libs sdl2 json-c) -lcurl -L"$crypto/lib" -lcrypto
}
if [[ -n "${CHIAKI_NG_CORE:-}" ]]; then
    python3 tools/build-psn-core.py --test
    tests/compare-quality.sh
    tests/compare-join.sh
fi
cc -std=gnu11 -Wall -Wextra -Ithird-party/ss4s/include -Isrc tests/hdr_test.c src/hdr.c -o "$out/hdr-test"
"$out/hdr-test"
compile tests/quality.c src/quality.c src/quality_transport.c -o "$out/quality-test"
"$out/quality-test"
compile tests/catalog.c src/config.c src/art.c src/session_store.c third-party/vendor/qrcodegen.c -o "$out/catalog-test"
"$out/catalog-test"
compile tests/library_ui.c src/library_ui.c src/paint.c src/art.c -o "$out/grid-test"
"$out/grid-test"
compile tests/preview.c src/setup_flow.c src/consoles.c src/library_ui.c src/stream_menu.c src/quality.c src/config.c src/config_import.c src/paint.c src/art.c src/session_store.c src/signin.c \
    third-party/vendor/qrcodegen.c -o "$out/preview"
"$out/preview"
for file in "$out/screens/"*.bmp; do
    sips -s format png "$file" --out "${file%.bmp}.png" >/dev/null
done
swift tests/readqr.swift
