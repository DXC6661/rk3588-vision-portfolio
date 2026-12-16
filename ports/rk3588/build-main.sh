#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
base="$HOME/embedded"
root=${RK_SYSROOT:-$base/sysroots/rk3588s-debian11}
lib=$root/usr/lib/aarch64-linux-gnu
inc=$root/usr/include
qt=$base/qt/5.15.2+dfsg-9+deb11u1/usr/include/aarch64-linux-gnu/qt5
out=$base/builds/rk3588s-debian11/MHF_GimbalQt_RK3588
mkdir -p "$out"

# Locate required Qt5 libs (Widgets, Gui, Core, Network) and FFmpeg libs.
find_qt_lib() {
    local name="$1"
    for cand in "$lib/libQt5${name}.so.5.15.2" "$lib/libQt5${name}.so.5" "$lib/libQt5${name}.so"; do
        if [[ -e "$cand" ]]; then echo "$cand"; return 0; fi
    done
    return 1
}

qt_widgets=$(find_qt_lib Widgets) || { echo "Missing libQt5Widgets in $lib" >&2; exit 1; }
qt_gui=$(find_qt_lib Gui) || { echo "Missing libQt5Gui in $lib" >&2; exit 1; }
qt_core=$(find_qt_lib Core) || { echo "Missing libQt5Core in $lib" >&2; exit 1; }
qt_network=$(find_qt_lib Network) || {
    echo "Missing libQt5Network in $lib" >&2
    exit 1
}

for hdr in "$qt/QtWidgets/QApplication" "$qt/QtNetwork/QTcpServer"; do
    [[ -f "$hdr" ]] || { echo "Missing Qt header: $hdr" >&2; exit 1; }
done

libs=("$qt_widgets" "$qt_gui" "$qt_core" "$qt_network" "$lib"/lib{avformat,avcodec,swscale,avutil}.so)
for f in "${libs[@]}"; do
    [[ -e "$f" ]] || { echo "Missing library: $f" >&2; exit 1; }
done

extra_flags=()
extra_link_flags=()

# Optional auto-detection of Qt5SerialPort.
serial_inc=""
for cand in "$qt/QtSerialPort" "$inc/aarch64-linux-gnu/qt5/QtSerialPort"; do
    if [[ -f "$cand/QSerialPort" ]]; then serial_inc="$cand"; break; fi
done
serial_lib=""
if serial_lib=$(find_qt_lib SerialPort 2>/dev/null) && [[ -n "$serial_inc" ]]; then
    echo "QtSerialPort detected: $serial_lib ($serial_inc)"
    extra_flags+=(-DMHF_HAS_SERIALPORT "-I$serial_inc")
    libs+=("$serial_lib")
else
    echo "Notice: QtSerialPort not found in sysroot; building with full TCP/UDP gimbal control."
fi

# Auto-detection of Rockchip RKNN Runtime (rknn_api.h + librknnrt.so).
rknn_inc=""
for cand in "$base/rknn/include" "$inc" "$root/usr/local/include"; do
    if [[ -f "$cand/rknn_api.h" ]]; then rknn_inc="$cand"; break; fi
done
rknn_lib_dir=""
for cand in "$base/rknn/lib" "$lib" "$root/usr/lib"; do
    if [[ -e "$cand/librknnrt.so" ]]; then rknn_lib_dir="$cand"; break; fi
done
if [[ -n "$rknn_inc" && -n "$rknn_lib_dir" ]]; then
    echo "RKNN NPU detected: $rknn_lib_dir/librknnrt.so (header: $rknn_inc/rknn_api.h)"
    extra_flags+=(-DMHF_HAS_RKNN "-I$rknn_inc")
    # Use -L/-lrknnrt so DT_NEEDED records clean 'librknnrt.so' even without DT_SONAME.
    extra_link_flags+=("-L$rknn_lib_dir" "-Wl,-rpath-link,$rknn_lib_dir" "-Wl,-rpath,/usr/lib" "-lrknnrt")
else
    echo "Notice: RKNN header/lib not found yet (checked ~/embedded/rknn/{include,lib})."
    echo "        Building without NPU link; sync rknn_api.h & librknnrt.so to enable NanoTrack v2 NPU."
fi

