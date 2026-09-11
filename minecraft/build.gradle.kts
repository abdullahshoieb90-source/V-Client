// Minecraft Bedrock runtime module.
//
// Ported from LiteLDev/LeviLaunchroid (github.com/LiteLDev/LeviLaunchroid, `minecraft/` module).
// Contains stub implementations of the Microsoft/Xbox Java classes that Minecraft Bedrock
// Edition requires at runtime (Xbox IDP, Xbox Live services, telemetry, FCM, billing,
// FMOD glue, ...). The launcher exposes these to the in-process game Activity so the
// imported runtime resolves the game's Microsoft dependencies against them.
//
// V-Client adaptations vs. the original LeviLaunchroid build:
//   * compileSdk 36 -> 34 (matches V-Client / AGP 8.5.2)
//   * minSdk 26 -> 28 (matches the V-Client app)
//   * Java 21 -> 17
//   * version-catalog (libs.*) references replaced with explicit versions
//   * kapt + room-compiler dropped: the checked-in *_Dao_Impl / *_Database_Impl classes are
//     plain Java (Room annotations were stripped during decompilation), so the Room
//     annotation processor has nothing to generate — room-runtime is enough.
plugins {
    id("com.android.library")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.mojang.minecraftpe"
    compileSdk = 34

    defaultConfig {
        minSdk = 28
        consumerProguardFiles("consumer-rules.pro")
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            proguardFiles(
                getDefaultProguardFile("proguard-android-optimize.txt"),
                "proguard-rules.pro"
            )
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    packaging {
        resources {
            excludes += listOf(
                "META-INF/AL2.0",
                "META-INF/LGPL2.1",
                "META-INF/DEPENDENCIES",
                "META-INF/LICENSE",
                "META-INF/LICENSE.txt",
                "META-INF/license.txt",
                "META-INF/NOTICE",
                "META-INF/NOTICE.txt",
                "META-INF/notice.txt",
                "META-INF/ASL2.0",
                "META-INF/INDEX.LIST",
                "META-INF/*.kotlin_module"
            )
        }
    }
}

dependencies {
    // Room runtime API only (generated impl classes are checked in)
    implementation("androidx.room:room-runtime:2.6.1")
    implementation("androidx.sqlite:sqlite-framework:2.4.0")

    // AndroidX core UI / activity / fragment / lifecycle
    implementation("androidx.annotation:annotation:1.8.2")
    implementation("androidx.appcompat:appcompat:1.6.1")
    implementation("androidx.activity:activity-ktx:1.9.2")
    implementation("androidx.browser:browser:1.8.0")
    implementation("androidx.core:core-ktx:1.13.1")
    implementation("androidx.core:core-splashscreen:1.0.1")
    implementation("androidx.documentfile:documentfile:1.1.0")
    implementation("androidx.fragment:fragment-ktx:1.6.2")
    implementation("androidx.lifecycle:lifecycle-viewmodel-ktx:2.8.7")
    implementation("androidx.lifecycle:lifecycle-runtime-ktx:2.8.7")
    implementation("androidx.lifecycle:lifecycle-livedata-ktx:2.8.7")
    implementation("androidx.lifecycle:lifecycle-extensions:2.2.0")
    implementation("androidx.loader:loader:1.1.0")
    implementation("androidx.preference:preference-ktx:1.2.1")

    // Google
    implementation("com.google.android.material:material:1.11.0")
    // GameActivity is exposed to the app module: com.vclient.app.game.MinecraftActivity
    // subclasses com.mojang.minecraftpe.MainActivity, whose supertype is
    // com.google.androidgamesdk.GameActivity, so the Kotlin compiler in :app must see
    // this AAR on its compile classpath (api, not implementation).
    api("androidx.games:games-activity:4.0.0")
    implementation("com.google.firebase:firebase-messaging:25.0.1")
    implementation("com.google.firebase:firebase-iid:21.1.0")
    implementation("com.android.billingclient:billing:7.0.0")

    // Crypto
    implementation("com.madgag.spongycastle:core:1.54.0.0")
    implementation("com.madgag.spongycastle:prov:1.54.0.0")
    implementation("com.madgag.spongycastle:pkix:1.54.0.0")
    implementation("org.conscrypt:conscrypt-android:2.5.3")

    // Networking / serialization
    implementation("com.squareup.okhttp3:okhttp:4.12.0")
    implementation("org.apache.httpcomponents:httpclient:4.5.14")
    implementation("com.google.code.gson:gson:2.10.1")
    implementation("org.simpleframework:simple-xml:2.7.1")
    implementation("org.jetbrains:annotations:26.0.2-1")
}
