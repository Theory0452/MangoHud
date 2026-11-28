# Horizon overlay (car-sickness aid)

A KineStop-style motion-sickness aid drawn on top of games by this
MangoHud fork: a teal "water" tint below an artificial horizon plus a
grid of dots, moved by the Steam Deck's motion sensors as if the screen
were a window onto a fixed scene.

- **Roll** rotates the picture, **pitch** moves it up/down, **turning**
  slides it sideways.
- **Speeding up / braking** shifts the picture and makes the dots swell.

## Install

```sh
horizon/install.sh
```

Builds MangoHud (64-bit and 32-bit) in a distrobox container called
`mangobuild` (created on first run) and installs everything into your home
folder, so SteamOS updates don't remove it:

| What | Where |
|---|---|
| MangoHud libraries | `~/.local/lib/mangohud`, `~/.local/lib32/mangohud` |
| Vulkan layers | `~/.local/share/vulkan/implicit_layer.d/MangoHud.x86{,_64}.json` |
| Gyro script, demo | `~/.local/share/mangohud-horizon/` |
| Launcher | `~/.local/bin/horizon-launch` |
| Config (kept if it exists) | `~/.config/MangoHud/horizon.conf` |

Run it again after changing the code. `horizon/install.sh --uninstall`
removes it again.

## Use

Set a game's Steam launch options (works in Game Mode and desktop mode):

```
/home/deck/.local/bin/horizon-launch %command%
```

Hold the Deck in your normal playing position for the first ~3 seconds
after launching; that's when "level" is calibrated. The gyro script's log is
`/tmp/horizon-gyro.log`.

The overlay uses its own layer name (`VK_LAYER_MANGOHUD_HORIZON_*`), so the
system MangoHud and Steam's performance overlay are unaffected. Games that
block injected layers (some anti-cheat) won't show it.

## Tuning

All look-and-feel settings (colours, dot spacing and size, smoothing,
motion sensitivity, direction flips) are constants at the top of the
"Gyroscope Horizon Overlay" block in `src/overlay.cpp`.

## Demo without moving

```sh
export MANGOHUD_HORIZON_FILE=/tmp/horizon-demo-data
MANGOHUD_CONFIGFILE=~/.config/MangoHud/horizon.conf ~/.local/bin/mangohud vkcube &
python3 ~/.local/share/mangohud-horizon/drive_demo.py 1
```

`MANGOHUD_HORIZON_FILE` points the overlay at the demo's data so a game
using the real sensors isn't disturbed.