# Generate Qt meta-objects and resources using VM moc/rcc when available, else use packed generated/.
gen=generated
moc_source="pre-generated (Windows pack-main.py)"
if [[ -x /usr/lib/qt5/bin/moc && -x /usr/lib/qt5/bin/rcc ]]; then
    gen="$out/gen"
    rm -rf "$gen"
    mkdir -p "$gen"
    moc_source="VM $(/usr/lib/qt5/bin/moc -v 2>&1)"
    moc_args=(-DMHF_RK3588 -Isrc)
    if [[ ${#extra_flags[@]} -gt 0 ]]; then moc_args+=("${extra_flags[@]}"); fi
    /usr/lib/qt5/bin/moc "${moc_args[@]}" -f mainwindow.h src/mainwindow.h -o "$gen/moc_mainwindow.cpp"
    /usr/lib/qt5/bin/moc "${moc_args[@]}" -f videocanvas.h src/videocanvas.h -o "$gen/moc_videocanvas.cpp"
    /usr/lib/qt5/bin/moc "${moc_args[@]}" -f camerastream.h src/camerastream.h -o "$gen/moc_camerastream.cpp"
    /usr/lib/qt5/bin/moc "${moc_args[@]}" -f link.h src/link.h -o "$gen/moc_link.cpp"
    /usr/lib/qt5/bin/moc "${moc_args[@]}" -f discovery.h src/discovery.h -o "$gen/moc_discovery.cpp"
    /usr/lib/qt5/bin/moc "${moc_args[@]}" -f camerazoomcontroller.h src/camerazoomcontroller.h -o "$gen/moc_camerazoomcontroller.cpp"
    /usr/lib/qt5/bin/moc "${moc_args[@]}" -f tracking/trackingworker.h src/tracking/trackingworker.h -o "$gen/moc_trackingworker.cpp"
    /usr/lib/qt5/bin/rcc --format-version 1 theme.qrc -o "$gen/qrc_theme.cpp"
fi
echo "Qt codegen: $moc_source"

# Compile pure-C discovery protocol object with aarch64-linux-gnu-gcc against Debian 11 sysroot.
disc_obj="$out/discovery_protocol.o"
aarch64-linux-gnu-gcc --sysroot="$root" -std=c99 -O2 -fPIC -nostdinc \
    -isystem "$(aarch64-linux-gnu-gcc -print-file-name=include)" \
    -isystem "$inc/aarch64-linux-gnu" -isystem "$inc" \
    -c firmware_reference/discovery_protocol.c -o "$disc_obj"

# Compile and link all C++14 sources.
exe="$out/MHF_GimbalQt"
bash ports/rk3588/rk-cxx.sh -DMHF_RK3588 -fPIC \
    -Isrc -Isrc/tracking -I"$qt" -I"$qt/QtWidgets" -I"$qt/QtCore" -I"$qt/QtGui" -I"$qt/QtNetwork" \
    ${extra_flags[@]+"${extra_flags[@]}"} \
    src/main.cpp \
    src/mainwindow.cpp \
    src/protocol.cpp \
    src/link.cpp \
    src/discovery.cpp \
    src/camerastream.cpp \
    src/videocanvas.cpp \
    src/camerazoomcontroller.cpp \
    src/motorpipanel.cpp \
    src/tracking/followcontroller.cpp \
    src/tracking/nanotrack_tracker.cpp \
    src/tracking/nanotrack_rknn_session.cpp \
    src/tracking/trackingworker.cpp \
    "$disc_obj" \
    "$gen/moc_mainwindow.cpp" \
    "$gen/moc_videocanvas.cpp" \
    "$gen/moc_camerastream.cpp" \
    "$gen/moc_link.cpp" \
    "$gen/moc_discovery.cpp" \
    "$gen/moc_camerazoomcontroller.cpp" \
    "$gen/moc_trackingworker.cpp" \
    "$gen/qrc_theme.cpp" \
    "${libs[@]}" ${extra_link_flags[@]+"${extra_link_flags[@]}"} -Wl,-Map,"$exe.map" -o "$exe"

# Verify ELF architecture, GLIBC <= 2.31, GLIBCXX <= 3.4.28, and dynamic dependencies.
file "$exe"
aarch64-linux-gnu-readelf -h "$exe" | grep -q 'AArch64' || { echo "Not an AArch64 ELF!" >&2; exit 1; }

glibc_versions=$(aarch64-linux-gnu-readelf -V "$exe" | grep -oE 'GLIBC_[0-9.]+' | sort -Vu || true)
if [[ -n "$glibc_versions" && $(printf '%s\n' "$glibc_versions" GLIBC_2.31 | sort -V | tail -1) != GLIBC_2.31 ]]; then
    echo "Incompatible GLIBC requirement: $glibc_versions" >&2
    exit 1
fi

glibcxx_versions=$(aarch64-linux-gnu-readelf -V "$exe" | grep -oE 'GLIBCXX_[0-9.]+' | sort -Vu || true)
if [[ -n "$glibcxx_versions" && $(printf '%s\n' "$glibcxx_versions" GLIBCXX_3.4.28 | sort -V | tail -1) != GLIBCXX_3.4.28 ]]; then
    echo "Incompatible GLIBCXX requirement (Debian 11 max 3.4.28): $glibcxx_versions" >&2
    exit 1
fi

needed=$(aarch64-linux-gnu-readelf -d "$exe" | grep 'NEEDED' || true)
digest=$(sha256sum "$exe" | cut -d' ' -f1)
{
    echo "binary: $exe"
    echo "sha256: $digest"
    echo "moc: $moc_source"
    echo "rknn_enabled: $( [[ -n "$rknn_inc" && -n "$rknn_lib_dir" ]] && echo yes || echo no )"
    echo "max_glibc: $(printf '%s\n' "$glibc_versions" | tail -1)"
    echo "max_glibcxx: $(printf '%s\n' "$glibcxx_versions" | tail -1)"
    echo "needed:"
    echo "$needed"
} > "$exe.manifest.txt"

cat "$exe.manifest.txt"
echo "Built OK: $exe"

bench_exe=""
if [[ -n "$rknn_inc" && -n "$rknn_lib_dir" && -f ports/rk3588/bench_nanotrack_rknn.cpp ]]; then
    bench_exe="$out/bench_nanotrack_rknn"
    bash ports/rk3588/rk-cxx.sh -DMHF_RK3588 -DMHF_HAS_RKNN -fPIC \
        -Isrc -Isrc/tracking "-I$rknn_inc" \
        ports/rk3588/bench_nanotrack_rknn.cpp \
        src/tracking/nanotrack_rknn_session.cpp \
        ${extra_link_flags[@]+"${extra_link_flags[@]}"} -o "$bench_exe"
    echo "Built OK: $bench_exe"
fi

if [[ ${1:-} == --deploy ]]; then
    : "${BOARD:?Set BOARD=user@host}"
    folder="MHF_GimbalQt_RK3588-$(date +%Y%m%d-%H%M%S)"
    ssh "$BOARD" "set -eu; mkdir ~/$folder; cd ~/$folder; cat > MHF_GimbalQt; echo '$digest  MHF_GimbalQt' | sha256sum -c -; chmod 755 MHF_GimbalQt; ln -sfn ~/$folder ~/MHF_current; echo '--- Board ldd check ---'; ldd ./MHF_GimbalQt; if ldd ./MHF_GimbalQt | grep -q 'not found'; then echo 'MISSING SHARED LIB ON BOARD' >&2; exit 1; fi" < "$exe"
    if [[ -n "$bench_exe" && -x "$bench_exe" ]]; then
        bench_digest=$(sha256sum "$bench_exe" | cut -d' ' -f1)
        ssh "$BOARD" "set -eu; cd ~/$folder; cat > bench_nanotrack_rknn; echo '$bench_digest  bench_nanotrack_rknn' | sha256sum -c -; chmod 755 bench_nanotrack_rknn" < "$bench_exe"
    fi
    echo ""
    echo "=== Deploy OK (SHA256 + ldd verified; ~/MHF_current updated) ==="
    echo "Run on Orange Pi: ~/MHF_current/MHF_GimbalQt"
    if [[ -n "$bench_exe" ]]; then
        echo "Benchmark NPU  : ~/MHF_current/bench_nanotrack_rknn ~/models"
    fi
fi
