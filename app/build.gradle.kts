plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
    id("org.jetbrains.kotlin.plugin.serialization")
}

android {
    namespace = "io.github.tomthe.photomosaic"
    compileSdk = 35
    ndkVersion = "27.2.12479018"

    defaultConfig {
        applicationId = "io.github.tomthe.photomosaic"
        minSdk = 29
        targetSdk = 34
        versionCode = 4
        versionName = "1.3"
        // The engine uses the ARMv8.2 dot product instructions (every phone since about 2018).
        ndk { abiFilters += "arm64-v8a" }
        // Naming the target makes the build fail instead of packing an app without the engine.
        externalNativeBuild { cmake { arguments += "-DANDROID_STL=c++_static"; targets += "mosaic" } }
    }
    externalNativeBuild { cmake { path = file("src/main/cpp/CMakeLists.txt"); version = "3.22.1" } }

    // Sideloading only: a fixed key in the repository lets every build install over the previous one.
    signingConfigs {
        create("sideload") {
            storeFile = file("sideload.jks")
            storePassword = "photomosaic"
            keyAlias = "sideload"
            keyPassword = "photomosaic"
        }
    }
    buildTypes {
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
            signingConfig = signingConfigs.getByName("sideload")
        }
        debug { signingConfig = signingConfigs.getByName("sideload") }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    buildFeatures { compose = true }
    testOptions {
        unitTests.isIncludeAndroidResources = true
        unitTests.all {
            it.maxHeapSize = "2g"
            it.maxParallelForks = 3
            // Host build of the engine, see tools/build.sh. As an input, so that a new engine is tested again.
            it.inputs.files(rootProject.file("tools/build/libmosaic.so"))
            it.systemProperty("java.library.path", rootProject.file("tools/build").path)
            it.systemProperty("robolectric.graphicsMode", "NATIVE")
            it.systemProperty("photos.dir", System.getenv("MOSAIC_PHOTOS") ?: "")
            it.systemProperty("shots.dir", layout.buildDirectory.dir("screenshots").get().asFile.path)
        }
    }
}

dependencies {
    implementation(platform("androidx.compose:compose-bom:2025.04.01"))
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.material:material-icons-extended")
    implementation("androidx.activity:activity-compose:1.10.1")
    implementation("androidx.lifecycle:lifecycle-viewmodel-compose:2.8.7")
    implementation("androidx.lifecycle:lifecycle-runtime-compose:2.8.7")
    implementation("androidx.work:work-runtime-ktx:2.10.1")
    implementation("org.jetbrains.kotlinx:kotlinx-serialization-json:1.8.1")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.10.2")

    testImplementation("junit:junit:4.13.2")
    testImplementation("org.robolectric:robolectric:4.14.1")
    testImplementation("androidx.work:work-testing:2.10.1")
    testImplementation("androidx.test:core-ktx:1.6.1")
    testImplementation("androidx.test.ext:junit:1.2.1")
    testImplementation("androidx.compose.ui:ui-test-junit4")
    debugImplementation("androidx.compose.ui:ui-test-manifest")
}
