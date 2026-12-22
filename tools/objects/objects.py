#!/usr/bin/env python3
"""Prototype of the object mosaic, not part of the app: rebuilds a picture from things that were cut out of photos.

    objects.py build                                builds the search and the network runner with clang++
    objects.py model U-2-Netp.onnx                  turns the network into build/model.bin (half precision, 2.3 MB)
    objects.py index PHOTOS DB                      cuts the main things out of all photos in a folder
    objects.py make PICTURE DB OUT.jpg [key=value]  count=45 (large objects), turn=180, recolour=.5, focus=3, out=1600 ..

Needs numpy, scipy, pillow, scikit-image; "model" also needs onnx.
"""
import glob, json, os, struct, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageOps
from scipy import ndimage as nd
from skimage.color import lab2rgb, rgb2lab
from skimage.measure import approximate_polygon, find_contours

HERE = os.path.dirname(os.path.abspath(__file__)); BUILD = HERE + '/build'
SIZE = 320                  # input of the network
WINDOW, SAMPLES = 2.6, 64   # an object is stored in a square of WINDOW * sqrt(area) with SAMPLES^2 samples
THREADS = os.cpu_count()


def build():
    os.makedirs(BUILD, exist_ok=True)
    for name in ('search', 'net'):
        subprocess.run([os.environ.get('CXX', 'clang++'), '-O3', '-march=native', '-ffast-math', '-std=c++17', '-pthread',
                        f'{HERE}/{name}.cpp', '-o', f'{BUILD}/{name}'], check=True)


def export(path):
    """Writes the network as a list of simple steps (see net.h) with half precision weights."""
    import onnx
    g = onnx.load(path).graph
    weights = {i.name: onnx.numpy_helper.to_array(i) for i in g.initializer}
    maker = {o: n for n in g.node for o in n.output}
    attrs = lambda n: {a.name: onnx.helper.get_attribute_value(a) for a in n.attribute}
    kinds = ('Conv', 'Relu', 'MaxPool', 'Resize', 'Concat', 'Add', 'Sigmoid')
    nodes = [n for n in g.node if n.op_type in kinds]
    users = {}
    for n in nodes:
        for i in n.input: users.setdefault(i, []).append(n)
    ids, alias, ops, blob = {g.input[0].name: 0}, {}, [], []

    def known(t): return t in ids or t in alias
    def number(t):
        while t in alias: t = alias[t]
        return ids[t]
    def new(t): ids[t] = len(ids); return ids[t]
    def sizes(t):  # the tensors whose size a Resize asks for
        n = maker.get(t)
        if n is None: return set()
        return {n.input[0]} if n.op_type == 'Shape' else set().union(*[sizes(i) for i in n.input if i], set())

    for n in nodes:
        kind, out = n.op_type, n.output[0]
        if kind == 'Conv':
            a, k, b = attrs(n), weights[n.input[1]], weights[n.input[2]]
            u = users.get(out, []); relu = len(u) == 1 and u[0].op_type == 'Relu'
            ops.append([0, new(out), number(n.input[0]), -1, k.shape[1], k.shape[0], k.shape[2], a['dilations'][0], int(relu),
                        sum(x.size for x in blob)])
            blob += [k.ravel(), b.ravel()]
            if relu: alias[u[0].output[0]] = out
        elif kind == 'MaxPool': ops.append([1, new(out), number(n.input[0]), -1] + [0] * 6)
        elif kind == 'Resize':
            like, = sizes(n.input[3]) - {n.input[0]}
            ops.append([2, new(out), number(n.input[0]), number(like)] + [0] * 6)
        elif kind == 'Concat' and all(known(i) for i in n.input):
            left = number(n.input[0])
            for j, i in enumerate(n.input[1:]):
                name = out if j == len(n.input) - 2 else f'{out}#{j}'
                right = number(i); ops.append([3, new(name), left, right] + [0] * 6); left = ids[name]
        elif kind == 'Add': ops.append([4, new(out), number(n.input[0]), number(n.input[1])] + [0] * 6)
        elif kind == 'Sigmoid':
            ops.append([5, new(out), number(n.input[0]), -1] + [0] * 6)
            if out == g.output[0].name: break
    end = number(g.output[0].name); need, kept = {end}, []
    for o in ops[::-1]:  # only what the first output depends on
        if o[1] in need: kept.append(o); need |= {i for i in o[2:4] if i >= 0}
    w = np.concatenate(blob).astype(np.float16)
    with open(BUILD + '/model.bin', 'wb') as f:
        f.write(struct.pack('<4i', len(kept), len(ids), end, w.size) + np.array(kept[::-1], np.int32).tobytes() + w.tobytes())
    print(len(kept), 'steps,', w.size, 'weights')


