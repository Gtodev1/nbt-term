plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.nbtfoundry.termbridge"
    compileSdk = 36

    defaultConfig {
        applicationId = "com.nbtfoundry.termbridge"
        minSdk = 26
        targetSdk = 36
        versionCode = 1
        versionName = "0.1"
    }
}
