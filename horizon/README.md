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

Builds everything in a distrobox container called `mangobuild` (created on
first run) and installs it into your home folder, so SteamOS updates don't
remove it:

| What | Where |
|---|---|
| Always-on overlay app | `~/.local/bin/horizon-overlay` |
| Game Mode services | `~/.config/systemd/user/horizon-{gyro,overlay}.service` |
| Control command | `~/.local/bin/horizon-ctl` |
| MangoHud libraries (per-game mode) | `~/.local/lib/mangohud`, `~/.local/lib32/mangohud` |
| Vulkan layers | `~/.local/share/vulkan/implicit_layer.d/MangoHud.x86{,_64}.json` |
| Gyro script, demo | `~/.local/share/mangohud-horizon/` |
| Launcher (per-game mode) | `~/.local/bin/horizon-launch` |
| Config (kept if it exists) | `~/.config/MangoHud/horizon.conf` |

Run it again after changing the code. `horizon/install.sh --uninstall`
removes it again.

## Game Mode: on top of every game (recommended)

After installing, the overlay starts automatically with Game Mode and draws
on top of **every** game - no launch options, nothing injected into games
(so 32-bit, any graphics API and anti-cheat games all work). It's a
gamescope external overlay, like Steam's performance overlay, and gamescope
shows only one of those at a time: **keep Steam's performance overlay off.**

Hold the Deck in your playing position for ~3 seconds after Game Mode
starts; that's when "level" is calibrated.

### Quick Access menu (Decky plugin)

If [Decky Loader](https://github.com/SteamDeckHomebrew/decky-loader) is
installed, `install.sh` also installs a **Horizon** plugin (source in
`horizon/decky/`). Open the Quick Access menu (`...`) > Decky > Horizon for:

- an on/off switch (also controls whether it starts with Game Mode),
- **Recalibrate level**: hold the Deck the way you're playing and press it.

### From a terminal

```sh
horizon-ctl recalibrate   # treat the current position as level
horizon-ctl toggle        # on <-> off (also: on, off, status)
```

To use these from Game Mode, add `~/.local/bin/horizon-ctl` to Steam as a
non-Steam game (desktop mode: Steam > Games > Add a Non-Steam Game), once
with launch options `recalibrate` and once with `toggle`, and rename the
shortcuts e.g. "Horizon: recalibrate" / "Horizon: on-off".

Logs: `journalctl --user -u horizon-overlay -u horizon-gyro`.

## Per game (desktop mode, or without the services)

Set a game's Steam launch options:

```
/home/deck/.local/bin/horizon-launch %command%
```

Hold the Deck in your normal playing position for the first ~3 seconds
after launching; that's when "level" is calibrated. The gyro script's log is
`/tmp/horizon-gyro.log`. If the Game Mode overlay service is running, the
launcher just starts the game, so you never get two horizons.

This draws inside the game through MangoHud's Vulkan/OpenGL layer (its own
layer name, `VK_LAYER_MANGOHUD_HORIZON_*`, so the system MangoHud is
unaffected). Games that block injected layers (some anti-cheat) won't show
it.

## Tuning

All look-and-feel settings (colours, dot spacing and size, smoothing,
motion sensitivity, direction flips) are constants at the top of
`render_horizon_overlay()` in `src/horizon.cpp`, shared by the overlay app
and the per-game layer. Rerun `horizon/install.sh` after changing them.

## Demo without moving

```sh
export MANGOHUD_HORIZON_FILE=/tmp/horizon-demo-data
MANGOHUD_CONFIGFILE=~/.config/MangoHud/horizon.conf ~/.local/bin/mangohud vkcube &
python3 ~/.local/share/mangohud-horizon/drive_demo.py 1
```

`MANGOHUD_HORIZON_FILE` points the overlay at the demo's data so a game
using the real sensors isn't disturbed.
