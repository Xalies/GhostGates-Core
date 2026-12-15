import java.util.Properties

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
        buildConfig = true
        viewBinding = true
        resValues = true
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    // Release signing: from the environment (CI decodes the keystore from repository secrets), else from
    // Android/keystore.properties on this computer (git-ignored: storeFile, storePassword, keyAlias, keyPassword).
    // With neither, the release APK is left unsigned.
    val local = Properties().apply {
        val f = rootProject.file("keystore.properties")
        if (f.isFile) f.inputStream().use { load(it) }
    }
    fun signing(env: String, key: String) =
        System.getenv(env)?.takeIf { it.isNotBlank() } ?: local.getProperty(key)?.trim()?.takeIf { it.isNotEmpty() }
    val keystore = signing("GHOSTGATES_KEYSTORE", "storeFile")
    signingConfigs {
        if (keystore != null) create("release") {
            storeFile = file(keystore)
            storePassword = signing("GHOSTGATES_KEYSTORE_PASSWORD", "storePassword")
            keyAlias = signing("GHOSTGATES_KEY_ALIAS", "keyAlias")
            keyPassword = signing("GHOSTGATES_KEY_PASSWORD", "keyPassword")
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

// A local debug build or the full app must never pick up a previous Core release's tools.
if (!addons && android.buildTypes.getByName("release").signingConfig != null &&
    rootProject.file("../Goggles/out/core-updates/core.version").isFile) {
    val updates = layout.buildDirectory.dir("generated/coreUpdatesAssets")
    val copyCoreUpdates = tasks.register<Sync>("copyCoreUpdates") {
        from(rootProject.layout.projectDirectory.dir("../Goggles/out/core-updates")) {
            include("core.version", "wifi-panel", "wifi-row.so", "session.sh", "core-updater", "companion.sh")
            into("core-updates")
        }
        into(updates)
    }
    android.sourceSets.getByName("release").assets.directories.add(updates.get().asFile.absolutePath)
    tasks.matching { it.name == "mergeReleaseAssets" || it.name.contains("lint", ignoreCase = true) }.configureEach {
        dependsOn(copyCoreUpdates)
    }
}

val copyGogglesAssets = tasks.register<Sync>("copyGogglesAssets") {
    // the goggles binaries live in the Goggles folder's out
    // (GhostGates/Android -> ../Goggles/out)
    from(rootProject.layout.projectDirectory.dir("../Goggles/out")) {
        include("ghostgates", "ghostgates.sh", "ghostgateshook.so", "g3cap", "g3vidhook.so", "g3vid.sh", "ghostgates-avata-2.jpg")
    }
    from(rootProject.layout.projectDirectory.dir("../Goggles/fonts")) { include("OFL-Orbitron.txt") } // the licence of res/font/orbitron.ttf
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
