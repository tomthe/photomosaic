#!/usr/bin/env python3
"""Scores mosaics against their targets, independently of the engine's own error. Needs scikit-image.
  evaluate.py WORK_DIR TARGET_DIR OUT_DIR [key=value ...]     see mosaic_cli for the keys

TARGET_DIR may contain focus.json: {"file name": [x, y, radius]}. Everything is judged after blurring, as
seen from a distance:
  dE     mean colour difference in Lab, lower is better
  ssim   structural similarity of the brightness, higher is better
  edge   correlation of the brightness gradients (position and direction of contrast lines), higher is better
  ms     multi-scale structural similarity of the unblurred brightness, higher is better
  f...   the first three inside the focus area
  crop   mean visible share of the photos (this and the next one don't apply to pieces, style=4 and 5)
  plain  share of the area covered by crops that show next to nothing"""
import json, os, re, struct, subprocess, sys
from concurrent.futures import ProcessPoolExecutor
import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter
from skimage.color import rgb2lab
from skimage.metrics import structural_similarity
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mosaic

W = 512

def ms_ssim(a, b):
    """Wang et al. 2003, for lightness values from 0 to 100."""
    r = 1
    for w in (.0448, .2856, .3001, .2363, .1333):
        g = lambda v: gaussian_filter(v, 1.5, truncate=3.5)
        ma, mb = g(a), g(b); va, vb, c = g(a * a) - ma * ma, g(b * b) - mb * mb, g(a * b) - ma * mb
        v = ((2 * c + 9) / (va + vb + 9)).mean(); last = ((2 * ma * mb + 1) / (ma * ma + mb * mb + 1)).mean()
        r *= max(v, 1e-3) ** w
        h, k = a.shape[0] // 2 * 2, a.shape[1] // 2 * 2
        a, b = (x[:h, :k].reshape(h // 2, 2, k // 2, 2).mean((1, 3)) for x in (a, b))
    return r * last ** .1333

def score(args):
    work, target, js, out, focus = args
    res = json.load(open(js)); files = json.load(open(work + "/files.json"))
    im = mosaic.canvas(res, W)
    for t in res["tiles"]: mosaic.draw(im, t, t["cands"][0], files, W, 256)
    im.save(out, quality=92)
    ref = Image.open(target).convert("RGB").resize(im.size, Image.LANCZOS)
    a, b = (rgb2lab(np.asarray(x, np.float32) / 255) for x in (im, ref))
    ms = ms_ssim(a[..., 0], b[..., 0])
    a, b = (gaussian_filter(x, (W / 160, W / 160, 0)) for x in (a, b))
    ys, xs = np.mgrid[:im.height, :W] / W
    def rate(m):
        de = np.sqrt(((a - b) ** 2).sum(-1))[m].mean()
        s = structural_similarity(a[::4, ::4, 0], b[::4, ::4, 0], data_range=100, gaussian_weights=True, sigma=1.5,
                                  use_sample_covariance=False, full=True)[1][m[::4, ::4]].mean()
        ga, gb = np.stack(np.gradient(a[..., 0]))[:, m], np.stack(np.gradient(b[..., 0]))[:, m]
        return de, s, (ga * gb).sum() / np.sqrt((ga ** 2).sum() * (gb ** 2).sum() + 1e-9)
    r = dict(zip(("dE", "ssim", "edge"), rate(np.ones_like(xs, bool))), ms=ms)
    if focus: r.update(zip(("fdE", "fssim", "fedge"), rate(np.hypot(xs - focus[0], ys - focus[1]) < focus[2])))
    # share of each photo that is visible, weighted by tile area
    area = np.array([t["w"] * t["h"] for t in res["tiles"]]); vis = []; plain = []
    g = gaussian_filter(np.asarray(im.convert("L"), float), 1)
    for t in res["tiles"]:
        c = t["cands"][0]; w, h = Image.open(files[c["id"]]).size
        vis.append(min(1, c["s"] ** 2 * (w / h) * (t["h"] / t["w"])))
        x0, y0, x1, y1 = (int(round(v * W)) for v in (t["cx"] - t["w"] / 2, t["cy"] - t["h"] / 2, t["cx"] + t["w"] / 2, t["cy"] + t["h"] / 2))
        p = g[max(0, y0) + 1:y1 - 1, max(0, x0) + 1:x1 - 1]; plain.append(p.size > 0 and p.std() < 6)
    r["crop"] = float((area * vis).sum() / area.sum()); r["plain"] = float((area * np.array(plain)).sum() / area.sum())
    return r

def run(work, targets, outdir, *opts):
    os.makedirs(outdir, exist_ok=True)
    if "style=5" in opts: opts += "model=" + mosaic.MODEL,
    fj = os.path.join(targets, "focus.json"); focus = json.load(open(fj)) if os.path.exists(fj) else {}
    jobs, stages, total, cost = [], {}, 0, 0
    only = [o[5:] for o in opts if o.startswith("only=")]; opts = [o for o in opts if not o.startswith("only=")]
    for f in sorted(os.listdir(targets)):
        if not f.lower().endswith((".jpg", ".png")) or (only and not any(k in f for k in only[0].split(","))): continue
        name = os.path.splitext(f)[0]; path = os.path.join(targets, f); base = os.path.join(outdir, name)
        im = mosaic.load(path, 1200)
        with open(base + ".raw", "wb") as h: h.write(struct.pack("<ii", *im.size) + mosaic.argb(im))
        fo = focus.get(f); extra = [f"{k}={v}" for k, v in zip(("fx", "fy", "fr"), fo)] if fo else []
        log = subprocess.run([mosaic.CLI, "run", work + "/store.bin", base + ".raw", base + ".json", *opts, *extra],
                             check=True, capture_output=True, text=True).stdout
        os.remove(base + ".raw")
        for n, v in re.findall(r"^  (.+?) +([\d.]+)s$", log, re.M): stages[n] = stages.get(n, 0) + float(v)
        total += float(re.search(r"total ([\d.]+)s", log).group(1)); cost += float(re.search(r"error=([\d.]+)", log).group(1))
        jobs.append((work, path, base + ".json", base + ".jpg", fo))
    with ProcessPoolExecutor(4) as ex: rs = list(ex.map(score, jobs))
    keys = [k for k in ("dE", "ssim", "edge", "ms", "fdE", "fssim", "fedge", "crop", "plain") if any(k in r for r in rs)]
    if os.environ.get("EACH"):
        for j, r in zip(jobs, rs): print(f"{os.path.basename(j[1]):16}", " ".join(f"{k}={r[k]:.3f}" for k in keys if k in r))
    mean = {k: np.mean([r[k] for r in rs if k in r]) for k in keys}
    n = len(jobs)
    print(" ".join(f"{k}={v:.3f}" for k, v in mean.items()), f"cost={cost / n:.0f} | {total / n:.2f}s:", ", ".join(f"{k} {v / n:.2f}" for k, v in stages.items()))

if __name__ == "__main__": run(*sys.argv[1:])
