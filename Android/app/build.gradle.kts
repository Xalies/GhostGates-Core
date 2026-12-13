plugins {
    id("com.android.application")
}

// the version is the PC app's (PC/package.json), as in the release workflow
val ghostgatesVersion = Regex("\"version\": \"(\\d+)\\.(\\d+)\\.(\\d+)\"").find(rootProject.file("../PC/package.json").readText())!!
val (major, minor, patch) = ghostgatesVersion.groupValues.drop(1).map { it.toInt() }

// The add-ons (src/addons: more modes, point to point) make the full GhostGates. Without the folder this builds
// GhostGates Core, which installs beside it under its own app ID.
val addons = file("src/addons").isDirectory

android {
    namespace = "com.xalies.ghostgates"
    compileSdk = 35

    defaultConfig {
        applicationId = if (addons) "com.xalies.ghostgates" else "com.xalies.ghostgates.core"
        resValue("string", "app_name", if (addons) "GhostGates" else "GhostGates Core")
        minSdk = 26
        targetSdk = 35
        // a release build sets these from its tag (-PghostgatesVersionCode=... -PghostgatesVersionName=..., see .github/workflows)
        versionCode = (project.findProperty("ghostgatesVersionCode") as String?)?.toInt() ?: (major * 10000 + minor * 100 + patch)
        versionName = (project.findProperty("ghostgatesVersionName") as String?) ?: "$major.$minor.$patch"
    }

    buildFeatures {
        viewBinding = true
        resValues = true
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    // Release signing from the environment (CI decodes the keystore from repository secrets). Without
    // GHOSTGATES_KEYSTORE the release APK is left unsigned.
    val keystore = System.getenv("GHOSTGATES_KEYSTORE")?.takeIf { it.isNotBlank() }
    signingConfigs {
        if (keystore != null) create("release") {
            storeFile = file(keystore)
            storePassword = System.getenv("GHOSTGATES_KEYSTORE_PASSWORD")
            keyAlias = System.getenv("GHOSTGATES_KEY_ALIAS")
            keyPassword = System.getenv("GHOSTGATES_KEY_PASSWORD")
        }
    }

    buildTypes {
        debug {
            versionNameSuffix = "-debug"
        }
        release {
            if (keystore != null) signingConfig = signingConfigs.getByName("release")
            isMinifyEnabled = false
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"))
        }
    }

    sourceSets {
        getByName("main") {
            // Ignore the old generated directory even in an existing checkout. Both build types carry the
            // goggles programs (from the Goggles folder's out), so a debug build drives real goggles too.
            assets.directories.clear()
            assets.directories.add(layout.buildDirectory.dir("generated/gogglesAssets").get().asFile.absolutePath)
            if (addons) {
                java.directories.add("src/addons/java")
                res.directories.add("src/addons/res")
            }
        }
    }
}

val copyGogglesAssets = tasks.register<Sync>("copyGogglesAssets") {
    // the goggles binaries live in the Goggles folder's out
    // (GhostGates/Android -> ../Goggles/out)
    from(rootProject.layout.projectDirectory.dir("../Goggles/out")) {
        include("ghostgates", "ghostgates.sh", "ghostgateshook.so", "g3cap", "g3vidhook.so", "g3vid.sh")
    }
    into(layout.buildDirectory.dir("generated/gogglesAssets"))
}

// everything that reads the assets: merging them, and the release build's lint check (lintVital), which reads
// them too and fails the release build without this
tasks.matching { (it.name.startsWith("merge") && it.name.endsWith("Assets")) || it.name.contains("lint", ignoreCase = true) }.configureEach {
    dependsOn(copyGogglesAssets)
}

dependencies {
    implementation("com.google.android.material:material:1.12.0")
    implementation("androidx.appcompat:appcompat:1.7.0")
    implementation("androidx.constraintlayout:constraintlayout:2.2.1")
}
