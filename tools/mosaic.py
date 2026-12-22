#!/usr/bin/env python3
"""Desktop helper: index a folder of photos, make a mosaic, render it. Needs numpy and Pillow.
  mosaic.py index PHOTO_DIR WORK_DIR
  mosaic.py run WORK_DIR TARGET_IMAGE OUT.jpg [key=value ...]"""
import json, math, os, struct, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
import numpy as np
from PIL import Image, ImageDraw, ImageOps

CLI = os.environ.get("MOSAIC_CLI", os.path.join(os.path.dirname(os.path.abspath(__file__)), "build/mosaic_cli"))

def argb(im):
    a = np.asarray(im.convert("RGB"), dtype=np.uint32)
    return ((255 << 24) | a[..., 0] << 16 | a[..., 1] << 8 | a[..., 2]).astype("<u4").tobytes()

def load(path, size):
    im = Image.open(path); im.draft("RGB", (size, size))
    im = ImageOps.exif_transpose(im).convert("RGB"); im.thumbnail((size, size)); return im

def index(folder, work):
    os.makedirs(work, exist_ok=True)
    files = sorted(os.path.join(folder, f) for f in os.listdir(folder) if f.lower().endswith((".jpg", ".jpeg", ".png")))
    json.dump(files, open(work + "/files.json", "w"))
    def rec(i):
        im = load(files[i], 256); return struct.pack("<qii", i, *im.size) + argb(im)
    with open(work + "/raw.bin", "wb") as f, ThreadPoolExecutor(4) as ex:
        for r in ex.map(rec, range(len(files))): f.write(r)
    if os.path.exists(work + "/store.bin"): os.remove(work + "/store.bin")
    subprocess.run([CLI, "index", work + "/store.bin", work + "/raw.bin"], check=True); os.remove(work + "/raw.bin")

def draw(canvas, tile, cand, files, W, size=700):
    """Same maths as the app's renderer."""
    im = load(files[cand["id"]], size); pw, ph = im.size
    tw, th = tile["w"] * W, tile["h"] * W
    k = cand["s"] * pw / tw  # photo pixels per output pixel
    c, s, m = math.cos(cand["t"]), math.sin(cand["t"]), -1 if cand["m"] else 1
    ca, sa = math.cos(tile["a"]), math.sin(tile["a"])
    pts = tile["poly"]
    if pts: poly = [(x * W, y * W) for x, y in zip(pts[::2], pts[1::2])]
    else: poly = [(tile["cx"] * W + ca * x - sa * y, tile["cy"] * W + sa * x + ca * y)
                  for x, y in [(-tw/2, -th/2), (tw/2, -th/2), (tw/2, th/2), (-tw/2, th/2)]]
    x0, y0 = max(0, int(min(p[0] for p in poly))), max(0, int(min(p[1] for p in poly)))
    x1 = min(canvas.width, math.ceil(max(p[0] for p in poly))); y1 = min(canvas.height, math.ceil(max(p[1] for p in poly)))
    if x1 <= x0 or y1 <= y0: return
    # output -> tile local (inverse tile rotation) -> mirror -> photo rotation
    A = np.array([[c, -s], [s, c]]) @ np.diag([m, 1]) @ np.array([[ca, sa], [-sa, ca]]) * k
    off = A @ np.array([x0 - tile["cx"] * W, y0 - tile["cy"] * W]) + [cand["x"] * pw, cand["y"] * ph]
    out = im.transform((x1 - x0, y1 - y0), Image.AFFINE, (*A[0], off[0], *A[1], off[1]), Image.BICUBIC)
    a = np.asarray(out, dtype=np.float32); y = a @ np.array([.299, .587, .114], np.float32)
    # position in the tile from -1 to 1
    px, py = np.meshgrid(np.arange(x0, x1) + .5 - tile["cx"] * W, np.arange(y0, y1) + .5 - tile["cy"] * W)
    u, v = (ca * px + sa * py) * 2 / tw, (ca * py - sa * px) * 2 / th
    sl = cand.get("sl", [0] * 6)
    add = (cand["g"] - 1) * (y - cand["my"]) + cand["dy"] + sl[0] * u + sl[1] * v
    cb, cr = cand["db"] + sl[2] * u + sl[3] * v, cand["dr"] + sl[4] * u + sl[5] * v
    a = a + np.stack([add + 1.402 * cr, add - .344136 * cb - .714136 * cr, add + 1.772 * cb], -1)
    mask = Image.new("L", (4 * (x1 - x0), 4 * (y1 - y0)))
    ImageDraw.Draw(mask).polygon([((px - x0) * 4, (py - y0) * 4) for px, py in poly], fill=255)
    canvas.paste(Image.fromarray(a.clip(0, 255).astype(np.uint8)), (x0, y0), mask.resize((x1 - x0, y1 - y0), Image.BOX))

def run(work, target, out, *opts):
    im = load(target, 1024); raw = out + ".raw"
    open(raw, "wb").write(struct.pack("<ii", *im.size) + argb(im))
    subprocess.run([CLI, "run", work + "/store.bin", raw, out + ".json", *opts], check=True); os.remove(raw)
    res = json.load(open(out + ".json")); files = json.load(open(work + "/files.json"))
    W = int(os.environ.get("WIDTH", "1600")); canvas = Image.new("RGB", (W, round(W / res["aspect"])))
    for t in res["tiles"]: draw(canvas, t, t["cands"][0], files, W)
    canvas.save(out, quality=92)

if __name__ == "__main__":
    {"index": index, "run": run}[sys.argv[1]](*sys.argv[2:])
