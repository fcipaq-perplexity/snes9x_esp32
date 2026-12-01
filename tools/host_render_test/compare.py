import sys, struct, numpy as np
from PIL import Image

def read(path, new):
    frames = []
    with open(path, 'rb') as f:
        while True:
            hdr = f.read(8)
            if len(hdr) < 8: break
            h, mode = struct.unpack('<ii', hdr)
            vis = np.frombuffer(f.read(h * 240 * 2), dtype='<u2').reshape(h, 240)
            full = np.frombuffer(f.read(240 * 240 * 2), dtype='<u2').reshape(240, 240) if new else None
            frames.append((h, mode, vis, full))
    return frames

def rgb(a):
    a = a.astype(np.uint32)
    return np.stack([((a >> 11) & 31) * 255 // 31, ((a >> 5) & 63) * 255 // 63, (a & 31) * 255 // 31], -1).astype(np.uint8)

ref = read(sys.argv[1], False); new = read(sys.argv[2], True); name = sys.argv[3]; outdir = sys.argv[4]
bad = []; unwritten = 0; border_bad = 0; hires = 0
for i, ((h1, m1, v1, _), (h2, m2, v2, full)) in enumerate(zip(ref, new)):
    if m2 in (5, 6): hires += 1
    top = (240 - h2) // 2 if h2 < 239 else 0
    border = np.concatenate([full[:top].ravel(), full[top + h2:].ravel()])
    if np.any(border != 0): border_bad += 1
    if np.any(v2 == 0x5555): unwritten += 1
    if h1 != h2 or not np.array_equal(v1, v2):
        diff = int(np.sum(v1 != v2)) if h1 == h2 else -1
        bad.append((i, m2, diff))
print(f"{name:45s} frames {len(new):4d}  mismatch {len(bad):4d}  hires {hires:4d}  unwritten {unwritten}  border {border_bad}"
      + (f"  first: {bad[:4]}" if bad else ""))
# contact sheet: a few frames, ref (cropped) | new (full 240x240)
idx = sorted(set([len(new) // 4, len(new) // 2, len(new) - 1] + [b[0] for b in bad[:2]]))
tiles = []
for i in idx:
    h1, _, v1, _ = ref[i]; _, _, _, full = new[i]
    r = np.zeros((240, 240), np.uint16); top = (240 - h1) // 2 if h1 < 239 else 0
    if h1 <= 240: r[top:top + h1] = v1
    tiles.append(np.concatenate([rgb(r), np.full((240, 4, 3), 255, np.uint8), rgb(full)], 1))
    tiles.append(np.full((4, 484, 3), 255, np.uint8))
Image.fromarray(np.concatenate(tiles, 0)).save(f"{outdir}/{name}.png")
