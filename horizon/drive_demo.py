#!/usr/bin/env python3
# Simulated car drive for demoing the MangoHud motion overlay.
# Writes the same data format as gyro_to_mangohud.py, but scripted.
import math
import os
import signal
import sys
import time

OUT = os.environ.get('MANGOHUD_HORIZON_FILE', '/tmp/mangohud_custom')
TMP = OUT + '.tmp'

# (label, seconds, forward_g, turn_rate_deg_per_s (+ = left), roll_deg)
PHASES = [
    ("Parked",              3.0,  0.00,   0.0,  0.0),
    ("Speeding up",         4.0,  0.30,   0.0,  0.0),
    ("Cruising",            2.0,  0.00,   0.0,  0.0),
    ("Turning left",        4.0,  0.00,  22.0, -6.0),
    ("Cruising",            2.0,  0.00,   0.0,  0.0),
    ("Turning right",       4.0,  0.00, -22.0,  6.0),
    ("Cruising",            2.0,  0.00,   0.0,  0.0),
    ("Braking",             3.0, -0.40,   0.0,  0.0),
    ("Stopped",             2.0,  0.00,   0.0,  0.0),
]
LOOPS = int(sys.argv[1]) if len(sys.argv) > 1 else 2
RAMP = 0.6  # seconds to ease into each phase


def stop(*_):
    raise KeyboardInterrupt


signal.signal(signal.SIGTERM, stop)
signal.signal(signal.SIGINT, stop)

try:
    fwd = turn = roll = 0.0
    yaw = 0.0
    last = time.monotonic()
    for loop in range(LOOPS):
        for label, secs, t_fwd, t_turn, t_roll in PHASES:
            print(f"[{loop + 1}/{LOOPS}] {label}", flush=True)
            start = time.monotonic()
            s_fwd, s_turn, s_roll = fwd, turn, roll
            while (t := time.monotonic() - start) < secs:
                k = min(1.0, t / RAMP)
                k = k * k * (3 - 2 * k)  # smoothstep
                fwd = s_fwd + (t_fwd - s_fwd) * k
                turn = s_turn + (t_turn - s_turn) * k
                roll = s_roll + (t_roll - s_roll) * k
                now = time.monotonic()
                yaw = (yaw + turn * (now - last)) % 360.0
                last = now
                # Sideways push during a turn (left turn pushes you right).
                lat = -turn / 22.0 * 0.35
                # A little road bumpiness so it doesn't look frozen.
                moving = label not in ("Parked", "Stopped")
                bump = 0.6 * math.sin(now * 7.0) if moving else 0.0
                with open(TMP, 'w') as f:
                    f.write(f"HORIZON: demo P:{bump:.2f} R:{roll:.2f} "
                            f"LX:{lat:.3f} LF:{fwd:.3f} YAW:{yaw:.2f}")
                os.replace(TMP, OUT)
                time.sleep(1 / 60)
except KeyboardInterrupt:
    pass
finally:
    try:
        os.remove(OUT)
    except FileNotFoundError:
        pass
