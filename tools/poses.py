"""poses.py <F1 folder or frames.txt> [last n frames]: per model piece (the object's key in the O lines), how many of
its copies moved (M) and how many stood still (.) in each game frame: one row per key that does both, the newest
frames to the right. A creature whose pose is not renewed in a frame shows as its pieces standing still together."""
import sys, os, re
path = sys.argv[1]
if os.path.isdir(path):
    path = os.path.join(path, 'frames.txt')
last = int(sys.argv[2]) if len(sys.argv) > 2 else 60
frames = []
cur = None
for line in open(path, errors='replace'):
    if line.startswith('F frame'):
        cur = {'n': int(line.split()[2]), 'keys': {}}
        frames.append(cur)
    elif line.startswith('O ') and cur is not None:
        p = line.split()
        key, how = p[2], p[4]
        if 'a' in how:
            continue  # goes with the camera: the player's own
        m, s = cur['keys'].get(key, (0, 0))
        if how[0] == 's':
            s += 1
        else:
            m += 1
        cur['keys'][key] = (m, s)
frames = frames[-last:]
keys = {}
for f in frames:
    for k, (m, s) in f['keys'].items():
        a = keys.setdefault(k, [0, 0])
        a[0] += m
        a[1] += s
mixed = [k for k, (m, s) in keys.items() if m > len(frames) * 0.3 and s > 0]
print(f"{len(frames)} frames ({frames[0]['n']}..{frames[-1]['n']}); {len(mixed)} keys that both move and stand still")
rows = {}
for k in mixed:
    row = ''
    for f in frames:
        m, s = f['keys'].get(k, (0, 0))
        row += ' ' if m + s == 0 else (str(m) if s == 0 else '.' if m == 0 else chr(ord('a') + min(m, 25)))
    rows.setdefault(row, []).append(k)
print("digit = so many copies, all moved; letter = b: 1 moved, c: 2 moved ... with others still; . = all still; blank = not drawn")
for row, ks in sorted(rows.items(), key=lambda r: -len(r[1]))[:14]:
    print(f"{len(ks):3d} keys  {row}")
