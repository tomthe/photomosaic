# Object mosaic (prototype, not part of the app)

Rebuilds a picture from things that were cut out of photos: a small network finds the main thing in every photo, the
picture is cut into segments, and every segment gets the thing that fits it best in shape and colour.

    ./objects.py build
    ./objects.py model U-2-Netp.onnx
    ./objects.py index <folder with photos> <database>
    ./objects.py make <picture> <database> out.jpg count=45

`count` is the number of large objects; gaps and details add at least as many small ones. `turn=30` keeps
things upright, `focus=3` makes the main thing of the picture finer than its surroundings, `uses=2` allows repeats.

Measured on a PC with 4 cores and 5000 photos of the COCO collection:

| | |
|---|---|
| Objects found | 3090, from 2744 of the photos |
| Network | 2.3 MB, 0.44 s per photo on one core, 0.23 s on four |
| Database | 16 KB per object; 4 KB would do, as the search looks at 32 x 32 samples at most |
| Search | 1.4 to 2.2 s per picture with 1680 objects; an ordinary mosaic of 150 tiles takes 0.35 s |

It works best for pictures with a clear outline, such as portraits. Fine patterns get lost.

The network is U²-Netp by Qin et al. (Apache 2.0, <https://github.com/xuebinqin/U-2-Net>); the ONNX file comes from
<https://huggingface.co/BritishWerewolf/U-2-Netp>. `net.h` runs it without any library.
