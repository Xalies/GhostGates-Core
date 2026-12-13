"""Tally DJI internal bus messages from an strace capture of dji_glasses (recvfrom with -xx).

Header (24 B, LE): magic 0xdead1221 | u8[4] dst (?) | u8[4] src (?) | u32 seq | u16 cmd_id | u16 cmd_set | u32 len
Usage: python bus_tally.py st.txt [seconds]
"""
import collections
import re
import struct
import sys

BS = chr(92)
PAT = re.compile(r'recvfrom\(\d+, "((?:' + BS + BS + r'x[0-9a-f]{2})+)"')


def frames(path):
    for line in open(path, encoding="latin-1"):
        m = PAT.search(line)
        if not m:
            continue
        b = bytes.fromhex(m.group(1).replace(BS + "x", ""))
        if len(b) >= 24 and b[:4] == b"\x21\x12\xad\xde":
            head = line.split()[:2]  # "[pid] [HH:MM:SS.us]" depending on -f / -tt
            yield next((w for w in head if ":" in w), head[0]), b


if __name__ == "__main__":
    secs = float(sys.argv[2]) if len(sys.argv) > 2 else 5.0
    tally = {}
    for _, b in frames(sys.argv[1]):
        cid, cset, n = struct.unpack_from("<HHI", b, 16)
        k = (b[8:12].hex(), b[4:8].hex(), cset, cid)
        e = tally.setdefault(k, [0, n, b[24:24 + 48].hex()])
        e[0] += 1
    for (s, a, cset, cid), (c, n, sample) in sorted(tally.items(), key=lambda kv: -kv[1][0]):
        print(f"src {s} dst {a} set {cset:02x} id {cid:02x}  len {n:4d}  {c / secs:6.1f}/s  {sample}")