class Network:
    def __init__(self):
        self.p = subprocess.Popen([BUILD + '/net', BUILD + '/model.bin', str(SIZE), str(THREADS)],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    def __call__(self, im):
        """How much each pixel belongs to the main thing in the picture, 0 .. 1, following the edges of the picture."""
        x = np.asarray(im.resize((SIZE, SIZE), Image.BILINEAR), np.float32); x = x / max(x.max(), 1e-6)
        x = ((x - (.485, .456, .406)) / (.229, .224, .225)).transpose(2, 0, 1).astype(np.float32)
        self.p.stdin.write(x.tobytes()); self.p.stdin.flush()
        y = np.frombuffer(self.p.stdout.read(SIZE * SIZE * 4), np.float32).reshape(SIZE, SIZE)
        p = np.asarray(Image.fromarray(y).resize(im.size, Image.BICUBIC), np.float32)
        return p, guided(np.asarray(im.convert('L'), np.float32) / 255, p, max(3, round(max(im.size) / 105)), 4e-4)


def guided(guide, p, r, eps):
    """Guided filter (He et al. 2010)."""
    mean = lambda a: nd.uniform_filter(a, 2 * r + 1, mode='nearest')
    mg, mp = mean(guide), mean(p); a = (mean(guide * p) - mg * mp) / (mean(guide * guide) - mg * mg + eps)
    return mean(a) * guide + mean(mp - a * mg)


def outlines(p, q):
    """Outlines of the things that are complete, large and certain enough. p: network, q: refined."""
    h, w = p.shape; labels, _ = nd.label(q > .5); u = w / 640; e = max(2, round(6 * max(1, u)))
    for k, _ in enumerate(nd.find_objects(labels), 1):
        o = labels == k; area = o.sum()
        if area < .012 * w * h or area < 4096: continue
        full = nd.binary_fill_holes(o)
        if full.sum() < 1.02 * area: o = full
        core = nd.binary_erosion(o, iterations=e, border_value=1)
        rim = (o & ~nd.binary_erosion(o, border_value=1)).sum()
        edge = o[0].sum() + o[-1].sum() + o[:, 0].sum() + o[:, -1].sum()
        unsure = ((p > .25) & (p < .75) & nd.binary_dilation(o, iterations=2 * e)).sum()
        if edge > .04 * (rim + edge) or core.sum() < .35 * area: continue
        if p[core].mean() < .88 or unsure > 9 * max(1, u) * (rim + edge): continue
        c = max(find_contours(np.pad(nd.gaussian_filter(o.astype(np.float32), .8), 1), .5), key=len)
        yield (approximate_polygon(c, .6)[:, ::-1] - .5).round(2)


def mask_of(size, line, scale=1, erode=0):
    m = Image.new('L', (size[0] * scale, size[1] * scale)); ImageDraw.Draw(m).polygon([(x * scale, y * scale) for x, y in line], fill=255)
    for _ in range(erode): m = m.filter(ImageFilter.MinFilter(3))
    return m


def sample(im, line):
    """Colour and mask on SAMPLES^2 points around the centre of the object, and where that window is in the photo."""
    m = mask_of(im.size, line); a = np.asarray(m, np.float32) / 255; area = a.sum(); y, x = np.mgrid[:a.shape[0], :a.shape[1]] + .5
    cx, cy = (a * x).sum() / area, (a * y).sum() / area; side = WINDOW * np.sqrt(area); n = max(1, int(np.ceil(side / SAMPLES))) * SAMPLES
    t = (side / n, 0, cx - side / 2, 0, side / n, cy - side / 2)
    small = lambda i: np.asarray(i.transform((n, n), Image.AFFINE, t, Image.BICUBIC).resize((SAMPLES, SAMPLES), Image.BOX))
    c, m = small(im), small(m); inside = (m / 255).sum() * (WINDOW / SAMPLES) ** 2
    return c, m, (cx, cy, side, area), inside


def index(folder, db):
    net = Network(); t = time.time(); rgb, mask, geo, info = [], [], [], []
    files = sorted(f for f in glob.glob(folder + '/**/*', recursive=True) if f.lower().endswith(('.jpg', '.jpeg', '.png')))
    def load(f): im = ImageOps.exif_transpose(Image.open(f)).convert('RGB'); im.thumbnail((1024, 1024)); return im
    with ThreadPoolExecutor(2) as pool:
        for f, im in zip(files, pool.map(load, files)):
            for line in outlines(*net(im)):
                c, m, g, inside = sample(im, line)
                if inside < .92: continue  # sticks out of its window: long and thin
                rgb.append(c); mask.append(m); geo.append(g); info.append(dict(photo=os.path.abspath(f), size=im.size, line=line.tolist()))
    os.makedirs(db, exist_ok=True); np.savez(db + '/objects.npz', rgb=rgb, mask=mask, geo=geo); json.dump(info, open(db + '/objects.json', 'w'))
    print(f'{len(files)} photos, {len(info)} objects from {len({i["photo"] for i in info})} of them, {time.time() - t:.0f} s')


def without_texture(rgb):
    """Edge-aware smoothing (Min et al. 2014) that stops at edges which also show on a larger scale."""
    lab = rgb2lab(rgb / 255.).astype(np.float32); w = rgb.shape[1]; e = 0
    for s in (w / 200, w / 100, w / 50):
        g = nd.gaussian_filter(lab, (s, s, 0)); e = e + s * np.sqrt(sum((np.gradient(g, axis=a) ** 2).sum(-1) for a in (0, 1)))
    lo = np.median(e); e = ((e - lo) / (np.percentile(e, 98.5) - lo + 1e-6)).clip(0, 1); u = lab

    def along(f, w, amount):  # solves (I + amount * A) u = f along axis 0
        a = np.zeros((len(f),) + w.shape[1:], np.float32); a[1:] = -amount * w; c = np.zeros_like(a); c[:-1] = -amount * w; b = 1 - a - c
        out = np.empty_like(f); k = np.empty_like(a); k[0] = c[0] / b[0]; out[0] = f[0] / b[0][..., None]
        for i in range(1, len(f)): m = 1 / (b[i] - a[i] * k[i - 1]); k[i] = c[i] * m; out[i] = (f[i] - a[i][..., None] * out[i - 1]) * m[..., None]
        for i in range(len(f) - 2, -1, -1): out[i] -= k[i][..., None] * out[i + 1]
        return out

    down, across = np.exp(-9 * np.maximum(e[1:], e[:-1])), np.exp(-9 * np.maximum(e[:, 1:], e[:, :-1])).T
    for t in range(3):
        amount = 3 * 4 ** (2 - t) / 63 * 400 * (w / 640) ** 2
        u = along(along(u, down, amount).transpose(1, 0, 2), across, amount).transpose(1, 0, 2)
    u = lab + .8 * (u - lab); u[..., 0] = u[..., 0].clip(0, 100); return (lab2rgb(u).clip(0, 1) * 255).round().astype(np.uint8)


def make(picture, db, out, options):
    k = dict(count=45, amax=.12, sp=1700, amin=.0006, fillmin=.0006, focus=3, up=2.2, threads=THREADS); mine = dict(w=640, out=1600, shadow=.5, back=.62)
    for o in options: a, b = o.split('=', 1); (mine if a in mine else k)[a] = float(b)
    d = np.load(db + '/objects.npz'); info = json.load(open(db + '/objects.json')); geo = d['geo'].astype(np.float32)
    im = ImageOps.exif_transpose(Image.open(picture)).convert('RGB'); w = int(mine['w']); h = round(w * im.height / im.width)
    small = im.resize((w, h), Image.LANCZOS); subject = (Network()(small)[1] > .5).astype(np.uint8); small = np.asarray(small); smooth = without_texture(small)
    skip = np.array([i['photo'] == os.path.abspath(picture) for i in info]); keep = np.flatnonzero(~skip)
    with open(BUILD + '/objects.tmp', 'wb') as f:
        f.write(np.int32(len(keep)).tobytes())
        for i in keep: f.write(np.float32(i).tobytes() + geo[i].tobytes() + d['mask'][i].tobytes() + d['rgb'][i].tobytes())
    with open(BUILD + '/target.tmp', 'wb') as f: f.write(np.array([w, h], np.int32).tobytes() + small.tobytes() + smooth.tobytes() + subject.tobytes())
    W = int(mine['out']); z = W / w; H = round(h * z)
    subprocess.run([BUILD + '/search', BUILD + '/objects.tmp', BUILD + '/target.tmp', BUILD + '/result.tmp', f'z={z:.3f}'] + [f'{a}={b}' for a, b in k.items()], check=True)
    canvas = Image.fromarray((np.asarray(Image.fromarray(smooth).resize((W, H), Image.LANCZOS)) * mine['back']).astype(np.uint8))
    for j, x, y, side, turn, mirror, *shift in np.loadtxt(BUILD + '/result.tmp', ndmin=2)[::-1]:  # the last one lies at the bottom
        i = info[keep[int(j)]]; cx, cy, s, _ = geo[keep[int(j)]]; photo = ImageOps.exif_transpose(Image.open(i['photo'])).convert('RGB'); photo.thumbnail((1024, 1024))
        q = side * z / s; r = side * z * .75; n = int(2 * r) + 1; x0, y0 = int(x * z - r), int(y * z - r); c, v, m = np.cos(turn) / q, np.sin(turn) / q, 1 - 2 * mirror
        dx, dy = x0 - x * z, y0 - y * z; t = [float(a) for a in (m * c, m * v, cx + m * (c * dx + v * dy), -v, c, cy - v * dx + c * dy)]
        colour = rgb2lab(np.asarray(photo.transform((n, n), Image.AFFINE, t, Image.BICUBIC)) / 255.) + shift; colour[..., 0] = colour[..., 0].clip(0, 100)
        alpha = mask_of(photo.size, i['line'], 2, 1).filter(ImageFilter.GaussianBlur(1)).transform((n, n), Image.AFFINE, [2 * a for a in t], Image.BILINEAR)
        if mine['shadow']:
            blur = float(max(1, .012 * side * z + W / 900)); dark = alpha.filter(ImageFilter.GaussianBlur(blur)).point(lambda a: a * mine['shadow'])
            canvas.paste((0, 0, 0), (x0 + round(blur * .5), y0 + round(blur * .8)), dark)
        canvas.paste(Image.fromarray((lab2rgb(colour).clip(0, 1) * 255).round().astype(np.uint8)), (x0, y0), alpha)
    canvas.save(out, quality=92)


if __name__ == '__main__':
    what, *a = sys.argv[1:] or ['help']
    if what == 'build': build()
    elif what == 'model': export(a[0])
    elif what == 'index': index(a[0], a[1])
    elif what == 'make': make(a[0], a[1], a[2], a[3:])
    else: print(__doc__)
