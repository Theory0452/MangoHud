"""Decky backend for DeckLevel (the motion-sickness horizon overlay).

Runs the two parts of the overlay while Game Mode is up:
  bin/gyro_to_mangohud.py  reads the Deck's motion sensors and writes the
                           horizon data to /tmp/mangohud_custom
  bin/horizon-overlay      draws the horizon on top of every game as
                           gamescope's external overlay
Both ship inside the plugin folder, so nothing is installed elsewhere.

Also sets the colour and opacity in ~/.config/horizon-overlay/style.conf,
which the overlay re-reads live.
"""
import asyncio
import json
import os
import pwd
import signal

import decky

BIN_DIR = os.path.join(decky.DECKY_PLUGIN_DIR, "bin")
GYRO_SCRIPT = os.path.join(BIN_DIR, "gyro_to_mangohud.py")
OVERLAY_BIN = os.path.join(BIN_DIR, "horizon-overlay")
SETTINGS_FILE = os.path.join(decky.DECKY_PLUGIN_SETTINGS_DIR, "settings.json")
SUPERVISE_SECONDS = 2.0

# Systemd services from the developer setup (horizon/install.sh in the
# MangoHud fork). They'd run a second copy, so the plugin switches them off.
LEGACY_SERVICES = ["horizon-gyro.service", "horizon-overlay.service"]

# KineStop's look; must match HorizonStyle in src/horizon.cpp.
DEFAULT_STYLE = {"color": [0, 144, 165], "opacity": 77}


# ---- the Deck user ----------------------------------------------------

def _user():
    """(name, uid, gid, home) of the Deck user."""
    pw = pwd.getpwnam(decky.DECKY_USER)
    return pw.pw_name, pw.pw_uid, pw.pw_gid, decky.DECKY_USER_HOME


def _base_env():
    name, uid, _, home = _user()
    return {
        "HOME": home,
        "USER": name,
        "LOGNAME": name,
        "PATH": "/usr/local/bin:/usr/bin:/bin",
        "XDG_RUNTIME_DIR": f"/run/user/{uid}",
        "DBUS_SESSION_BUS_ADDRESS": f"unix:path=/run/user/{uid}/bus",
    }


def _as_user_kwargs():
    """Extra subprocess arguments so children run as the Deck user."""
    if os.geteuid() != 0:
        return {}
    _, uid, gid, _ = _user()
    return {"user": uid, "group": gid, "extra_groups": os.getgrouplist(decky.DECKY_USER, gid)}


# ---- Game Mode ----------------------------------------------------------

def _gamescope_running():
    """True while Game Mode's compositor is running."""
    for pid in os.listdir("/proc"):
        if not pid.isdigit():
            continue
        try:
            with open(f"/proc/{pid}/comm") as f:
                if f.read().strip() in ("gamescope", "gamescope-wl"):
                    return True
        except OSError:
            pass
    return False


def _gamescope_env():
    """DISPLAY etc. of gamescope's Xwayland, as written by the Game Mode
    session (the same file Steam's mangoapp uses). Only meaningful while
    gamescope is running - the file is left behind in desktop mode."""
    _, uid, _, _ = _user()
    env = {}
    try:
        with open(f"/run/user/{uid}/gamescope-environment") as f:
            for line in f:
                line = line.strip()
                if line.startswith("export "):
                    line = line[len("export "):]
                key, sep, value = line.partition("=")
                if sep and key and not key.startswith("#"):
                    env[key] = value.strip().strip('"').strip("'")
    except OSError:
        pass
    return env


# ---- settings ---------------------------------------------------------

def _load_settings():
    try:
        with open(SETTINGS_FILE) as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def _save_settings(settings):
    os.makedirs(os.path.dirname(SETTINGS_FILE), exist_ok=True)
    tmp = SETTINGS_FILE + ".tmp"
    with open(tmp, "w") as f:
        json.dump(settings, f)
    os.replace(tmp, SETTINGS_FILE)


def _style_path():
    return os.path.join(decky.DECKY_USER_HOME, ".config", "horizon-overlay", "style.conf")


def _read_style():
    style = {"color": list(DEFAULT_STYLE["color"]), "opacity": DEFAULT_STYLE["opacity"]}
    try:
        with open(_style_path()) as f:
            for line in f:
                key, _, value = line.partition("=")
                key, value = key.strip(), value.strip()
                if key == "color":
                    rgb = [max(0, min(255, int(v))) for v in value.split(",")]
                    if len(rgb) == 3:
                        style["color"] = rgb
                elif key == "opacity":
                    style["opacity"] = max(0, min(100, int(value)))
    except (OSError, ValueError):
        pass
    return style


def _write_style(style):
    """Write style.conf atomically, owned by the Deck user."""
    path = _style_path()
    _, uid, gid, _ = _user()
    folder = os.path.dirname(path)
    for d in (os.path.dirname(folder), folder):
        if not os.path.isdir(d):
            os.makedirs(d, exist_ok=True)
            if os.geteuid() == 0:
                os.chown(d, uid, gid)
    r, g, b = style["color"]
    tmp = path + ".tmp"
    with open(tmp, "w") as f:
        f.write("# DeckLevel look, set from the Decky plugin.\n")
        f.write(f"color={r},{g},{b}\n")
        f.write(f"opacity={style['opacity']}\n")
    if os.geteuid() == 0:
        os.chown(tmp, uid, gid)
    os.replace(tmp, path)


# ---- the two processes --------------------------------------------------

