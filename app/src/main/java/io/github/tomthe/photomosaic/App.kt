package io.github.tomthe.photomosaic

import android.app.Application

class App : Application() {
    val projects by lazy { Projects(this) }

    override fun onCreate() {
        super.onCreate()
        Library.loadLimit(this)
        Objects.load(this)
    }
}
