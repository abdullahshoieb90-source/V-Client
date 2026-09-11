plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.vclient.app"
    compileSdk = 34

    defaultConfig {
        applicationId = "com.vclient.app"
        minSdk = 28
        targetSdk = 34
        versionCode = 1
        versionName = "0.1.0"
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

    kotlinOptions {
        jvmTarget = "17"
    }

    buildFeatures {
        compose = true
    }

    // Keep launcher-provided native support libraries (for example
    // libmaesdk.so and libPlayFabMultiplayer.so) in the APK. The game engine
    // libraries themselves are still imported from the user's official APK.
    sourceSets["main"].jniLibs.srcDir("src/main/jniLibs")

    // The :minecraft module pulls in httpclient/httpcore (+ spongycastle, ...),
    // whose JARs all ship their own META-INF/{DEPENDENCIES,LICENSE,NOTICE,...}
    // files — pick the first copy instead of failing the APK resource merge
    // (same approach as LeviLaunchroid's app module).
    packaging {
        jniLibs {
            useLegacyPackaging = true
        }
        resources {
            pickFirsts += listOf(
                "META-INF/DEPENDENCIES",
                "META-INF/LICENSE",
                "META-INF/LICENSE.txt",
                "META-INF/NOTICE",
                "META-INF/NOTICE.txt",
                "META-INF/INDEX.LIST",
                "META-INF/AL2.0",
                "META-INF/LGPL2.1",
                "META-INF/ASL2.0"
            )
        }
    }

    composeOptions {
        kotlinCompilerExtensionVersion = "1.5.15"
    }
}

dependencies {
    // Minecraft Bedrock runtime module (ported from LeviLaunchroid)
    implementation(project(":minecraft"))

    // The app's game Activity subclasses com.mojang.minecraftpe.MainActivity,
    // whose supertype com.google.androidgamesdk.GameActivity extends
    // AppCompatActivity. Kotlin needs that whole supertype closure on the
    // compile classpath of :app (games-activity comes from :minecraft via api;
    // appcompat and its transitives are added here, mirroring LeviLaunchroid).
    implementation("androidx.appcompat:appcompat:1.6.1")

    val composeBom = platform("androidx.compose:compose-bom:2024.06.00")
    implementation(composeBom)

    implementation("androidx.core:core-ktx:1.13.1")
    implementation("androidx.lifecycle:lifecycle-runtime-ktx:2.8.3")
    implementation("androidx.lifecycle:lifecycle-viewmodel-compose:2.8.3")
    implementation("androidx.activity:activity-compose:1.9.0")

    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.ui:ui-graphics")
    implementation("androidx.compose.ui:ui-tooling-preview")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.material:material-icons-extended")

    debugImplementation("androidx.compose.ui:ui-tooling")
}
