#!/bin/bash
# Build and install the horizon overlay, all into your home folder so
# SteamOS updates don't touch it:
#   - horizon-overlay: always-on overlay on top of every game in Game Mode
#     (systemd user services, started with Game Mode)
#   - the MangoHud layer (64-bit and 32-bit) + horizon-launch, for drawing
#     inside individual games via Steam launch options (e.g. desktop mode)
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
UNIT_DIR="$HOME/.config/systemd/user"
CONFIG="$HOME/.config/MangoHud/horizon.conf"
SERVICES="horizon-gyro.service horizon-overlay.service"
DECKY_PLUGIN="horizon-overlay"

say() { printf '\n==> %s\n' "$*"; }

uninstall() {
    say "Stopping and removing the Game Mode services"
    systemctl --user disable --now $SERVICES 2>/dev/null || true
    for s in $SERVICES; do rm -fv "$UNIT_DIR/$s"; done
    systemctl --user daemon-reload

    say "Removing horizon overlay files"
    rm -fv "$PREFIX/bin/horizon-launch" "$PREFIX/bin/horizon-ctl" \
           "$PREFIX/bin/horizon-overlay" "$PREFIX/bin/mangohud" \
           "$LAYER_DIR/MangoHud.x86_64.json" "$LAYER_DIR/MangoHud.x86.json"
    rm -rfv "$PREFIX/lib/mangohud" "$PREFIX/lib32/mangohud" "$SHARE_DIR"
    rm -fv "$PREFIX/lib/i386-linux-gnu" "$PREFIX/lib/x86_64-linux-gnu"
    rm -rfv "$HOME/homebrew/plugins/$DECKY_PLUGIN"
    echo "Left in place: $CONFIG (your settings) and the '$CONTAINER' container."
    echo "Remove Steam launch options / non-Steam shortcuts that use horizon-* yourself."
}

in_box() { distrobox enter "$CONTAINER" -- "$@"; }

ensure_container() {
    if ! distrobox list 2>/dev/null | grep -qw "$CONTAINER"; then
        say "Creating build container '$CONTAINER' (first run only, downloads ~400 MB)"
        distrobox create -n "$CONTAINER" -i docker.io/library/archlinux:latest --yes
    fi
    # Make sure all build dependencies are there (quick no-op when they are).
    in_box sh -c '
        grep -q "^\[multilib\]" /etc/pacman.conf ||
            printf "\n[multilib]\nInclude = /etc/pacman.d/mirrorlist\n" | sudo tee -a /etc/pacman.conf >/dev/null
        pacman -Q glfw patchelf lib32-libxkbcommon >/dev/null 2>&1 ||
        sudo pacman -Syu --noconfirm --needed \
            base-devel git meson ninja cmake glslang python-mako \
            libx11 libxrandr wayland libxkbcommon dbus vulkan-headers \
            nlohmann-json libglvnd mesa glfw \
            lib32-gcc-libs lib32-glibc lib32-libx11 lib32-libxrandr lib32-wayland \
            lib32-libxkbcommon lib32-dbus lib32-libglvnd lib32-vulkan-icd-loader patchelf'
}

build_and_install() {
    local opts="--prefix=$PREFIX -Dwith_xnvctrl=disabled -Dtests=disabled -Dmangoplot=disabled -Dinclude_doc=false"
    cd "$REPO"

    say "Building 64-bit (MangoHud layer + horizon-overlay app)"
    [ -f build-local/build.ninja ] || in_box meson setup build-local $opts
    # The app needs imgui's GLFW/OpenGL backends (subproject options only
    # take effect via configure once the subproject exists).
    in_box meson configure build-local -Dhorizon_overlay=true \
        -Dimgui:glfw=enabled -Dimgui:opengl=enabled >/dev/null
    in_box ninja -C build-local
    in_box meson install -C build-local --quiet

    say "Building 32-bit (MangoHud layer for 32-bit games)"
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
    say "Installing gyro script, launcher, horizon-ctl and config"
    install -Dm755 "$REPO/horizon/gyro_to_mangohud.py" "$SHARE_DIR/gyro_to_mangohud.py"
    install -Dm755 "$REPO/horizon/drive_demo.py" "$SHARE_DIR/drive_demo.py"
    install -Dm644 "$REPO/horizon/README.md" "$SHARE_DIR/README.md"
    install -Dm755 "$REPO/horizon/horizon-launch" "$PREFIX/bin/horizon-launch"
    install -Dm755 "$REPO/horizon/horizon-ctl" "$PREFIX/bin/horizon-ctl"
    if [ -f "$CONFIG" ]; then
        echo "Keeping your existing $CONFIG"
    else
        install -Dm644 "$REPO/horizon/horizon.conf" "$CONFIG"
    fi
}

