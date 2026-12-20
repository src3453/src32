# Common environment for the X11 port (tools/linux/x11). Source it; it needs no arguments.
#   X11_ROOT   work area                      (default ~/xsrc32: dl/ src/ tools/ host/ prefix/ build/)
#   LLVM_BIN, SYSROOT  as musl/src32-cc
here_x11=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
export X11_ROOT=${X11_ROOT:-$HOME/xsrc32}
export PREFIX=$X11_ROOT/prefix
export LLVM_BIN=${LLVM_BIN:-$HOME/llvm-src32-build/bin}
export SYSROOT=${SYSROOT:-$HOME/musl-src32-build/sysroot}
export KHDR=${KHDR:-$HOME/linux-src32-build/usr/include}
export RANLIB_BIN=$here_x11/ranlib
export SRC32_CC=$here_x11/../musl/src32-cc
export PATH=$X11_ROOT/tools:$X11_ROOT/host/bin:$PATH
export MESON="python3 $X11_ROOT/tools/meson-1.6.1/meson.py"
export PKG_CONFIG=$X11_ROOT/host/bin/pkg-config
# Target packages only: never look at the host's .pc files.
export PKG_CONFIG_LIBDIR=$PREFIX/lib/pkgconfig:$PREFIX/share/pkgconfig
export PKG_CONFIG_PATH=
mkdir -p "$PREFIX" "$X11_ROOT/build"

# meson cross file for the SRC32 musl toolchain
write_cross_file() {
  cat > "$X11_ROOT/src32.cross" <<CROSS
[binaries]
c = ['$SRC32_CC']
ar = '$LLVM_BIN/llvm-ar'
strip = '$LLVM_BIN/llvm-strip'
ranlib = '$here_x11/ranlib'
pkg-config = '$PKG_CONFIG'

[host_machine]
system = 'linux'
cpu_family = 'src32'
cpu = 'src32'
endian = 'big'

[built-in options]
c_args = ['-O2', '-w', '-I$PREFIX/include', '-I$KHDR']
c_link_args = ['-L$PREFIX/lib']
default_library = 'static'
prefer_static = true
b_staticpic = false

[properties]
needs_exe_wrapper = true
skip_sanity_check = false
CROSS
}
