import org.jetbrains.kotlin.gradle.dsl.JvmTarget

plugins {
    id("com.android.library") version "8.13.2"
    id("org.jetbrains.kotlin.android") version "2.2.21"
}

val keelRoot = providers.gradleProperty("keelSourceRoot")
    .map { file(it) }.getOrElse(projectDir.resolve("../..").canonicalFile)
val keelAssets = providers.gradleProperty("keelAssets")
val keelIcu = providers.gradleProperty("keelIcuRoot")
val keelBuildDir = providers.gradleProperty("keelBuildDir")
val keelNativeDir = providers.gradleProperty("keelNativeDir")
if (keelBuildDir.isPresent) layout.buildDirectory.set(file(keelBuildDir.get()))

android {
    namespace = "org.keel.ui"
    compileSdk = 36
    ndkVersion = providers.gradleProperty("keelNdkVersion").getOrElse("27.2.12479018")

    defaultConfig {
        minSdk = 28
        consumerProguardFiles("consumer-rules.pro")
        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
        ndk {
            abiFilters += listOf("arm64-v8a", "x86_64")
        }
        externalNativeBuild.cmake {
            arguments += listOf("-DKEEL_SOURCE_ROOT=${keelRoot.absolutePath}",
                "-DANDROID_WEAK_API_DEFS=ON", "-DANDROID_STL=c++_shared")
            if (keelIcu.isPresent) arguments += "-DKEEL_ANDROID_ICU_ROOT=${file(keelIcu.get())}"
        }
    }

    externalNativeBuild.cmake {
        path = file("CMakeLists.txt")
        version = "3.22.1"
        if (keelNativeDir.isPresent) buildStagingDirectory = file(keelNativeDir.get())
    }

    sourceSets {
        if (keelAssets.isPresent) getByName("main").assets.srcDir(keelAssets.get())
    }

    buildFeatures { prefabPublishing = true }
    prefab {
        create("keel_android") { headers = keelRoot.resolve("include").absolutePath }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

kotlin.compilerOptions.jvmTarget = JvmTarget.JVM_17

dependencies {
    api("com.google.android.material:material:1.13.0")
    androidTestImplementation("androidx.test:runner:1.7.0")
    androidTestImplementation("androidx.test.ext:junit:1.3.0")
}
