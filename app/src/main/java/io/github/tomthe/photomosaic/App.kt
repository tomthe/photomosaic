package io.github.tomthe.photomosaic

import android.app.Application

class App : Application() {
    val projects by lazy { Projects(this) }
}
