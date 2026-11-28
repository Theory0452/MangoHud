#!/bin/bash
# Build and install the MangoHud horizon overlay (64-bit and 32-bit) plus
# the gyro script, launcher and config, all into your home folder so
# SteamOS updates don't touch them.
#
#   horizon/install.sh             build + install everything
#   horizon/install.sh --uninstall remove what this script installed
#
# Builds run inside a distrobox container (SteamOS has no compiler); the
# container is created on first run.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
CONTAINER="mangobuild"
PREFIX="$HOME/.local"
SHARE_DIR="$PREFIX/share/mangohud-horizon"
LAYER_DIR="$PREFIX/share/vulkan/implicit_layer.d"
CONFIG="$HOME/.config/MangoHud/horizon.conf"

say() { printf '\n==> %s\n' "$*"; }

uninstall() {
    say "Removing horizon overlay files"
    rm -fv "$PREFIX/bin/horizon-launch" "$PREFIX/bin/mangohud" \
           "$LAYER_DIR/MangoHud.x86_64.json" "$LAYER_DIR/MangoHud.x86.json"
    rm -rfv "$PREFIX/lib/mangohud" "$PREFIX/lib32/mangohud" "$SHARE_DIR"
    rm -fv "$PREFIX/lib/i386-linux-gnu" "$PREFIX/lib/x86_64-linux-gnu"
    echo "Left in place: $CONFIG (your settings) and the '$CONTAINER' container."
    echo "Remove Steam launch options that use horizon-launch yourself."
}

in_box() { distrobox enter "$CONTAINER" -- "$@"; }

ensure_container() {
    if distrobox list 2>/dev/null | grep -qw "$CONTAINER"; then
        return
    fi
    say "Creating build container '$CONTAINER' (first run only, downloads ~400 MB)"
    distrobox create -n "$CONTAINER" -i docker.io/library/archlinux:latest --yes
    in_box sh -c '
        grep -q "^\[multilib\]" /etc/pacman.conf ||
            printf "\n[multilib]\nInclude = /etc/pacman.d/mirrorlist\n" | sudo tee -a /etc/pacman.conf >/dev/null
        sudo pacman -Syu --noconfirm --needed \
            base-devel git meson ninja cmake glslang python-mako \
            libx11 libxrandr wayland libxkbcommon dbus vulkan-headers \
            nlohmann-json libglvnd mesa \
            lib32-gcc-libs lib32-glibc lib32-libx11 lib32-libxrandr lib32-wayland \
            lib32-libxkbcommon lib32-dbus lib32-libglvnd lib32-vulkan-icd-loader patchelf'
}

build_and_install() {
    local opts="--prefix=$PREFIX -Dwith_xnvctrl=disabled -Dtests=disabled -Dmangoplot=disabled -Dinclude_doc=false"
    cd "$REPO"

    say "Building 64-bit"
    [ -f build-local/build.ninja ] || in_box meson setup build-local $opts
    in_box ninja -C build-local
    in_box meson install -C build-local --quiet

    say "Building 32-bit"
    [ -f build-local32/build.ninja ] ||
        in_box env CC="gcc -m32" CXX="g++ -m32" PKG_CONFIG_PATH=/usr/lib32/pkgconfig \
            meson setup build-local32 --libdir=lib32 $opts
    in_box ninja -C build-local32
    in_box meson install -C build-local32 --quiet

    # SteamOS doesn't ship a 32-bit libxkbcommon, which MangoHud needs.
    # Bundle it next to the 32-bit libraries and make them look in their
    # own folder first.
    local lib32dir="$PREFIX/lib32/mangohud"
    in_box sh -c "cp -L /usr/lib32/libxkbcommon.so.0 '$lib32dir/' &&
        patchelf --set-rpath '\$ORIGIN' '$lib32dir/libMangoHud.so' '$lib32dir/libMangoHud_opengl.so'"

    # The launcher finds its preload library via the dynamic linker's $LIB.
    # SteamOS uses lib / lib32; Debian-style runtimes use lib/<triplet>.
    ln -sfn ../lib32 "$PREFIX/lib/i386-linux-gnu"
    ln -sfn . "$PREFIX/lib/x86_64-linux-gnu"
}

install_scripts() {
    say "Installing gyro script, launcher and config"
    install -Dm755 "$REPO/horizon/gyro_to_mangohud.py" "$SHARE_DIR/gyro_to_mangohud.py"
    install -Dm755 "$REPO/horizon/drive_demo.py" "$SHARE_DIR/drive_demo.py"
    install -Dm755 "$REPO/horizon/horizon-launch" "$PREFIX/bin/horizon-launch"
    if [ -f "$CONFIG" ]; then
        echo "Keeping your existing $CONFIG"
    else
        install -Dm644 "$REPO/horizon/horizon.conf" "$CONFIG"
    fi
}

if [ "${1:-}" = "--uninstall" ]; then
    uninstall
    exit 0
fi

ensure_container
build_and_install
install_scripts

say "Done"
cat <<EOF
Set a game's Steam launch options to:
    $PREFIX/bin/horizon-launch %command%
Hold the Deck in your normal playing position for the first ~3 seconds
after launching (that's when "level" is calibrated).
EOF
