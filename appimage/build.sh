#!/bin/bash
# appimage/build.sh [OUT]: builds the Linux AppImage in an Ubuntu 22.04 container (docker), so that it runs on older systems too. APPIMAGETOOL = path of appimagetool.
set -e; R=$(cd "$(dirname "$0")/.." && pwd); O=$(realpath -m "${1:-$R/build-appimage}"); mkdir -p "$O"
# 22.04: its C library is old enough for most systems still in use, and it has the oldest Qt this window works with (6.2).
docker build -q -t avatar-openrx-build - <<'D'
FROM ubuntu:22.04
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends g++ cmake make pkg-config libusb-1.0-0-dev qt6-base-dev libqt6opengl6-dev qt6-wayland libgl-dev libegl-dev libxkbcommon-dev libvulkan-dev nasm curl ca-certificates xz-utils >/dev/null
# Only the HEVC decoder of FFmpeg (LGPL 2.1 or later), built in
RUN mkdir /ff && cd /ff && curl -fsSLO https://ffmpeg.org/releases/ffmpeg-7.1.1.tar.xz && echo "733984395e0dbbe5c046abda2dc49a5544e7e0e1e2366bba849222ae9e3a03b1  ffmpeg-7.1.1.tar.xz" | sha256sum -c && tar xf ffmpeg-7.1.1.tar.xz && cd ffmpeg-7.1.1 && ./configure --prefix=/opt/ff --disable-everything --disable-autodetect --disable-programs --disable-doc --disable-avdevice --disable-avformat --disable-avfilter --disable-swscale --disable-swresample --disable-network --enable-decoder=hevc --enable-parser=hevc --enable-pic >/dev/null && make -j6 >/dev/null 2>&1 && make install >/dev/null && cp COPYING.LGPLv2.1 /opt/ff/ && rm -rf /ff
ENV PKG_CONFIG_PATH=/opt/ff/lib/pkgconfig
D
U=(-u "$(id -u):$(id -g)"); docker info -f "{{.SecurityOptions}}" | grep -q rootless && U=()          # rootless: root inside is you outside
# x86-64-v3 (AVX2, about 2013 and later): the decoder is too slow without it [G: not measured].
docker run --rm "${U[@]}" -v "$R:/src:ro" -v "$O:/out" avatar-openrx-build sh -ec '
  cmake -S /src/pc -B /out/b -DARCH=x86-64-v3 -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc" >/dev/null && cmake --build /out/b -j 6 --target live avatar-openrx-gui
  d=/out/AppDir; rm -rf $d; mkdir -p $d/usr/bin $d/usr/lib $d/usr/plugins $d/usr/share/avatar-openrx/osd $d/usr/share/doc/avatar-openrx; q=/usr/lib/x86_64-linux-gnu/qt6/plugins
  cp /out/b/live $d/usr/bin/live.bin; cp /out/b/avatar-openrx-gui $d/usr/bin/gui.bin; strip $d/usr/bin/*.bin; cp /opt/ff/COPYING.LGPLv2.1 $d/usr/share/doc/avatar-openrx/ffmpeg-LGPLv2.1
  for p in platforms/libqxcb.so platforms/libqwayland-egl.so platforms/libqwayland-generic.so xcbglintegrations wayland-shell-integration wayland-graphics-integration-client wayland-decoration-client platforminputcontexts; do mkdir -p $d/usr/plugins/$(dirname $p); cp -r $q/$p $d/usr/plugins/$(dirname $p)/; done
  # what they need, except what every desktop has and what must match its graphics driver and fonts
  { ldd $d/usr/bin/*.bin; find $d/usr/plugins -name "*.so" -exec ldd {} +; } | sed -n "s/.*=> \(\/[^ ]*\).*/\1/p" | sort -u | grep -vE "/(ld-linux|libc|libm|libdl|librt|libpthread|libresolv|libstdc\+\+|libgcc_s|libGL|libEGL|libGLX|libGLdispatch|libOpenGL|libdrm|libgbm|libX11|libX11-xcb|libxcb|libXau|libXdmcp|libwayland-client|libfontconfig|libfreetype|libexpat|libz|libuuid)\.so" | while read -r l; do cp -Ln $l $d/usr/lib/; n=$(dpkg -S "*/$(basename $l)" 2>/dev/null | head -1 | cut -d: -f1); [ -z "$n" ] || cp -n /usr/share/doc/$n/copyright $d/usr/share/doc/avatar-openrx/$n-copyright 2>/dev/null || true; done; strip --strip-unneeded $d/usr/lib/*.so* 2>/dev/null || true'
A=$O/AppDir; printf '#!/bin/sh\nd=$(dirname "$(readlink -f "$0")"); LD_LIBRARY_PATH="$d/../lib" exec "$d/live.bin" "$@"\n' > "$A/usr/bin/live"
# X11 first, also on Wayland desktops: with the Wayland part of Qt 6.2 the window stays empty on NVIDIA cards
printf '#!/bin/sh\nd=$(dirname "$(readlink -f "$0")"); unset QT_PLUGIN_PATH QT_STYLE_OVERRIDE QT_QPA_PLATFORMTHEME; QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-xcb;wayland}" QT_PLUGIN_PATH="$d/../plugins" LD_LIBRARY_PATH="$d/../lib" exec "$d/gui.bin" "$@"\n' > "$A/usr/bin/gui"
cp "$R/appimage/avatar-openrx" "$A/usr/bin/"; chmod +x "$A"/usr/bin/*
cp "$R"/app/src/main/assets/{tables,beacons,commands}.bin "$A/usr/share/avatar-openrx/"; cp "$R"/app/src/main/assets/osd/* "$A/usr/share/avatar-openrx/osd/"; cp "$R"/{LICENSE,THIRD_PARTY_NOTICES.md} "$A/usr/share/doc/avatar-openrx/"
sed -i 's#^H=.*#H=$(cd "$(dirname "$(readlink -f "$0")")/../.." \&\& pwd); L=$H/usr/bin/live; A=$H/usr/share/avatar-openrx#' "$A/usr/bin/avatar-openrx"
ln -sf usr/bin/avatar-openrx "$A/AppRun"; cp "$R/appimage/avatar-openrx.png" "$A/"; cp "$R/appimage/avatar-openrx.desktop" "$A/"
cd "$O"; ARCH=x86_64 "${APPIMAGETOOL:-appimagetool}" --no-appstream AppDir avatar-openrx-x86_64.AppImage; ls -l avatar-openrx-x86_64.AppImage
