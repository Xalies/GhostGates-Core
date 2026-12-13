"""Decode drone telemetry from an strace capture of dji_glasses (strace -tt -xx -s 400 -e trace=recvfrom).

  03/43 flight controller "OSD general" (~10 Hz): lon, lat (double, radians), height (int16, 0.1 m),
        vgx/vgy/vgz (int16, 0.1 m/s), pitch/roll/yaw (int16, 0.1 deg)  [layout as in dji-firmware-tools]
  04/05 gimbal push (~10 Hz): quaternion w,x,y,z as 4 floats at payload offset 24 (seen on the Avata 2)

Position is printed as metres from the first fix only, never as coordinates.
Usage: python telemetry_decode.py st.txt
"""
import math
import struct
import sys

from bus_tally import frames


def ts(t):
    h, m, s = t.split(":")
    return int(h) * 3600 + int(m) * 60 + float(s)


def quat_euler(w, x, y, z):
    roll = math.degrees(math.atan2(2 * (w * x + y * z), 1 - 2 * (x * x + y * y)))
    pitch = math.degrees(math.asin(max(-1, min(1, 2 * (w * y - z * x)))))
    yaw = math.degrees(math.atan2(2 * (w * z + x * y), 1 - 2 * (y * y + z * z)))
    return roll, pitch, yaw


t0 = origin = None
last = {}
for t, b in frames(sys.argv[1]):
    cid, cset, n = struct.unpack_from("<HHI", b, 16)
    p = b[24:24 + n]
    tt = ts(t)
    t0 = t0 if t0 is not None else tt
    key = (cset, cid)
    if key not in ((3, 0x43), (4, 5)):
        continue
    dt = (tt - last[key]) * 1000 if key in last else 0
    last[key] = tt
    if key == (3, 0x43) and len(p) >= 30:
        lon, lat = struct.unpack_from("<dd", p, 0)
        h, vx, vy, vz, pit, rol, yaw = struct.unpack_from("<7h", p, 16)
        if origin is None:
            origin = (lat, lon)
        north = (lat - origin[0]) * 6371000
        east = (lon - origin[1]) * 6371000 * math.cos(origin[0])
        print(f"{tt - t0:7.3f} +{dt:4.0f}ms FC   N {north:6.2f} E {east:6.2f} m  h {h / 10:5.1f} m  "
              f"v {vx / 10:5.1f} {vy / 10:5.1f} {vz / 10:5.1f}  pitch {pit / 10:6.1f} roll {rol / 10:6.1f} yaw {yaw / 10:6.1f}")
    elif key == (4, 5) and len(p) >= 40:
        w, x, y, z = struct.unpack_from("<4f", p, 24)
        r, pi, ya = quat_euler(w, x, y, z)
        print(f"{tt - t0:7.3f} +{dt:4.0f}ms GIM  |q| {math.sqrt(w*w+x*x+y*y+z*z):.3f}  roll {r:6.1f} pitch {pi:6.1f} yaw {ya:6.1f}")
