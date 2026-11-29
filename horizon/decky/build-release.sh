#!/bin/bash
# Build a self-contained DeckLevel plugin zip for sharing.
#
#   horizon/decky/build-release.sh
#
# Produces horizon/decky/out/DeckLevel.zip, which installs from Decky's
# developer settings ("Install plugin from URL" / "from ZIP"). The zip has
# everything the plugin needs: the panel, its Python backend, the gyro
# script and the overlay program.
#
# The overlay is compiled in a Debian 12 distrobox (glibc 2.36) so it also
# runs on SteamOS Stable, not just the newest SteamOS that this repo's
# normal build (horizon/install.sh, Arch container) targets.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
BOX=horizon-deb12
JS_BOX=mangobuild
NAME=DeckLevel
OUT="$HERE/out"
STAGE="$OUT/$NAME"
IMGUI=$(ls -d "$REPO"/subprojects/imgui-*/ | head -1)

say() { printf '\n==> %s\n' "$*"; }

if ! distrobox list | grep -q " $BOX "; then
    say "Creating the $BOX build container"
    distrobox create --yes --name "$BOX" --image docker.io/library/debian:12
    distrobox enter "$BOX" -- sh -c "sudo apt-get update -qq &&
        sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
            g++ libglfw3-dev libx11-dev libgl-dev libdrm-dev"
fi

rm -rf "$OUT"
mkdir -p "$STAGE/bin" "$STAGE/dist" "$OUT/include"
# Debian keeps the kernel DRM headers under libdrm/; the source uses drm/.
ln -s /usr/include/libdrm "$OUT/include/drm"

say "Compiling horizon-overlay (Debian 12 / glibc 2.36)"
distrobox enter "$BOX" -- g++ -O2 -std=c++17 -DNDEBUG \
    -I"$IMGUI" -I"$IMGUI/backends" -I"$REPO/src" -I"$OUT/include" \
    "$REPO/src/app/horizon_overlay.cpp" "$REPO/src/horizon.cpp" \
    "$IMGUI/imgui.cpp" "$IMGUI/imgui_draw.cpp" "$IMGUI/imgui_tables.cpp" \
    "$IMGUI/imgui_widgets.cpp" \
    "$IMGUI/backends/imgui_impl_glfw.cpp" "$IMGUI/backends/imgui_impl_opengl3.cpp" \
    -static-libstdc++ -static-libgcc -s \
    -lglfw -lX11 -lGL -ldl \
    -o "$STAGE/bin/horizon-overlay"

say "Building the Quick Access panel"
distrobox enter "$JS_BOX" -- sh -c "cd '$HERE' &&
    pnpm install --reporter=silent && pnpm build >/dev/null"

say "Assembling $NAME.zip"
cp "$HERE/dist/index.js" "$STAGE/dist/"
cp "$HERE/main.py" "$HERE/plugin.json" "$HERE/package.json" "$HERE/LICENSE" \
   "$HERE/README.md" "$STAGE/"
cp "$REPO/horizon/gyro_to_mangohud.py" "$STAGE/bin/"
chmod 755 "$STAGE/bin/horizon-overlay" "$STAGE/bin/gyro_to_mangohud.py"
(cd "$OUT" && rm -f "$NAME.zip" && python3 -c "
import os, zipfile, sys
with zipfile.ZipFile('$NAME.zip', 'w', zipfile.ZIP_DEFLATED) as z:
    for root, _, files in os.walk('$NAME'):
        for f in sorted(files):
            p = os.path.join(root, f)
            info = zipfile.ZipInfo.from_file(p)
            info.compress_type = zipfile.ZIP_DEFLATED
            with open(p, 'rb') as fh:
                z.writestr(info, fh.read())
")

say "Checking the overlay runs on older SteamOS"
newest=$(objdump -T "$STAGE/bin/horizon-overlay" | grep -oE 'GLIBC_[0-9.]+' | sort -Vu | tail -1)
echo "Newest glibc symbol needed: $newest"

echo
echo "Done: $OUT/$NAME.zip ($(du -h "$OUT/$NAME.zip" | cut -f1))"
