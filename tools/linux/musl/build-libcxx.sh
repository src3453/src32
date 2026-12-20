#!/bin/bash
# Builds libunwind, libc++abi and libc++ (static, with exceptions) for src32 against the musl sysroot.
# Needs the SRC32 LLVM (clang, llvm-ar) with the libunwind port in the llvm-project tree.
#   LLVM_SRC   (default ~/llvm-src32)   LLVM_BIN (default ~/llvm-src32-build/bin)
#   SYSROOT    (default ~/musl-src32-build/sysroot)   OUT (default ~/cxx-src32-build)
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
LLVM_SRC=${LLVM_SRC:-$HOME/llvm-src32}
LLVM_BIN=${LLVM_BIN:-$HOME/llvm-src32-build/bin}
SYSROOT=${SYSROOT:-$HOME/musl-src32-build/sysroot}
OUT=${OUT:-$HOME/cxx-src32-build}
mkdir -p "$OUT"; cd "$OUT"
cat > toolchain.cmake <<EOT
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR src32)
set(CMAKE_C_COMPILER $LLVM_BIN/clang)
set(CMAKE_CXX_COMPILER $LLVM_BIN/clang++)
set(CMAKE_AR $LLVM_BIN/llvm-ar)
set(CMAKE_RANLIB $HERE/../x11/ranlib)
set(CMAKE_C_COMPILER_TARGET src32)
set(CMAKE_CXX_COMPILER_TARGET src32)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
# the SRC32 backend has no libcall for these (see src32-cc)
set(CMAKE_C_FLAGS_INIT "-mcpu=cpt32 -fno-pic -fno-pie -isystem $SYSROOT/include -D__linux__=1 -D__unix__=1 -D_GNU_SOURCE -fno-builtin-floor -fno-builtin-ceil -fno-builtin-fmod -fno-builtin-modf")
set(CMAKE_CXX_FLAGS_INIT "\${CMAKE_C_FLAGS_INIT}")
set(CMAKE_ASM_FLAGS_INIT "-mcpu=cpt32 --target=src32")
EOT
rm -rf b
cmake -S "$LLVM_SRC/runtimes" -B b -DCMAKE_TOOLCHAIN_FILE="$PWD/toolchain.cmake" \
  -DLLVM_ENABLE_RUNTIMES="libunwind;libcxxabi;libcxx" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$OUT/install" \
  -DLIBUNWIND_ENABLE_SHARED=OFF -DLIBCXXABI_ENABLE_SHARED=OFF -DLIBCXX_ENABLE_SHARED=OFF \
  -DLIBUNWIND_USE_COMPILER_RT=OFF -DLIBCXXABI_USE_LLVM_UNWINDER=ON -DLIBCXXABI_USE_COMPILER_RT=OFF -DLIBCXX_USE_COMPILER_RT=OFF \
  -DLIBCXX_HAS_MUSL_LIBC=ON -DLIBCXX_ENABLE_FILESYSTEM=OFF -DLIBCXX_ENABLE_RANDOM_DEVICE=OFF \
  -DLIBCXX_INCLUDE_TESTS=OFF -DLIBCXXABI_INCLUDE_TESTS=OFF -DLIBUNWIND_INCLUDE_TESTS=OFF -DLIBCXX_INCLUDE_BENCHMARKS=OFF \
  -DLIBCXX_ENABLE_STATIC_ABI_LIBRARY=ON -DLIBCXX_CXX_ABI=libcxxabi -DLLVM_ENABLE_ASSERTIONS=OFF > cfg.log 2>&1 \
  || { tail -20 cfg.log; exit 1; }
make -C b -k -j8 > make.log 2>&1 || { grep "error" make.log | head -20; exit 1; }
make -C b install > install.log 2>&1
ls -l "$OUT"/install/lib/*.a
