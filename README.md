# Photomosaic

Android app that rebuilds a picture from your own photos, from a handful of large ones up to 300. Photos are chosen
not only by colour: their contrast lines have to continue the lines of the picture. It can also use parts of photos that
have the right shape: whole areas such as sky, walls or clothes, or things such as people, animals or cups. Everything
runs on the phone, without internet access.

## Install

Copy the APK to the phone and open it (Android 10 or newer, 64-bit ARM from about 2018 on). Choose "Allow all" when asked for photos.
The first start indexes the library; after that only new photos are read. "Change" on the start screen limits the app to
the latest photos, from 100 up. All 30,000 photos of a large library work too; the index takes about 26 KB for each.

## Use

Choose or draw a picture, crop it, and watch the mosaic change while you move the settings. What the preview shows is
what gets drawn: "Add to queue" only has to read the original photos and paint about 10 megapixels. The mosaic can be
opened while that is still going on. Tap a tile to exchange its photo. "Details" in the menu of a mosaic tells how
long its steps took.

Circles mark what matters most. These areas get smaller tiles and the first pick of the photos, in *Segments* and
*Objects* also up to three small pieces of their own if there are few. Faces are marked automatically, other places by a
tap.

The layouts *Adaptive*, *Grid*, *Polygons* and *Collage* use photos as a whole. *Segments* uses large areas of photos that
have the shape and colours of an area in the picture; 20 to 60 of them make bold, simplified pictures. *Objects* uses
things that were cut out of the photos. These have to be found first, which takes a while: press "Start" on the card
below the layouts. It works from the latest photo to the oldest, goes on in the background, can be paused, and what has
been found can be used at any time.

## How it works

1. **Index** (`Library.kt`, `store.cpp`): each photo is stored once as a 128 pixel thumbnail in three resolutions
   (about 23 KB). The preview that cameras embed in their files is used where it can be trusted, which is many times
   faster than decoding the photo.
2. **Layout** (`layout*.cpp`): *Adaptive* matches every rectangle on a fine grid against a sample of the library, then
   dynamic programming finds the best way to cut the picture up, into exactly the wanted number of tiles if there are
   few, otherwise with a price per tile that is tuned to come close. Grid, polygons following the outlines, and an
   overlapping collage are the alternatives. Polygons and collages are planned on a copy of the picture without
   texture, so that borders follow the outlines of things and not blades of grass. Up to 40 tiles, where much depends
   on the borders, 3 to 12 layouts are planned; one search serves them all, and the one that turns out best is kept.
   Faces (`Faces.kt`) are what Android's own detector finds again and again in ten versions of the picture.
3. **Search** (`engine.cpp`, `placements.cpp`, `descriptor.cpp`): every photo is tried in many crops and mirrored. A
   crop is described by its mean colour, its brightness slope and 64 bytes of low DCT frequencies, which hold the
   position of light/dark transitions. All crops of a photo share the row transforms. Eight crops at a time are
   compared by colour, slope and contrast; only what is left needs the 64 bytes. Tilted crops are only tried for the
   80 photos per tile that fit best upright.
4. **Alignment** (`align.cpp`): these photos are shifted, zoomed, tilted and recoloured by a few Gauss-Newton steps
   until their edges line up, first on 16 x 16 samples, then the best 40 on 32 x 32. Recolouring may change
   brightness, contrast, tint, and all of them gradually across the tile. Cutting away much of a photo costs
   something; how much is up to the setting "Keep photos whole". With its default about a quarter of a photo was
   visible on average in our tests, with its maximum about 40 %.
5. **Assignment**: photos are distributed over all tiles together, respecting the maximum number of uses.
6. **Drawing** (`renderer.cpp`): from the index for sketches, from the original photos for the final picture.

*Segments* and *Objects* work differently, see `cutouts.cpp`:

1. **Pieces** (`pieces.cpp`): the outline of a part of a photo, its shape as 16 x 16 bits and its average colour. Areas
   come from the thumbnails: a photo is divided into small patches of similar colour, which are joined step by step, and
   up to 12 large and clearly bounded areas on the way are kept (`segments.cpp`). Objects are what a small neural network
   finds in a 640 pixel version of the photo (`network.cpp`, `objects.cpp`), if it is complete, large and clear enough.
2. **Search**: the picture is divided in the same way, from coarse to fine. For each of its areas all pieces are compared
   in 24 directions, three sizes and mirrored, first by their shape and average colour, then by what they show.
3. **Choice**: an area is divided if its parts together are matched better, down to the wanted number of pieces.
   Differences in marked places count nine times. The pieces are placed from large to small. *Segments* are cut off at the strong contrast lines of the picture, *Objects* stay whole.
   What is left goes into gaps, below the other pieces, and on top of places where the mosaic is still far off.

The network is U²-Netp by Qin et al. (Apache 2.0, <https://github.com/xuebinqin/U-2-Net>), 2.3 MB in half precision.
`tools/network.py` converts it, `objects.license.txt` next to it holds its licence.

## Build

    ./gradlew :app:assembleRelease      # Android SDK 35, NDK 27.2.12479018, CMake 3.22.1

`app/sideload.jks` is a throwaway key kept in the repository so that every build installs over the previous one.
Anyone with the repository can sign with it; use your own key before distributing the app.

Tests run the real engine on the computer:

    tools/build.sh && ./gradlew :app:testDebugUnitTest     # MOSAIC_PHOTOS=<folder> uses real photos

Engine experiments without a phone: after `tools/build.sh`, `tools/mosaic.py` makes mosaics from a folder of photos and
`tools/evaluate.py` scores them against their targets, independently of the measure the engine optimises.
