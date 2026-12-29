#!/bin/bash
# appimage/build-stream.sh [OUT]: builds the AppImage of avatar-stream in an Ubuntu 22.04 container (docker). APPIMAGETOOL = path of appimagetool.
set -e; R=$(cd "$(dirname "$0")/.." && pwd); O=$(realpath -m "${1:-$R/build-appimage-stream}"); mkdir -p "$O"
# Why this system: see appimage/build.sh.
docker build -q -t avatar-stream-build - <<'D'
FROM ubuntu:22.04
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends g++ cmake make pkg-config git libusb-1.0-0-dev libfftw3-dev qt6-base-dev libqt6opengl6-dev qt6-wayland libgl-dev libegl-dev libxkbcommon-dev libvulkan-dev nasm ca-certificates >/dev/null
# The x265 that video.h was tested with (GPL-2.0-or-later), 8 bits only
RUN git clone -q --depth 1 -b 4.4 https://github.com/Multicorewareinc/x265.git /x265 && cd /x265 && test "$(git rev-parse HEAD)" = 8a37c0476b0399002f45c371bfafaea1c3176838 && cmake -S source -B b -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/opt/x265 -DENABLE_CLI=OFF -DENABLE_SHARED=ON -DENABLE_LIBNUMA=OFF >/dev/null && cmake --build b -j6 >/dev/null 2>&1 && cmake --install b >/dev/null && cp COPYING /opt/x265/ && rm -rf /x265
RUN apt-get install -y -qq --no-install-recommends patchelf >/dev/null
ENV PKG_CONFIG_PATH=/opt/x265/lib/pkgconfig LD_LIBRARY_PATH=/opt/x265/lib
D
U=(-u "$(id -u):$(id -g)"); docker info -f "{{.SecurityOptions}}" | grep -q rootless && U=()          # rootless: root inside is you outside
# The libraries are found by RPATH, not LD_LIBRARY_PATH: the window starts the system's ffmpeg and python3, which must keep their own
docker run --rm "${U[@]}" -v "$R:/src:ro" -v "$O:/out" avatar-stream-build sh -ec '
  cmake -S /src/pc -B /out/b -DARCH=x86-64-v3 -DCMAKE_SKIP_BUILD_RPATH=ON "-DCMAKE_EXE_LINKER_FLAGS=-static-libstdc++ -static-libgcc -Wl,--disable-new-dtags,-rpath,\\\$ORIGIN/../lib" >/dev/null && cmake --build /out/b -j 6 --target avatar-stream-tx stream_test avatar-stream-gui
  d=/out/AppDir; rm -rf $d; mkdir -p $d/usr/bin $d/usr/lib $d/usr/plugins $d/usr/share/avatar-stream $d/usr/share/doc/avatar-stream; q=/usr/lib/x86_64-linux-gnu/qt6/plugins
  for p in avatar-stream-tx stream_test avatar-stream-gui; do cp /out/b/$p $d/usr/bin/; done; strip $d/usr/bin/*; cp /opt/x265/COPYING $d/usr/share/doc/avatar-stream/x265-COPYING
  for p in platforms/libqxcb.so platforms/libqwayland-egl.so platforms/libqwayland-generic.so xcbglintegrations wayland-shell-integration wayland-graphics-integration-client wayland-decoration-client platforminputcontexts imageformats/libqjpeg.so; do mkdir -p $d/usr/plugins/$(dirname $p); cp -r $q/$p $d/usr/plugins/$(dirname $p)/; done
  # what they need, except what every desktop has and what must match its graphics driver and fonts
  { ldd $d/usr/bin/*; find $d/usr/plugins -name "*.so" -exec ldd {} +; } | sed -n "s/.*=> \(\/[^ ]*\).*/\1/p" | sort -u | grep -vE "/(ld-linux|libc|libm|libmvec|libdl|librt|libpthread|libresolv|libstdc\+\+|libgcc_s|libGL|libEGL|libGLX|libGLdispatch|libOpenGL|libdrm|libgbm|libX11|libX11-xcb|libxcb|libXau|libXdmcp|libwayland-client|libfontconfig|libfreetype|libexpat|libz|libuuid)\.so" | while read -r l; do cp -Ln $l $d/usr/lib/; n=$(dpkg -S "*/$(basename $l)" 2>/dev/null | head -1 | cut -d: -f1); [ -z "$n" ] || cp -n /usr/share/doc/$n/copyright $d/usr/share/doc/avatar-stream/$n-copyright 2>/dev/null || true; done; strip --strip-unneeded $d/usr/lib/*.so* 2>/dev/null || true
  find $d/usr/plugins -name "*.so" -exec patchelf --force-rpath --set-rpath "\$ORIGIN/../../lib" {} +; find $d/usr/lib -name "*.so*" -exec patchelf --force-rpath --set-rpath "\$ORIGIN" {} +
  for l in libx265.so.224 libfftw3f.so.3 libusb-1.0.so.0 libQt6Widgets.so.6; do [ -e $d/usr/lib/$l ] || { echo "missing in the AppImage: $l"; exit 1; }; done'
A=$O/AppDir; cp "$R"/stream/{avatar-stream,screen.py} "$A/usr/share/avatar-stream/"; cp -r "$R/stream/assets" "$A/usr/share/avatar-stream/"; cp "$R"/{LICENSE,THIRD_PARTY_NOTICES.md} "$A/usr/share/doc/avatar-stream/"
cat > "$A/AppRun" <<'S'
#!/bin/sh
# without arguments: the window (X11 first, also on Wayland desktops, see build.sh). With arguments: avatar-stream in the terminal, needs python3
d=$(dirname "$(readlink -f "$0")")/usr; export AVATAR_STREAM_TX="$d/bin/avatar-stream-tx"; case "$1" in ''|--*) case "$1" in --help) ;; *)
unset QT_STYLE_OVERRIDE QT_QPA_PLATFORMTHEME; QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-xcb;wayland}" QT_PLUGIN_PATH="$d/plugins" exec "$d/bin/avatar-stream-gui" --dir "$d/share/avatar-stream" --tx "$AVATAR_STREAM_TX" "$@";; esac;; esac
[ "$1" = test ] && { shift; exec "$d/bin/stream_test" "$d/share/avatar-stream/assets" "$@"; }   # sends nothing
exec python3 "$d/share/avatar-stream/avatar-stream" "$@"
S
chmod +x "$A/AppRun" "$A"/usr/bin/*; cp "$R/appimage/avatar-openrx.png" "$A/avatar-stream.png"
printf '[Desktop Entry]\nType=Application\nName=avatar-stream\nComment=Show a picture, a video or your screen on Avatar goggles with an RTL8812EU adapter\nExec=avatar-stream\nIcon=avatar-stream\nCategories=AudioVideo;Video;\nTerminal=false\n' > "$A/avatar-stream.desktop"
cd "$O"; ARCH=x86_64 "${APPIMAGETOOL:-appimagetool}" --no-appstream AppDir avatar-stream-x86_64.AppImage; ls -l avatar-stream-x86_64.AppImage
