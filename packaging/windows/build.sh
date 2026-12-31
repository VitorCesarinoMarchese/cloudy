#!/bin/bash
# Builds Cloudy-Setup.exe in MSYS2's CLANG64 shell. See docs/windows.md.
# Needs Go too. Usage: build.sh WORK_DIRECTORY CLOUDY_EXE
# CLOUDY_EXE is the app, built by cargo with -C target-feature=+crt-static.
set -euo pipefail
source=$(cd "$(dirname "$0")/../.." && pwd)
app=$(realpath "$2")
mkdir -p "$1"
work=$(cd "$1" && pwd)
prefix=$work/prefix
files=$work/files
output=$work/output
system=$MINGW_PREFIX
jobs=$(nproc)

# The same versions as in ../linux/build.sh.
ffmpeg=7.1.6
ffmpeg_sha256=d1406dea139dba8b99409d78222272fe25fe30cc5dad7e11c70874f45e4ed17f
nvidia=11.1.5.3
nvidia_sha256=2974b91062197e0527dffa3aadd8fe3bfa6681ae45f5ff9181bc0ca6479abd59

download() { # URL SHA256 FILE
  if ! echo "$2  $3" | sha256sum --check --status 2>/dev/null; then
    curl --silent --show-error --fail --location --retry 3 --output "$3" "$1"
    echo "$2  $3" | sha256sum --check --quiet
  fi
}

mkdir -p "$work/downloads" "$prefix/include" "$prefix/lib/pkgconfig" "$output/sources"
cd "$work/downloads"
download "https://ffmpeg.org/releases/ffmpeg-$ffmpeg.tar.xz" $ffmpeg_sha256 "ffmpeg-$ffmpeg.tar.xz"
download "https://github.com/FFmpeg/nv-codec-headers/releases/download/n$nvidia/nv-codec-headers-$nvidia.tar.gz" \
  $nvidia_sha256 "nv-codec-headers-$nvidia.tar.gz"

# The programs carry these, so that they need no DLLs besides those of Windows.
cp "$system"/lib/lib{x264,sodium,opus}.a "$prefix/lib/"
cp -r "$system/include/opus" "$prefix/include/"
for library in x264 libsodium opus; do
  sed "s|^libdir=.*|libdir=$(cygpath -m "$prefix")/lib|; s|-DX264_API_IMPORTS||" \
    "$system/lib/pkgconfig/$library.pc" > "$prefix/lib/pkgconfig/$library.pc"
done
export PKG_CONFIG_PATH=$prefix/lib/pkgconfig

if [ ! -f "$prefix/lib/libavcodec.a" ]; then
  mkdir -p "$work/ffmpeg" "$work/nvidia"
  tar -xf "nv-codec-headers-$nvidia.tar.gz" -C "$work/nvidia" --strip-components=1
  make -C "$work/nvidia" PREFIX="$prefix" install > "$work/ffmpeg.log"
  tar -xf "ffmpeg-$ffmpeg.tar.xz" -C "$work/ffmpeg" --strip-components=1
  cd "$work/ffmpeg"
  ./configure --prefix="$(cygpath -m "$prefix")" --cc=clang --cxx=clang++ --ar=llvm-ar \
    --nm=llvm-nm --ranlib=llvm-ranlib --pkg-config-flags=--static \
    --disable-everything --disable-autodetect --disable-programs \
    --disable-doc --disable-avformat --disable-avdevice --disable-avfilter --disable-swresample \
    --enable-w32threads --enable-gpl --enable-libx264 --enable-ffnvcodec \
    --enable-nvenc --enable-nvdec --enable-encoder=libx264,h264_nvenc \
    --enable-decoder=h264 --enable-parser=h264 --enable-hwaccel=h264_nvdec \
    >> "$work/ffmpeg.log" || { tail -n 30 ffbuild/config.log; exit 1; }
  make -j"$jobs" >> "$work/ffmpeg.log" 2>&1 || { tail -n 30 "$work/ffmpeg.log"; exit 1; }
  make install >> "$work/ffmpeg.log"
fi

cmake -S "$source" -B "$work/cloudy" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCLOUDY_RENDER=OFF \
  -DPKG_CONFIG_ARGN=--static -DCMAKE_EXE_LINKER_FLAGS=-static
cmake --build "$work/cloudy"
"$source/link/build.sh" "$work/link"

rm -rf "$files"
install -D -t "$files" "$work/cloudy"/cloudy-{host,client,keygen}.exe
install "$work/link/cloudy-link.exe" "$files/"
install "$app" "$files/cloudy.exe"
strip "$files"/cloudy-{host,client,keygen}.exe
install -m 644 "$source/packaging/windows/cloudy.ico" "$files/"
for program in "$files"/*.exe; do # A DLL that came from MSYS2 would be missing elsewhere.
  if ldd "$program" | grep -F "$system/"; then
    echo "$program needs the DLLs above, which are not in the installer." >&2
    exit 1
  fi
done

licenses=$files/licenses
mkdir -p "$licenses"
cp "$source/LICENSE" "$licenses/cloudy.txt"
cp "$source/app/assets/DepartureMono-LICENSE.txt" "$licenses/departure-mono.txt"
cp "$work/ffmpeg/COPYING.GPLv2" "$licenses/ffmpeg.txt"
cp "$source/packaging/LICENSES.txt" "$licenses/README.txt"
for package in libsodium opus libc++ crt; do
  find "$system/share/licenses/$package" -type f | while read -r file; do
    cp "$file" "$licenses/$package-$(basename "$file").txt"
  done
done
python "$source/packaging/rust_licenses.py" "$source/app/Cargo.toml" x86_64-pc-windows-msvc \
  > "$licenses/rust-crates.txt"
(cd "$source/link" && python "$source/packaging/go_licenses.py" "$(cygpath -m "$work/link/link.mod")" \
  "$(cat "$work/link/tags")") > "$licenses/go-modules.txt"

# The GPL asks for the source of x264 and FFmpeg next to the download.
cp "$work/downloads/ffmpeg-$ffmpeg.tar.xz" "$output/sources/"
x264=$(pacman -Q "$MINGW_PACKAGE_PREFIX-libx264" "$MINGW_PACKAGE_PREFIX-x264" 2>/dev/null | head -n 1 | cut -d ' ' -f 2)
curl --silent --show-error --fail --location --retry 3 --output "$output/sources/mingw-w64-x264-$x264.src.tar.zst" \
  "https://repo.msys2.org/mingw/sources/mingw-w64-x264-$x264.src.tar.zst"

version=$(sed -n 's/^version = "\(.*\)"/\1/p' "$source/app/Cargo.toml" | head -n 1 | tr -d '\r')
makensis -V2 "-DVERSION=$version" "-DNUMBERS=${version%%-*}.0" "-DFILES=$(cygpath -w "$files")" "-DOUTPUT=$(cygpath -w "$output/Cloudy-Setup.exe")" \
  "$(cygpath -w "$source/packaging/windows/installer.nsi")"
cd "$output"
sha256sum Cloudy-Setup.exe > Cloudy-Setup.exe.sha256
