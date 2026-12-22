# Called from native code
-keep class io.github.tomthe.photomosaic.Engine { native <methods>; }
-keep interface io.github.tomthe.photomosaic.Engine$ProgressListener { *; }
-keepclassmembers class * implements io.github.tomthe.photomosaic.Engine$ProgressListener { boolean onProgress(java.lang.String, float); }
