import org.jetbrains.kotlin.gradle.dsl.JvmTarget

plugins {
    id("com.android.library") version "8.13.2"
    id("org.jetbrains.kotlin.android") version "2.2.21"
}

val kovarRoot = providers.gradleProperty("kovarSourceRoot")
    .map { file(it) }.getOrElse(projectDir.resolve("../..").canonicalFile)
val kovarAssets = providers.gradleProperty("kovarAssets")
val kovarIcu = providers.gradleProperty("kovarIcuRoot")
val kovarBuildDir = providers.gradleProperty("kovarBuildDir")
val kovarNativeDir = providers.gradleProperty("kovarNativeDir")
if (kovarBuildDir.isPresent) layout.buildDirectory.set(file(kovarBuildDir.get()))

android {
    namespace = "org.kovar.ui"
    compileSdk = 36
    ndkVersion = providers.gradleProperty("kovarNdkVersion").getOrElse("27.2.12479018")

    defaultConfig {
        minSdk = 28
        consumerProguardFiles("consumer-rules.pro")
        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
        ndk {
            abiFilters += listOf("arm64-v8a", "x86_64")
        }
        externalNativeBuild.cmake {
            arguments += listOf("-DKOVAR_SOURCE_ROOT=${kovarRoot.absolutePath}",
                "-DANDROID_WEAK_API_DEFS=ON", "-DANDROID_STL=c++_shared")
            if (kovarIcu.isPresent) arguments += "-DKOVAR_ANDROID_ICU_ROOT=${file(kovarIcu.get())}"
        }
    }

    externalNativeBuild.cmake {
        path = file("CMakeLists.txt")
        version = "3.22.1"
        if (kovarNativeDir.isPresent) buildStagingDirectory = file(kovarNativeDir.get())
    }

    sourceSets {
        if (kovarAssets.isPresent) getByName("main").assets.srcDir(kovarAssets.get())
    }

    buildFeatures { prefabPublishing = true }
    prefab {
        create("kovar_android") { headers = kovarRoot.resolve("include").absolutePath }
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
