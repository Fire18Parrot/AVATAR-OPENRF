#!/bin/bash
# appimage/build.sh [OUT]: builds the Linux AppImage in an Ubuntu 22.04 container (docker), so that it runs on older systems too. APPIMAGETOOL = path of appimagetool.
set -e; R=$(cd "$(dirname "$0")/.." && pwd); O=$(realpath -m "${1:-$R/build-appimage}"); mkdir -p "$O"
docker build -q -t avatar-openrx-build - <<'D'
FROM ubuntu:22.04
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends g++ cmake make pkg-config libusb-1.0-0-dev >/dev/null
D
U=(-u "$(id -u):$(id -g)"); docker info -f "{{.SecurityOptions}}" | grep -q rootless && U=()          # rootless: root inside is you outside
docker run --rm "${U[@]}" -v "$R:/src:ro" -v "$O:/out" avatar-openrx-build sh -ec '
  cmake -S /src/pc -B /out/b -DARCH=x86-64-v3 -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc" >/dev/null && cmake --build /out/b -j 6 --target live
  d=/out/AppDir; rm -rf $d; mkdir -p $d/usr/bin $d/usr/lib $d/usr/share/avatar-openrx $d/usr/share/doc/avatar-openrx
  cp /out/b/live $d/usr/bin/live.bin; strip $d/usr/bin/live.bin; cp -L /usr/lib/x86_64-linux-gnu/libusb-1.0.so.0 $d/usr/lib/; cp /usr/share/doc/libusb-1.0-0/copyright $d/usr/share/doc/avatar-openrx/libusb-copyright'
A=$O/AppDir; printf '#!/bin/sh\nd=$(dirname "$(readlink -f "$0")"); LD_LIBRARY_PATH="$d/../lib" exec "$d/live.bin" "$@"\n' > "$A/usr/bin/live"; cp "$R/appimage/avatar-openrx" "$A/usr/bin/"; chmod +x "$A"/usr/bin/*
cp "$R"/app/src/main/assets/{tables,beacons,commands}.bin "$A/usr/share/avatar-openrx/"; cp "$R"/{LICENSE,THIRD_PARTY_NOTICES.md} "$A/usr/share/doc/avatar-openrx/"
sed -i 's#^H=.*#H=$(cd "$(dirname "$(readlink -f "$0")")/../.." \&\& pwd); L=$H/usr/bin/live; A=$H/usr/share/avatar-openrx#' "$A/usr/bin/avatar-openrx"
ln -sf usr/bin/avatar-openrx "$A/AppRun"; cp "$R/appimage/avatar-openrx.svg" "$A/"; cp "$R/appimage/avatar-openrx.desktop" "$A/"
cd "$O"; ARCH=x86_64 "${APPIMAGETOOL:-appimagetool}" --no-appstream AppDir avatar-openrx-x86_64.AppImage; ls -l avatar-openrx-x86_64.AppImage
