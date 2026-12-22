# Photomosaic

Android app that rebuilds a picture from 30 to 300 of your own photos. Photos are chosen not only by colour: their
contrast lines have to continue the lines of the picture. Everything runs on the phone, without internet access.

## Install

Copy the APK to the phone and open it (Android 10 or newer, 64-bit ARM from about 2018 on). Choose "Allow all" when asked for photos.
The first start indexes the library; after that only new photos are read.

## How it works

1. **Index**: each photo is stored once as a 128 pixel thumbnail in three resolutions (about 23 KB).
2. **Layout** (`layout*.cpp`): *Adaptive* matches every rectangle on a fine grid against the library, then dynamic
   programming finds the best way to cut the picture up, with a price per tile that is tuned to reach the wanted count.
   Grid, polygons following the outlines, and an overlapping collage are the alternatives.
3. **Search** (`engine.cpp`): every photo is tried in many crops, tilts and mirrored. A crop is described by its mean
   colour and 64 bytes of low DCT frequencies, which hold the position of light/dark transitions. Most candidates are
   rejected by the mean colour alone, the rest by one SIMD distance. Mirroring only flips signs.
4. **Alignment**: the best 90 photos per tile are shifted, zoomed, tilted and recoloured until their edges line up.
5. **Assignment**: photos are distributed over all tiles together, respecting the maximum number of uses.

## Build

    ./gradlew :app:assembleRelease      # Android SDK 35, NDK 27.2.12479018, CMake 3.22.1

`app/sideload.jks` is a throwaway key kept in the repository so that every build installs over the previous one.
Anyone with the repository can sign with it; use your own key before distributing the app.

Tests run the real engine on the computer:

    tools/build_host_jni.sh && ./gradlew :app:testDebugUnitTest     # MOSAIC_PHOTOS=<folder> uses real photos

Engine experiments without a phone: `tools/build.sh`, then see `tools/mosaic.py`.
