#!/usr/bin/env python3
# Reads the Steam Deck's motion sensors and writes data for the MangoHud
# motion-sickness overlay (horizon line + KineStop-style motion dots).
#
# Output line in /tmp/mangohud_custom:
#   HORIZON: <label> P:<pitch> R:<roll> LX:<lateral g> LF:<forward g> YAW:<deg>
#   P/R   - device tilt in degrees, relative to the calibrated position
#   LX/LF - vehicle acceleration in g, with gravity removed:
#           LX = sideways (+ = toward the right of the screen)
#           LF = forward  (+ = speeding up, - = braking)
#   YAW   - heading in degrees (0..360), turning left increases it
#   UX/UY/UZ - "up" direction for the virtual camera, relative to the
#           calibrated holding position (X right, Y up, Z toward you)
#
# How it works:
#   The gyroscope tracks how the Deck rotates, and the accelerometer
#   slowly corrects that estimate, giving a steady "which way is up"
#   that isn't thrown off by braking or cornering. Whatever the
#   accelerometer measures beyond gravity is the vehicle's own motion.
#
# The motion data is read straight from the Deck controller's HID device
# (/dev/hidraw*), because SDL can't open the built-in controller while
# Steam is running. No extra Python packages are needed.
import errno
import glob
import math
import os
import select
import signal
import struct
import time

# Stop cleanly on Ctrl+C or SIGTERM (sent by horizon-launch when the game
# exits). SIGINT is reset explicitly because programs started in the
# background by a shell script inherit "ignore SIGINT".
def _stop(signum, frame):
    raise KeyboardInterrupt

signal.signal(signal.SIGINT, _stop)
signal.signal(signal.SIGTERM, _stop)

VALVE_VID = 0x28DE
DECK_PID = 0x1205
DECK_STATE_REPORT = 9     # report type that carries the IMU data
IMU_OFFSET = 24           # accel X,Y,Z then gyro X,Y,Z as little-endian int16

ACCEL_PER_G = 16384.0                        # +/-2 g full scale
GYRO_TO_RAD = (2000.0 / 32768.0) * math.pi / 180.0   # +/-2000 deg/s full scale

# How quickly the accelerometer corrects the gyro's idea of "up", in
# seconds. Longer = vehicle acceleration disturbs the horizon less, but
# gyro drift is corrected more slowly.
GRAVITY_TIME_CONSTANT = 2.0

CALIBRATION_SECONDS = 3.0
UPDATE_HZ = 60

OUT_PATH = '/tmp/mangohud_custom'
TMP_PATH = '/tmp/mangohud_custom.tmp'


# ---- small vector helpers ----------------------------------------------

def add(a, b): return (a[0] + b[0], a[1] + b[1], a[2] + b[2])
def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def scale(a, s): return (a[0] * s, a[1] * s, a[2] * s)
def dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1],
            a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0])
def norm(a):
    length = math.sqrt(dot(a, a))
    return scale(a, 1.0 / length) if length > 1e-9 else a


# ---- device access -----------------------------------------------------

def find_deck_hidraw():
    """Return an open fd for the Deck hidraw node that streams IMU reports."""
    for node in sorted(glob.glob('/sys/class/hidraw/hidraw*')):
        try:
            with open(os.path.join(node, 'device', 'uevent')) as f:
                uevent = f.read()
        except OSError:
            continue
        if f"HID_ID=0003:{VALVE_VID:08X}:{DECK_PID:08X}" not in uevent:
            continue
        dev = '/dev/' + os.path.basename(node)
        try:
            fd = os.open(dev, os.O_RDONLY | os.O_NONBLOCK)
        except OSError as e:
            print(f"Can't open {dev}: {e}")
            continue
        # Several hidraw nodes belong to the Deck; keep the one that
        # actually sends state reports.
        deadline = time.time() + 1.0
        while time.time() < deadline:
            ready, _, _ = select.select([fd], [], [], 0.2)
            if ready:
                data = os.read(fd, 64)
                if len(data) >= IMU_OFFSET + 12 and data[2] == DECK_STATE_REPORT:
                    print(f"Using Steam Deck controller at {dev}")
                    return fd
        os.close(fd)
    return None


