# DeckLevel

A motion-sickness horizon for the Steam Deck, drawn on top of every game in
Game Mode. It's for playing as a passenger in a car: a horizon with shaded
"water" below it and a grid of dots that follow the Deck's motion sensors, so
what you see matches the motion you feel.

- Tilting the Deck rotates and moves the horizon, turning slides it sideways.
- Speeding up and braking shift the scene and make the dots swell.
- Works with every game. Nothing is injected into games, and no launch
  options are needed.

## Install

DeckLevel isn't on the Decky Plugin Store, so it's installed from a URL:

1. Install [Decky Loader](https://decky.xyz) if you haven't already.
2. In Game Mode, open Quick Access (`...`) → Decky → the gear icon (Decky
   settings) → General, and turn on **Developer mode**.
3. Go to the new **Developer** page in Decky's settings. Under
   **Install plugin from URL**, enter the link to `DeckLevel.zip` from this
   project's latest release, then select **Install** and confirm.
4. DeckLevel now appears in Quick Access → Decky.

## Use

- **Car-sickness horizon:** turns the overlay on or off. It stays on (or off)
  across restarts and only runs in Game Mode.
- **Recalibrate level:** hold the Deck the way you're playing, press it and
  keep still for 3 seconds. That position then counts as level. The same
  happens automatically each time the overlay starts.
- **Look:** pick one of 8 colours and set the opacity. Changes show up straight
  away.

## Good to know

- Keep Steam's performance overlay off. Gamescope only shows one of the two
  at a time.
- Docked to a monitor whose resolution is higher than Steam's (for example
  Steam at 1080p on a 1440p screen), the horizon only covers the top-left part
  of the screen. It fills the whole screen in handheld mode.
- Steam switches the Deck's motion sensors off during most games. DeckLevel
  switches them back on, using the same request games with gyro controls use.

## Uninstall

Quick Access → Decky → gear icon → Plugins → the menu next to DeckLevel →
Uninstall. Your colour settings stay in `~/.config/horizon-overlay/`; delete
that folder too if you want them gone.

## How it works

The plugin runs two programs while Game Mode is up, both inside the plugin
folder:

- `bin/gyro_to_mangohud.py` reads the Deck's motion sensors and writes the
  horizon data to `/tmp/mangohud_custom`.
- `bin/horizon-overlay` draws the horizon as gamescope's external overlay
  (the slot Steam's performance overlay uses).

Logs: `~/homebrew/logs/DeckLevel/`.

Source: the `gyro-horizon-overlay` branch of
[theory0452/MangoHud](https://github.com/theory0452/MangoHud) (drawing code
in `src/horizon.cpp`, plugin in `horizon/decky/`). Build the zip with
`horizon/decky/build-release.sh`.

## License

MIT, see [LICENSE](LICENSE). Includes code from MangoHud and Dear ImGui (both
MIT).
