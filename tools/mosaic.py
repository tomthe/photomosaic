#!/usr/bin/env python3
"""Desktop helper: index a folder of photos, make a mosaic, render it. Needs numpy and Pillow.
  mosaic.py index PHOTO_DIR WORK_DIR
  mosaic.py objects WORK_DIR                                     cuts things out of the photos, only for style=5
  mosaic.py run WORK_DIR TARGET_IMAGE OUT.jpg [key=value ...]    tiles=150, style=4, tilt=10 .., see mosaic_cli.cpp"""
import json, math, os, struct, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
import numpy as np
from PIL import Image, ImageDraw, ImageOps

HERE = os.path.dirname(os.path.abspath(__file__))
CLI = os.environ.get("MOSAIC_CLI", HERE + "/build/mosaic_cli")
MODEL = HERE + "/../app/src/main/assets/objects.bin"

def argb(im):
    a = np.asarray(im.convert("RGB"), dtype=np.uint32)
    return ((255 << 24) | a[..., 0] << 16 | a[..., 1] << 8 | a[..., 2]).astype("<u4").tobytes()

def load(path, size):
    im = Image.open(path); im.draft("RGB", (size, size))
    im = ImageOps.exif_transpose(im).convert("RGB"); im.thumbnail((size, size)); return im

def records(files, size):
    """The photos in the format mosaic_cli reads, never more than a few at a time."""
    def one(i):
        im = load(files[i], size); return struct.pack("<qii", i, *im.size) + argb(im)
    with ThreadPoolExecutor(4) as ex:
        for k in range(0, len(files), 16): yield from ex.map(one, range(k, min(k + 16, len(files))))

def index(folder, work):
    os.makedirs(work, exist_ok=True)
    files = sorted(os.path.join(folder, f) for f in os.listdir(folder) if f.lower().endswith((".jpg", ".jpeg", ".png")))
    json.dump(files, open(work + "/files.json", "w"))
    if os.path.exists(work + "/store.bin"): os.remove(work + "/store.bin")
    feed(["index", work + "/store.bin", "/dev/stdin"], files, 256)
    subprocess.run([CLI, "areas", work + "/store.bin", work + "/store.bin.areas"], check=True)

def objects(work):
    files = json.load(open(work + "/files.json"))
    feed(["objects", work + "/store.bin", work + "/store.bin.objects", "/dev/stdin", MODEL], files, 640)

def feed(command, files, size):
    p = subprocess.Popen([CLI, *command], stdin=subprocess.PIPE)
    for r in records(files, size): p.stdin.write(r)
    p.stdin.close()
    if p.wait(): sys.exit(p.returncode)

def draw(canvas, tile, cand, files, W, size=700):
    """Same maths as the app's renderer."""
    im = load(files[cand["id"]], size); pw, ph = im.size
    tw, th = tile["w"] * W, tile["h"] * W
    k = cand["s"] * pw / tw  # photo pixels per output pixel
    c, s, m = math.cos(cand["t"]), math.sin(cand["t"]), -1 if cand["m"] else 1
    ca, sa = math.cos(tile["a"]), math.sin(tile["a"])
    # output -> tile local (inverse tile rotation) -> mirror -> photo rotation
    A = np.array([[c, -s], [s, c]]) @ np.diag([m, 1]) @ np.array([[ca, sa], [-sa, ca]]) * k
    centre, spot = np.array([tile["cx"] * W, tile["cy"] * W]), np.array([cand["x"] * pw, cand["y"] * ph])
    polys = [np.reshape(tile["poly"], (-1, 2)) * W] if tile["poly"] else []
    if "cut" in cand: polys.append(np.reshape(cand["cut"], (-1, 2)) * W)
    if not polys: polys = [np.array([[-tw, -th], [tw, -th], [tw, th], [-tw, th]]) / 2 @ np.array([[ca, sa], [-sa, ca]]) + centre]
    x0, y0 = np.maximum(0, np.max([p.min(0) for p in polys], 0)).astype(int).tolist()
    x1, y1 = np.minimum(canvas.size, np.ceil(np.min([p.max(0) for p in polys], 0))).astype(int).tolist()
    if x1 <= x0 or y1 <= y0: return
    off = A @ ([x0, y0] - centre) + spot
    out = im.transform((x1 - x0, y1 - y0), Image.AFFINE, (*A[0], off[0], *A[1], off[1]), Image.BICUBIC)
    a = np.asarray(out, dtype=np.float32); y = a @ np.array([.299, .587, .114], np.float32)
    # position in the tile from -1 to 1
    px, py = np.meshgrid(np.arange(x0, x1) + .5 - tile["cx"] * W, np.arange(y0, y1) + .5 - tile["cy"] * W)
    u, v = (ca * px + sa * py) * 2 / tw, (ca * py - sa * px) * 2 / th
    sl = cand.get("sl", [0] * 6)
    add = (cand["g"] - 1) * (y - cand["my"]) + cand["dy"] + sl[0] * u + sl[1] * v
    cb, cr = cand["db"] + sl[2] * u + sl[3] * v, cand["dr"] + sl[4] * u + sl[5] * v
    a = a + np.stack([add + 1.402 * cr, add - .344136 * cb - .714136 * cr, add + 1.772 * cb], -1)
    mask = 1
    for p in polys:
        big = Image.new("L", (4 * (x1 - x0), 4 * (y1 - y0)))
        ImageDraw.Draw(big).polygon([(x, y) for x, y in ((p - [x0, y0]) * 4).tolist()], fill=255)
        mask = mask * (np.asarray(big.resize((x1 - x0, y1 - y0), Image.BOX), np.float32) / 255)
    canvas.paste(Image.fromarray(a.clip(0, 255).astype(np.uint8)), (x0, y0), Image.fromarray((mask * 255 + .5).astype(np.uint8)))

def canvas(res, W):
    """The background: what tiny gaps between pieces show."""
    size = W, round(W / res["aspect"])
    if "ground" not in res: return Image.new("RGB", size)
    a = np.reshape(np.array(res["ground"]["px"], np.int64), (-1, res["ground"]["w"]))
    return Image.fromarray(np.stack([a >> 16 & 255, a >> 8 & 255, a & 255], -1).astype(np.uint8)).resize(size, Image.BILINEAR)

def run(work, target, out, *opts):
    im = load(target, 1024); raw = out + ".raw"
    open(raw, "wb").write(struct.pack("<ii", *im.size) + argb(im))
    if "style=5" in opts: opts += "model=" + MODEL,
    subprocess.run([CLI, "run", work + "/store.bin", raw, out + ".json", *opts], check=True); os.remove(raw)
    res = json.load(open(out + ".json")); files = json.load(open(work + "/files.json"))
    W = int(os.environ.get("WIDTH", "1600")); picture = canvas(res, W)
    for t in res["tiles"]: draw(picture, t, t["cands"][0], files, W)
    picture.save(out, quality=92)

if __name__ == "__main__":
    {"index": index, "objects": objects, "run": run}[sys.argv[1]](*sys.argv[2:])
