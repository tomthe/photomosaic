#!/usr/bin/env python3
"""Turns U²-Netp, the network that finds the main thing in a photo, into the file the app reads (network.cpp).

    tools/network.py U-2-Netp.onnx app/src/main/assets/objects.bin

The network is by Qin et al. (Apache 2.0, https://github.com/xuebinqin/U-2-Net), the ONNX file comes from
https://huggingface.co/BritishWerewolf/U-2-Netp. Needs numpy and onnx.

The file holds, in little endian order:
    int32       number of steps, number of tensors, number of the resulting tensor, number of weights
    int32 [10]  per step: kind, its output, its input, its second input or -1, and for filters: channels of the input,
                channels of the output, width of the filter, distance between its samples, whether negative values become
                zero, position of its weights
    float16     weights of all filters, each ordered by output channel, input channel, row, column and followed by one
                bias per output channel
Tensor 0 is the picture, and every step writes a new one. The kinds are filter, halve (maximum of 2 x 2), enlarge
(bilinear, to the size of the second input), join (channels of both inputs), add and sigmoid.
"""
import struct, sys
import numpy as np, onnx

FILTER, HALVE, ENLARGE, JOIN, ADD, SIGMOID = range(6)

graph = onnx.load(sys.argv[1]).graph
weights = {i.name: onnx.numpy_helper.to_array(i) for i in graph.initializer}
maker = {o: n for n in graph.node for o in n.output}
# The rest only calculates sizes.
nodes = [n for n in graph.node if n.op_type in ('Conv', 'Relu', 'MaxPool', 'Resize', 'Concat', 'Add', 'Sigmoid')]
users = {}
for n in nodes:
    for i in n.input: users.setdefault(i, []).append(n)
ids, same, steps, blob = {graph.input[0].name: 0}, {}, [], []


def known(t): return t in ids or t in same


def number(t):
    while t in same: t = same[t]
    return ids[t]


def add(kind, name, a, b=-1, *numbers):
    ids[name] = len(ids)
    steps.append([kind, ids[name], a, b, *numbers] + [0] * (6 - len(numbers)))


def sizes(t):
    """The tensors whose size a Resize asks for."""
    n = maker.get(t)
    if n is None: return set()
    return {n.input[0]} if n.op_type == 'Shape' else set().union(*[sizes(i) for i in n.input if i])


for n in nodes:
    kind, out = n.op_type, n.output[0]
    if kind == 'Conv':
        spread = next(a.ints[0] for a in n.attribute if a.name == 'dilations')
        w, bias = weights[n.input[1]], weights[n.input[2]]
        next_ = users.get(out, [])
        relu = len(next_) == 1 and next_[0].op_type == 'Relu'
        add(FILTER, out, number(n.input[0]), -1, w.shape[1], w.shape[0], w.shape[2], spread, int(relu), sum(b.size for b in blob))
        blob += [w.ravel(), bias.ravel()]
        if relu: same[next_[0].output[0]] = out
    elif kind == 'MaxPool': add(HALVE, out, number(n.input[0]))
    elif kind == 'Resize':
        like, = sizes(n.input[3]) - {n.input[0]}
        add(ENLARGE, out, number(n.input[0]), number(like))
    elif kind == 'Concat' and all(known(i) for i in n.input):
        left = number(n.input[0])
        for j, i in enumerate(n.input[1:], 2):
            name = out if j == len(n.input) else f'{out}#{j}'
            add(JOIN, name, left, number(i)); left = ids[name]
    elif kind == 'Add': add(ADD, out, number(n.input[0]), number(n.input[1]))
    elif kind == 'Sigmoid':
        add(SIGMOID, out, number(n.input[0]))
        if out == graph.output[0].name: break

end = number(graph.output[0].name)
need, kept = {end}, []
for s in reversed(steps):  # the network has seven results, only what the first one depends on is needed
    if s[1] in need:
        kept.append(s); need |= {i for i in s[2:4] if i >= 0}
w = np.concatenate(blob).astype('<f2')
with open(sys.argv[2], 'wb') as f:
    f.write(struct.pack('<4i', len(kept), len(ids), end, w.size) + np.array(kept[::-1], '<i4').tobytes() + w.tobytes())
print(len(kept), 'steps,', w.size, 'weights')
