"""Build Chiaki's account library with Clang 22.1.8 for the webOS SDK or run its Mac fixture.

Set CHIAKI_NG_CORE to the Mac checkout's lib/chiaki-ng-core and TOOLCHAIN_DIR
to the ARM Buildroot SDK. Run this before build-webos.sh, then set
CHIAKI_PSN_ARCHIVE to the printed absolute path for the app build.
The --test mode uses the Mac project's offline fixtures and never contacts PSN.
"""
import concurrent.futures
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
core = Path(os.environ["CHIAKI_NG_CORE"]).resolve()
llvm = Path(os.getenv("LLVM_PREFIX", "/opt/homebrew/opt/llvm@22"))
out = root / "build-webos" / "port"
out.mkdir(parents=True, exist_ok=True)
os.chdir(out)
host = "--test" in sys.argv
platform = "darwin" if host else "posix"
clang = llvm / "bin/clang++"
version = "22.1.8"
if version not in subprocess.check_output([clang, "--version"], text=True):
    raise SystemExit("Use LLVM " + version + " with its matching runtime source")


def run(*args, **kwargs):
    subprocess.run(args, check=True, **kwargs)


def runtime():
    archive = out / "llvm.tar.xz"
    name = f"llvm-project-{version}.src"
    digest = "922f1817a0df7b1489272d18134ee0087a8b068828f87ac63b9861b1a9965888"
    if not archive.exists():
        url = f"https://github.com/llvm/llvm-project/releases/download/llvmorg-{version}/{name}.tar.xz"
        run("curl", "-fsSL", "--retry", "2", url, "-o", "llvm.part")
        Path("llvm.part").replace(archive)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != digest:
        raise SystemExit("LLVM archive digest mismatch")
    if not Path("libcxx/src/include/aligned_alloc.h").exists():
        parts = ["libc", "libcxx", "libcxxabi", "libunwind", "cmake", "runtimes",
                 "llvm/cmake", "llvm/utils/llvm-lit", "llvm/include/llvm/Config"]
        run("tar", "-xf", archive, "--strip-components=1", *(f"{name}/{x}" for x in parts))

    # glibc 2.12 supplies posix_memalign, and GCC's ARM unwinder supplies this ABI symbol.
    alloc = Path("libcxx/src/include/aligned_alloc.h")
    abi = Path("libcxxabi/src/cxa_personality.cpp")
    if "elif !defined(__ANDROID__) || __ANDROID_API__ >= 28" in alloc.read_text():
        alloc.write_text(alloc.read_text().replace(
            "elif !defined(__ANDROID__) || __ANDROID_API__ >= 28", "elif 0"))
    if not abi.read_text().startswith("#include <unwind.h>"):
        abi.write_text('#include <unwind.h>\nextern "C" _Unwind_Reason_Code '
                       '__gnu_unwind_frame(_Unwind_Exception *, _Unwind_Context *);\n' + abi.read_text())
    cflags = " ".join(["-I" + str(out / "libc"), *common, *arm])
    config = {
        "CMAKE_SYSTEM_NAME": "Linux", "CMAKE_SYSTEM_PROCESSOR": "arm",
        "CMAKE_SYSROOT": sysroot, "CMAKE_TRY_COMPILE_TARGET_TYPE": "STATIC_LIBRARY",
        "CMAKE_BUILD_TYPE": "MinSizeRel", "CMAKE_C_FLAGS": cflags, "CMAKE_CXX_FLAGS": cflags,
        "LLVM_ENABLE_RUNTIMES": "libcxx;libcxxabi", "LIBCXX_ENABLE_SHARED": "OFF",
        "LIBCXXABI_ENABLE_SHARED": "OFF", "LIBCXXABI_USE_LLVM_UNWINDER": "OFF",
        "LIBCXX_ENABLE_STATIC_ABI_LIBRARY": "ON", "LIBCXX_ENABLE_TIME_ZONE_DATABASE": "OFF",
        "LIBCXX_INCLUDE_TESTS": "OFF", "LIBCXXABI_INCLUDE_TESTS": "OFF",
        "LLVM_INCLUDE_TESTS": "OFF", "LLVM_ENABLE_PER_TARGET_RUNTIME_DIR": "OFF",
        "CMAKE_INSTALL_PREFIX": out / "rt-install",
    }
    for lang in ("C", "CXX", "ASM"):
        config[f"CMAKE_{lang}_COMPILER"] = clang if lang == "CXX" else llvm / "bin/clang"
        config[f"CMAKE_{lang}_COMPILER_TARGET"] = "arm-linux-gnueabi"
    run("cmake", "-G", "Ninja", "-S", "runtimes", "-B", "rt",
        *(f"-D{k}={v}" for k, v in config.items()))
    run("ninja", "-C", "rt", "-j5", "cxx_static", "cxxabi_static")


common = ["-ffunction-sections", "-fdata-sections"]
flags = ["-std=c++23", "-nostdinc++", "-O1", *common, "-fvisibility=hidden",
         "-DGLZ_DISABLE_ALWAYS_INLINE", "-I", core, "-I", core / "include",
         "-isystem", core / "src/lib", "-isystem", core / "src/lib/simdutf"]
