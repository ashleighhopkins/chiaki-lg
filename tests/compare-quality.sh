#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
core=${CHIAKI_NG_CORE:?Set CHIAKI_NG_CORE to the Mac app core}
llvm=${LLVM_PREFIX:-/opt/homebrew/opt/llvm@22}
mkdir -p build-webos/quality-mac
ln -sfn "$core/cmake" build-webos/quality-mac/cmake
(cd build-webos/quality-mac && cmake -P cmake/Takion.cmake)
cc -O2 -std=gnu11 -c src/quality.c -o build-webos/quality-test.o
"$llvm/bin/clang++" -isysroot "$(xcrun --show-sdk-path)" -std=c++23 -O2 -nostdinc++ -isystem "$llvm/include/c++/v1" \
    -Ibuild-webos/quality-mac/generated -I"$core" -I"$core/include" -isystem "$core/src/lib" -isystem "$core/src/lib/simdutf" \
    -ffunction-sections -fdata-sections -Wl,-dead_strip -L"$llvm/lib/c++" -Wl,-rpath,"$llvm/lib/c++" \
    "$core/src/core/net/protocol/remote_play/stream/cloud_stream_media.cpp" tests/quality_mac.cpp \
    build-webos/quality-test.o -o build-webos/compare-quality
build-webos/compare-quality