install_services() {
    say "Installing Game Mode services"
    for s in $SERVICES; do
        install -Dm644 "$REPO/horizon/systemd/$s" "$UNIT_DIR/$s"
    done
    systemctl --user daemon-reload
    # Start with every Game Mode session from now on.
    systemctl --user enable $SERVICES
    # If we're in Game Mode right now, restart them to pick up the new build.
    if systemctl --user is-active --quiet gamescope-session.target; then
        systemctl --user restart $SERVICES
    fi
}

install_decky_plugin() {
    local plugins="$HOME/homebrew/plugins"
    if [ ! -d "$plugins" ]; then
        echo "Decky Loader not found; skipping the Quick Access plugin."
        return
    fi
    say "Building and installing the Decky plugin"
    in_box sh -c "cd '$REPO/horizon/decky' &&
        { command -v pnpm >/dev/null || sudo pacman -S --noconfirm --needed nodejs pnpm >/dev/null; } &&
        pnpm install --reporter=silent && pnpm build >/dev/null"
    local dest="$plugins/$DECKY_PLUGIN"
    local stage
    stage=$(mktemp -d)
    cp -r "$REPO/horizon/decky/dist" "$stage/"
    cp "$REPO/horizon/decky/main.py" "$REPO/horizon/decky/plugin.json" \
       "$REPO/horizon/decky/package.json" "$REPO/horizon/decky/LICENSE" "$stage/"
    # The plugin runs these itself (and switches off the systemd services
    # above while it's installed).
    mkdir -p "$stage/bin"
    cp "$PREFIX/bin/horizon-overlay" "$REPO/horizon/gyro_to_mangohud.py" "$stage/bin/"
    if diff -rq "$stage" "$dest" >/dev/null 2>&1; then
        rm -rf "$stage"
        echo "Decky plugin unchanged, leaving $dest as is."
        return
    fi
    # Decky makes plugin folders root-owned once it has loaded them.
    local as_root=""
    if [ ! -w "$plugins" ] || { [ -e "$dest" ] && [ ! -O "$dest" ]; }; then
        echo "Decky's plugin folder is owned by root; sudo is needed to update it."
        as_root="sudo"
    fi
    $as_root rm -rf "$dest"
    $as_root mkdir -p "$dest"
    $as_root cp -r "$stage/." "$dest/"
    rm -rf "$stage"
    # Decky keeps an already-loaded plugin's old backend running, so
    # restart it to load the new one.
    if systemctl is-active --quiet plugin_loader.service; then
        echo "Restarting Decky so it loads the new plugin..."
        sudo systemctl restart plugin_loader.service
    fi
    echo "Installed to $dest."
}

if [ "${1:-}" = "--uninstall" ]; then
    uninstall
    exit 0
fi

ensure_container
build_and_install
install_scripts
install_services
install_decky_plugin

say "Done"
cat <<EOF
Game Mode: the horizon now appears on top of every game automatically
(keep Steam's performance overlay off). Hold the Deck in your playing
position for ~3 seconds after entering Game Mode, or recalibrate any time:
    horizon-ctl recalibrate        (also: on, off, toggle, status)

Desktop mode / per game: set a game's Steam launch options to
    $PREFIX/bin/horizon-launch %command%
EOF
