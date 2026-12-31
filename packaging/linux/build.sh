#!/bin/bash
# Builds Cloudy-x86_64.AppImage in a debian:bookworm container. See docs/download.md.
# Usage: build.sh WORK_DIRECTORY
set -euo pipefail
source=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$1"
work=$(cd "$1" && pwd)
prefix=$work/prefix
app=$work/AppDir
output=$work/output
libraries=/usr/lib/x86_64-linux-gnu
jobs=$(nproc)

ffmpeg=7.1.6
ffmpeg_sha256=d1406dea139dba8b99409d78222272fe25fe30cc5dad7e11c70874f45e4ed17f
# Newer NVIDIA headers would refuse older drivers. These accept 470 and up.
nvidia=11.1.5.3
nvidia_sha256=2974b91062197e0527dffa3aadd8fe3bfa6681ae45f5ff9181bc0ca6479abd59
go=1.27.5
go_sha256=174b28eaedab04ef98bf14ee72d24122d14f66fcde618c76028b61d9f88fff91
appimagetool_sha256=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
runtime_sha256=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d

download() { # URL SHA256 FILE
  if ! echo "$2  $3" | sha256sum --check --status 2>/dev/null; then
    curl --silent --show-error --fail --location --retry 3 --output "$3" "$1"
    echo "$2  $3" | sha256sum --check --quiet
  fi
}

mkdir -p "$work/downloads" "$prefix/lib/pkgconfig" "$output/sources"
cd "$work/downloads"
download "https://ffmpeg.org/releases/ffmpeg-$ffmpeg.tar.xz" $ffmpeg_sha256 "ffmpeg-$ffmpeg.tar.xz"
download "https://github.com/FFmpeg/nv-codec-headers/releases/download/n$nvidia/nv-codec-headers-$nvidia.tar.gz" \
  $nvidia_sha256 "nv-codec-headers-$nvidia.tar.gz"
download https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage \
  $appimagetool_sha256 appimagetool
download https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64 \
  $runtime_sha256 runtime
chmod +x appimagetool
download "https://go.dev/dl/go$go.linux-amd64.tar.gz" $go_sha256 "go$go.tar.gz"
if [ "$(cat "$work/go/VERSION" 2>/dev/null | head -n 1)" != "go$go" ]; then
  rm -rf "$work/go"
  tar -xf "go$go.tar.gz" -C "$work"
fi
export PATH=$work/go/bin:$PATH GOTOOLCHAIN=local

# The linker takes the first directory that has a library in any form. These are static, so the
# programs carry them. Everything that talks to the graphics card or desktop stays dynamic.
cp "$libraries/libx264.a" "$libraries/libsodium.a" "$libraries/libopus.a" "$prefix/lib/"
for library in x264 libsodium opus; do
  sed "s|^libdir=.*|libdir=$prefix/lib|" "$libraries/pkgconfig/$library.pc" \
    > "$prefix/lib/pkgconfig/$library.pc"
done
export PKG_CONFIG_PATH=$prefix/lib/pkgconfig

if [ ! -f "$prefix/lib/libavcodec.a" ]; then
  mkdir -p "$work/ffmpeg" "$work/nvidia"
  tar -xf "nv-codec-headers-$nvidia.tar.gz" -C "$work/nvidia" --strip-components=1
  make -C "$work/nvidia" PREFIX="$prefix" install > "$work/ffmpeg.log"
  tar -xf "ffmpeg-$ffmpeg.tar.xz" -C "$work/ffmpeg" --strip-components=1
  cd "$work/ffmpeg"
  ./configure --prefix="$prefix" --disable-everything --disable-autodetect --disable-programs \
    --disable-doc --disable-avformat --disable-avdevice --disable-avfilter --disable-swresample \
    --enable-gpl --enable-libx264 --enable-vaapi --enable-libdrm --enable-ffnvcodec \
    --enable-nvenc --enable-nvdec --enable-encoder=libx264,h264_nvenc,h264_vaapi \
    --enable-decoder=h264 --enable-parser=h264 --enable-hwaccel=h264_vaapi,h264_nvdec \
    >> "$work/ffmpeg.log"
  make -j"$jobs" >> "$work/ffmpeg.log"
  make install >> "$work/ffmpeg.log"
fi

cmake -S "$source" -B "$work/cloudy" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCLOUDY_RENDER=OFF \
  -DPKG_CONFIG_ARGN=--static \
  -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc -Wl,--as-needed -Wl,--exclude-libs,ALL"
cmake --build "$work/cloudy"
cargo build --release --locked --manifest-path "$source/app/Cargo.toml" --target-dir "$work/app"

"$source/link/build.sh" "$work/link" test
"$source/link/build.sh" "$work/link"

rm -rf "$app"
install -D -t "$app/usr/bin" "$work/cloudy"/cloudy-{host,client,keygen} "$work/app/release/cloudy" \
  "$work/link/cloudy-link"
strip "$app/usr/bin"/*
# Only used where the system has none, so that Cloudy still starts there.
install -D -m 644 -t "$app/usr/lib/fallback/libva" "$libraries"/libva{,-drm}.so.2
install -D -m 644 -t "$app/usr/lib/fallback/libpipewire" "$libraries/libpipewire-0.3.so.0"
install -m 755 "$source/packaging/linux/AppRun" "$app/AppRun"
install -m 644 "$source/packaging/linux/cloudy.desktop" "$source/packaging/linux/cloudy.png" "$app/"
ln -s cloudy.png "$app/.DirIcon"
install -D -m 644 -t "$app/usr/share/applications" "$source/packaging/linux/cloudy.desktop"
install -D -m 644 -t "$app/usr/share/icons/hicolor/256x256/apps" "$source/packaging/linux/cloudy.png"

licenses=$app/usr/share/licenses
install -D -m 644 "$source/LICENSE" "$licenses/cloudy"
install -m 644 "$source/app/assets/DepartureMono-LICENSE.txt" "$licenses/departure-mono"
install -m 644 "$work/ffmpeg/COPYING.GPLv2" "$licenses/ffmpeg"
install -m 644 "$source/packaging/LICENSES.txt" "$licenses/README"
for package in libx264-dev libsodium-dev libopus-dev libva2 libpipewire-0.3-0 libstdc++-12-dev; do
  install -m 644 "/usr/share/doc/$package/copyright" "$licenses/$package"
done
python3 "$source/packaging/rust_licenses.py" "$source/app/Cargo.toml" x86_64-unknown-linux-gnu \
  > "$licenses/rust-crates"
(cd "$source/link" && python3 "$source/packaging/go_licenses.py" "$work/link/link.mod" \
  "$(cat "$work/link/tags")") > "$licenses/go-modules"

# The GPL asks for the source of x264 and FFmpeg next to the download.
cp "$work/downloads/ffmpeg-$ffmpeg.tar.xz" "$output/sources/"
(cd "$output/sources" && apt-get source --download-only --quiet x264 > /dev/null)

cd "$output"
"$work/downloads/appimagetool" --appimage-extract-and-run --no-appstream \
  --runtime-file "$work/downloads/runtime" "$app" Cloudy-x86_64.AppImage
sha256sum Cloudy-x86_64.AppImage > Cloudy-x86_64.AppImage.sha256
