"""Decky backend for the Horizon overlay.

Switches the horizon-gyro / horizon-overlay systemd *user* services (installed
by horizon/install.sh) on and off, and recalibrates "level" by restarting the
gyro reader (it calibrates during its first 3 seconds).
"""
import asyncio
import os
import pwd

import decky

SERVICES = ["horizon-gyro.service", "horizon-overlay.service"]


def _user_env():
    """Environment for talking to the Deck user's systemd instance."""
    user = decky.DECKY_USER
    uid = pwd.getpwnam(user).pw_uid
    env = dict(os.environ)
    env["XDG_RUNTIME_DIR"] = f"/run/user/{uid}"
    env["DBUS_SESSION_BUS_ADDRESS"] = f"unix:path=/run/user/{uid}/bus"
    env["HOME"] = decky.DECKY_USER_HOME
    return user, uid, env


async def _systemctl(*args):
    """Run `systemctl --user ...` as the Deck user; returns (code, output)."""
    user, uid, env = _user_env()
    cmd = ["systemctl", "--user", *args]
    if os.geteuid() != uid:
        # Decky can run plugins as root; drop to the user for their systemd.
        cmd = ["runuser", "-u", user, "--", *cmd]
    proc = await asyncio.create_subprocess_exec(
        *cmd, env=env,
        stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT)
    out, _ = await proc.communicate()
    return proc.returncode, out.decode(errors="replace").strip()


class Plugin:
    async def get_status(self):
        """{installed, running, enabled} for the overlay services."""
        code, out = await _systemctl("show", "-p", "LoadState,ActiveState,UnitFileState",
                                     *SERVICES)
        # `systemctl show` prints one block per unit, separated by blank lines.
        units = []
        for block in out.split("\n\n"):
            props = dict(line.split("=", 1) for line in block.splitlines() if "=" in line)
            units.append(props)
        installed = len(units) == len(SERVICES) and all(
            u.get("LoadState") == "loaded" for u in units)
        running = installed and all(u.get("ActiveState") == "active" for u in units)
        enabled = installed and all(u.get("UnitFileState") == "enabled" for u in units)
        return {"installed": installed, "running": running, "enabled": enabled}

    async def set_enabled(self, enabled: bool):
        """Turn the overlay on/off now and for future Game Mode sessions."""
        if enabled:
            await _systemctl("enable", *SERVICES)
            code, out = await _systemctl("start", *SERVICES)
        else:
            await _systemctl("disable", *SERVICES)
            code, out = await _systemctl("stop", *SERVICES)
        if code != 0:
            decky.logger.error(f"set_enabled({enabled}) failed: {out}")
        return await self.get_status()

    async def recalibrate(self):
        """Restart the gyro reader; it treats the next 3 seconds as level."""
        code, out = await _systemctl("restart", "horizon-gyro.service")
        if code != 0:
            decky.logger.error(f"recalibrate failed: {out}")
        return code == 0

    async def _main(self):
        decky.logger.info("Horizon overlay plugin loaded")

    async def _unload(self):
        pass