class Child:
    """One supervised process (started/stopped by the plugin)."""

    def __init__(self, name, argv, needs_display):
        self.name = name
        self.argv = argv
        self.needs_display = needs_display
        self.proc = None
        self.log = None

    @property
    def running(self):
        return self.proc is not None and self.proc.returncode is None

    async def start(self):
        if self.running:
            return
        env = _base_env()
        if self.needs_display:
            env.update(_gamescope_env())
            # Must talk to gamescope's Xwayland, never a Wayland session.
            env.pop("WAYLAND_DISPLAY", None)
            if "DISPLAY" not in env:
                decky.logger.warning(f"{self.name}: no gamescope DISPLAY yet")
                return
        log_path = os.path.join(decky.DECKY_PLUGIN_LOG_DIR, f"{self.name}.log")
        self._close_log()
        self.log = open(log_path, "ab", buffering=0)
        try:
            self.proc = await asyncio.create_subprocess_exec(
                *self.argv, env=env,
                stdin=asyncio.subprocess.DEVNULL, stdout=self.log, stderr=self.log,
                start_new_session=True, **_as_user_kwargs())
            decky.logger.info(f"started {self.name} (pid {self.proc.pid})")
        except OSError as e:
            decky.logger.error(f"could not start {self.name}: {e}")
            self.proc = None

    async def stop(self):
        if self.running:
            self.proc.send_signal(signal.SIGTERM)
            try:
                await asyncio.wait_for(self.proc.wait(), 3)
            except asyncio.TimeoutError:
                self.proc.kill()
                await self.proc.wait()
            decky.logger.info(f"stopped {self.name}")
        self.proc = None
        self._close_log()

    def _close_log(self):
        if self.log:
            self.log.close()
            self.log = None


class Plugin:
    async def _main(self):
        self.settings = _load_settings()
        self.settings.setdefault("enabled", True)
        self.gyro = Child("gyro", ["/usr/bin/python3", "-u", GYRO_SCRIPT], needs_display=False)
        self.overlay = Child("overlay", [OVERLAY_BIN], needs_display=True)
        self.lock = asyncio.Lock()
        await self._disable_legacy_services()
        self.task = asyncio.get_event_loop().create_task(self._supervise())
        decky.logger.info("DeckLevel plugin loaded")

    async def _unload(self):
        self.task.cancel()
        async with self.lock:
            await self.overlay.stop()
            await self.gyro.stop()
        decky.logger.info("DeckLevel plugin unloaded")

    async def _uninstall(self):
        pass

    # -- supervision --

    async def _supervise(self):
        while True:
            try:
                async with self.lock:
                    await self._sync()
            except asyncio.CancelledError:
                raise
            except Exception as e:  # keep supervising whatever happens
                decky.logger.error(f"supervisor: {e}")
            await asyncio.sleep(SUPERVISE_SECONDS)

    async def _sync(self):
        """Start or stop the processes to match the switch and Game Mode."""
        if self.settings["enabled"] and _gamescope_running():
            for child in (self.gyro, self.overlay):
                if not child.running:
                    if child.proc is not None:
                        decky.logger.warning(
                            f"{child.name} exited with code {child.proc.returncode}; restarting")
                    await child.start()
        else:
            await self.overlay.stop()
            await self.gyro.stop()

    async def _disable_legacy_services(self):
        """Switch off the developer-setup services so they don't run a
        second copy alongside the plugin."""
        _, uid, _, _ = _user()
        if not any(os.path.exists(os.path.join(decky.DECKY_USER_HOME, ".config/systemd/user", s))
                   for s in LEGACY_SERVICES):
            return
        cmd = ["systemctl", "--user", "disable", "--now", *LEGACY_SERVICES]
        if os.geteuid() != uid:
            cmd = ["runuser", "-u", decky.DECKY_USER, "--", *cmd]
        proc = await asyncio.create_subprocess_exec(
            *cmd, env={**os.environ, **_base_env()},
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT)
        out, _ = await proc.communicate()
        decky.logger.info(f"disabled legacy horizon services: {out.decode(errors='replace').strip()}")

    # -- called from the panel --

    async def get_status(self):
        """{installed, running, enabled, game_mode}"""
        installed = os.path.isfile(GYRO_SCRIPT) and os.access(OVERLAY_BIN, os.X_OK)
        return {
            "installed": installed,
            "enabled": bool(self.settings["enabled"]),
            "running": self.gyro.running and self.overlay.running,
            "game_mode": _gamescope_running(),
        }

    async def set_enabled(self, enabled: bool):
        """Turn the overlay on/off now and for future Game Mode sessions."""
        self.settings["enabled"] = bool(enabled)
        _save_settings(self.settings)
        async with self.lock:
            await self._sync()
        return await self.get_status()

    async def recalibrate(self):
        """Restart the gyro reader; it treats the next 3 seconds as level."""
        async with self.lock:
            if not self.gyro.running:
                return False
            await self.gyro.stop()
            await self.gyro.start()
            return self.gyro.running

    async def get_style(self):
        """{color: [r, g, b], opacity: 0-100}"""
        return _read_style()

    async def set_style(self, color, opacity):
        """Save a new colour and/or opacity; the overlay picks it up live."""
        style = _read_style()
        if color is not None:
            style["color"] = [max(0, min(255, int(c))) for c in color][:3]
        if opacity is not None:
            style["opacity"] = max(0, min(100, int(opacity)))
        try:
            _write_style(style)
        except OSError as e:
            decky.logger.error(f"set_style failed: {e}")
        return _read_style()
