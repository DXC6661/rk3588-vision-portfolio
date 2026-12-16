#!/usr/bin/env bash
# Single-step C++14 build for Orange Pi 5 Debian 11 (glibc 2.31 / GCC 10 ABI).
set -euo pipefail
root=${RK_SYSROOT:-$HOME/embedded/sysroots/rk3588s-debian11}
lib=$root/usr/lib/aarch64-linux-gnu
inc=$root/usr/include
cxx=aarch64-linux-gnu-g++
for file in "$inc/c++/10/iostream" "$lib"/{Scrt1.o,libstdc++.so.6,libm.so.6,libgcc_s.so.1,libc.so}; do
    [[ -f $file ]] || { echo "Missing: $file" >&2; exit 1; }
done
pthread_lib=()
if [[ -f "$lib/libpthread.so.0" ]]; then
    pthread_lib=("$lib/libpthread.so.0")
elif [[ -f "$root/lib/aarch64-linux-gnu/libpthread.so.0" ]]; then
    pthread_lib=("$root/lib/aarch64-linux-gnu/libpthread.so.0")
fi
exec "$cxx" --sysroot="$root" -std=c++14 -O2 -finput-charset=UTF-8 -fexec-charset=UTF-8 -nostdinc -nodefaultlibs \
    -isystem "$inc/c++/10" -isystem "$inc/aarch64-linux-gnu/c++/10" \
    -isystem "$inc/c++/10/backward" -isystem "$("$cxx" -print-file-name=include)" \
    -isystem "$inc/aarch64-linux-gnu" -isystem "$inc" \
    -B"$lib/" -L"$lib" -Wl,-rpath-link,"$lib" "$@" \
    "$lib/libstdc++.so.6" "$lib/libm.so.6" ${pthread_lib[@]+"${pthread_lib[@]}"} -lgcc "$lib/libgcc_s.so.1" \
    "$lib/libc.so" -lgcc "$lib/libgcc_s.so.1"