if host:
    flags += ["-isysroot", subprocess.check_output(["xcrun", "--show-sdk-path"], text=True).strip(),
              "-isystem", llvm / "include/c++/v1", "-I/opt/homebrew/opt/curl/include",
              "-I/opt/homebrew/opt/openssl@3/include", "-I/opt/homebrew/include"]
else:
    sysroot = Path(os.environ["TOOLCHAIN_DIR"]) / "arm-webos-linux-gnueabi/sysroot"
    arm = ["-march=armv7-a", "-mfpu=neon-fp16", "-mfloat-abi=softfp", "-D_GNU_SOURCE",
           "-D_FILE_OFFSET_BITS=64", "-D_LARGEFILE_SOURCE"]
    runtime()
    flags += ["--target=arm-linux-gnueabi", "--sysroot=" + str(sysroot), *arm,
              "-isystem", out / "rt/include/c++/v1",
              "-I", Path(os.getenv("WEBOS_STAGING_DIR", out.parent / "staging")) / "include"]

sources = f"""
core/net/transport/http/* core/users/model/* core/users/usecases/qr_sign_in
core/users/usecases/sign_in core/users/adapters/ps_user core/users/adapters/user_roster
core/users/adapters/account_claims core/users/signed_in_users core/users/request_budget
core/users/request_pacer core/users/server_time core/psn/auth/* core/utils/diagnostics/sensitive_text
core/utils/diagnostics/http_call core/utils/diagnostics/http_call_log core/utils/diagnostics/api_name
core/utils/diagnostics/http_marked_text core/utils/text/ascii platform/clock/steady platform/clock/system
platform/threading/{platform} platform/threading/provider platform/memory/secure_zero_{platform}
platform/curl/transfer platform/http/curl/provider platform/http/curl/transport
platform/http/curl/curl_transfer platform/http/curl/transport_log lib/simdutf/simdutf
platform/http/provider core/psn/session core/users/cloud_relaunch core/psn/graphql/stats
"""
objdir = out / ("test-objects" if host else "arm-objects")
objdir.mkdir(exist_ok=True)
files = sorted(f for pattern in sources.split() for f in (core / "src").glob(pattern + ".cpp"))


def compile_cpp(f):
    obj = objdir / ("_".join(f.relative_to(core / "src").parts) + ".o")
    dep = obj.with_suffix(".d")
    if dep.exists() and obj.exists():
        dependencies = dep.read_text().replace("\\\n", " ").partition(":")[2].split()
        if all(Path(x).exists() and Path(x).stat().st_mtime < obj.stat().st_mtime
               for x in [*dependencies, __file__]):
            return obj
    run(clang, *flags, "-MMD", "-MF", dep, "-c", f, "-o", obj)
    return obj


with concurrent.futures.ThreadPoolExecutor(5) as pool:
    objects = list(pool.map(compile_cpp, files))

if host:
    test = (core / "tests/unit/core/users/usecases/qr_sign_in_tests.cpp").read_text()
    fixture = re.search(r"static constexpr std::string_view page_url =.*?scopes:.*?;", test, re.S)
    if not fixture:
        raise SystemExit("Upstream QR fixture changed")
    Path("qr_fixture.inc").write_text(fixture.group())
    libs = subprocess.check_output(["pkg-config", "--libs", "sdl2", "json-c"], text=True).split()
    headers = subprocess.check_output(["pkg-config", "--cflags", "sdl2", "json-c"], text=True).split()
    run("cc", *headers, "-I/opt/homebrew/opt/openssl@3/include", "-c",
        root / "src/session_store.c", "-o", "session-store.o")
    run(clang, *flags, "-I.", root / "tests/psn_core.cpp", "session-store.o", *objects, "-Wl,-dead_strip",
        "-L" + str(llvm / "lib/c++"), "-Wl,-rpath," + str(llvm / "lib/c++"),
        "-L/opt/homebrew/opt/curl/lib", "-lcurl", "-L/opt/homebrew/opt/openssl@3/lib",
        "-lcrypto", *libs, "-o", "check-core")
    run("./check-core")
else:
    run(clang, *flags, "-c", root / "src/psn_core.cpp", "-o", "bridge.o")
    archive = out / "libtvpsn.a"
    archive.unlink(missing_ok=True)
    run(llvm / "bin/llvm-ar", "rcs", archive, "bridge.o", *objects)
    notices = ["Chiaki NG core (AGPL-3.0) and dependencies", (core / "LICENSE").read_text()]
    for rel in ("boost/LICENSE_1_0.txt", "glaze/LICENSE", "simdutf/LICENSE-MIT",
                "magic_enum/LICENSE", "rigtorp/LICENSE"):
        notices.extend([rel, (core / "src/lib" / rel).read_text()])
    for rel in ("libcxx/LICENSE.TXT", "libcxxabi/LICENSE.TXT"):
        notices.extend([rel, Path(rel).read_text()])
    Path("core-licenses.txt").write_text("\n\n".join(notices))
    print(archive)