def read_samples(fd):
    """Drain all queued reports; return a list of (accel_g, gyro_rad_s).

    Axes are remapped to SDL's convention (X right, Y up the screen,
    Z out of the screen toward the player), same as the old SDL version
    of this script, so the pitch/roll math is unchanged.
    """
    samples = []
    while True:
        try:
            data = os.read(fd, 64)
        except OSError as e:
            if e.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
                break
            raise
        if not data:
            break
        if len(data) < IMU_OFFSET + 12 or data[2] != DECK_STATE_REPORT:
            continue
        ax, ay, az, gx, gy, gz = struct.unpack_from('<6h', data, IMU_OFFSET)
        accel = (ax / ACCEL_PER_G, az / ACCEL_PER_G, -ay / ACCEL_PER_G)
        gyro = (gx * GYRO_TO_RAD, gz * GYRO_TO_RAD, -gy * GYRO_TO_RAD)
        samples.append((accel, gyro))
    return samples


def pitch_roll(ax, ay, az):
    pitch = math.degrees(math.atan2(-ay, math.sqrt(ax*ax + az*az)))
    roll = -math.degrees(math.atan2(ax, az))
    return pitch, roll


# ---- main --------------------------------------------------------------

fd = find_deck_hidraw()
if fd is None:
    print("No Steam Deck controller found! (Is Steam running?)")
    exit(1)

