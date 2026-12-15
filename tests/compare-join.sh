#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
core=${CHIAKI_NG_CORE:?Set CHIAKI_NG_CORE to the Mac app core}
llvm=${LLVM_PREFIX:-/opt/homebrew/opt/llvm@22}
out=build-webos/quality-mac
mkdir -p "$out"
ln -sfn "$core/cmake" "$out/cmake"
(cd "$out" && cmake -P cmake/Takion.cmake)
for src in tests/join_parity.c src/couch.c build-webos/ng/lib/src/base64.c; do
  cc -std=gnu11 -O2 -Isrc -Ibuild-webos/ng/lib/include -Ibuild-webos/chiaki_lib/include -c "$src" -o "$out/$(basename "$src").o"
done
"$llvm/bin/clang++" -isysroot "$(xcrun --show-sdk-path)" -std=c++23 -O2 -nostdinc++ -isystem "$llvm/include/c++/v1" \
    -I"$out/generated" -I"$core" -I"$core/include" -isystem "$core/src/lib" -isystem "$core/src/lib/simdutf" \
    -ffunction-sections -fdata-sections -Wl,-dead_strip -L"$llvm/lib/c++" -Wl,-rpath,"$llvm/lib/c++" \
    "$core/src/core/net/protocol/remote_play/ctrl_codec.cpp" "$core/src/core/users/model/account_id.cpp" \
    "$core/src/platform/memory/secure_zero_darwin.cpp" "$core/src/lib/simdutf/simdutf.cpp" tests/join_parity.cpp \
    "$out"/{join_parity,couch,base64}.c.o -o "$out/compare-join"
"$out/compare-join"