try:
    print("Reading motion sensors and writing to MangoHUD format...")
    print(f"Calibrating for {CALIBRATION_SECONDS:.0f} seconds... "
          "Hold device still in a comfortable position!")

    # Average the sensors while the Deck is held still: this gives the
    # starting "up" direction and the gyro's resting offset (bias).
    read_samples(fd)  # discard anything queued before calibration
    accel_sum, gyro_sum, count = (0, 0, 0), (0, 0, 0), 0
    deadline = time.monotonic() + CALIBRATION_SECONDS
    while time.monotonic() < deadline:
        select.select([fd], [], [], 0.1)
        for accel, gyro in read_samples(fd):
            accel_sum = add(accel_sum, accel)
            gyro_sum = add(gyro_sum, gyro)
            count += 1

    if count:
        up = scale(accel_sum, 1.0 / count)
        gyro_bias = scale(gyro_sum, 1.0 / count)
    else:
        print("No sensor data during calibration; assuming defaults.")
        up = (0.0, 0.0, 1.0)
        gyro_bias = (0.0, 0.0, 0.0)

    calibration_pitch, calibration_roll = pitch_roll(*up)
    print(f"Calibrated! Pitch offset: {calibration_pitch:.1f}, "
          f"Roll offset: {calibration_roll:.1f}")

    # Rotation that turns the calibrated "up" into straight up the screen
    # (0, 1, 0). Applying it to every later "up" reading makes the holding
    # position at calibration count as perfectly level for the overlay's
    # virtual camera (Rodrigues' formula).
    def make_level_rotation(a):
        a = norm(a)
        b = (0.0, 1.0, 0.0)
        v = cross(a, b)
        c = dot(a, b)
        if c < -0.999:  # upside down: rotate 180 degrees about X
            return ((1, 0, 0), (0, -1, 0), (0, 0, -1))
        k = 1.0 / (1.0 + c)
        vx, vy, vz = v
        return ((1 - k * (vy * vy + vz * vz), k * vx * vy - vz, k * vx * vz + vy),
                (k * vx * vy + vz, 1 - k * (vx * vx + vz * vz), k * vy * vz - vx),
                (k * vx * vz - vy, k * vy * vz + vx, 1 - k * (vx * vx + vy * vy)))

    level_rotation = make_level_rotation(up)

    def apply(m, v):
        return (dot(m[0], v), dot(m[1], v), dot(m[2], v))

    # Heading (turning angle) in degrees, 0..360. Turning left increases it.
    yaw_deg = 0.0
    # Ignore tiny rotation rates so leftover gyro drift doesn't slowly
    # scroll the dots while sitting still.
    YAW_DEADBAND = math.radians(0.3)

    last_time = time.monotonic()
    while True:
        samples = read_samples(fd)
        now = time.monotonic()
        elapsed = now - last_time
        last_time = now

        if samples:
            dt = elapsed / len(samples)
            blend = min(1.0, dt / GRAVITY_TIME_CONSTANT)
            accel_avg = (0.0, 0.0, 0.0)
            for accel, gyro in samples:
                # Rotate our "up" estimate opposite to the Deck's rotation
                # (a fixed direction seen from a turning device)...
                omega = sub(gyro, gyro_bias)
                up = sub(up, scale(cross(omega, up), dt))
                # ...then nudge it gently toward what the accelerometer says.
                up = add(up, scale(sub(accel, up), blend))
                # Rotation around the vertical axis = turning.
                yaw_rate = dot(omega, norm(up))
                if abs(yaw_rate) > YAW_DEADBAND:
                    yaw_deg = (yaw_deg + math.degrees(yaw_rate * dt)) % 360.0
                accel_avg = add(accel_avg, accel)
            accel_avg = scale(accel_avg, 1.0 / len(samples))

            # Tilt for the horizon, from the steady "up" estimate.
            pitch, roll = pitch_roll(*up)
            rel_pitch = round(pitch - calibration_pitch, 1)
            # Wrap into -180..180 so crossing the +/-180 boundary doesn't
            # make the line spin all the way around.
            rel_roll = round((roll - calibration_roll + 180) % 360 - 180, 1)

            # Vehicle acceleration = measured acceleration minus gravity,
            # split into sideways and forward parts on the level plane.
            linear = sub(accel_avg, up)
            up_dir = norm(up)
            screen_right = (1.0, 0.0, 0.0)
            right = norm(sub(screen_right, scale(up_dir, dot(screen_right, up_dir))))
            forward = cross(up_dir, right)   # level direction "into" the screen
            lateral_g = round(dot(linear, right), 3)
            forward_g = round(dot(linear, forward), 3)

            if abs(rel_pitch) < 5:
                horizon = "==== LEVEL ===="
            elif rel_pitch > 0:
                horizon = "^^^^ UP ^^^^"
            else:
                horizon = "vvvv DOWN vvvv"

            # Write to a temp file, then atomically swap it in so MangoHud
            # never reads an empty or half-written file.
            # "Up" as seen by the Deck's virtual camera, relative to the
            # calibrated holding position (X right, Y up the screen, Z out
            # of the screen toward you). The overlay projects the horizon
            # and dots through this, together with the heading (YAW).
            ux, uy, uz = apply(level_rotation, norm(up))

            with open(TMP_PATH, 'w') as f:
                f.write(f"HORIZON: {horizon} P:{rel_pitch} R:{rel_roll} "
                        f"LX:{lateral_g} LF:{forward_g} YAW:{yaw_deg:.2f} "
                        f"UX:{ux:.4f} UY:{uy:.4f} UZ:{uz:.4f}")
            os.replace(TMP_PATH, OUT_PATH)

            print(f"Pitch: {rel_pitch:6.1f}  Roll: {rel_roll:6.1f}  "
                  f"Side: {lateral_g:+.2f}g  Fwd: {forward_g:+.2f}g  "
                  f"Heading: {yaw_deg:5.1f}  {horizon}   ",
                  end='\r')

        time.sleep(1 / UPDATE_HZ)
except KeyboardInterrupt:
    print()
finally:
    os.close(fd)
    # Remove the data file so the overlay doesn't stay frozen in place.
    try:
        os.remove(OUT_PATH)
    except FileNotFoundError:
        pass
