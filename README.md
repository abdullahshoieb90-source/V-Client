# V-Client

![Build APK](https://github.com/abdullahshoieb90-source/V-Client/actions/workflows/build.yml/badge.svg)

**V-Client** is a launcher client for **Minecraft Bedrock Edition** on Android that runs the game
inside its **own isolated environment per profile** — the same "installation-free, fully sandboxed"
philosophy as [LeviLaunchroid](https://github.com/LiteLDev/LeviLaunchroid) — wrapped in a modern,
professional dark UI (violet / teal neon, inspired by the Sphynx client aesthetic).

> Every profile is a sealed sandbox: worlds, settings, caches and add-ons never leak between
> profiles, and each game version lives in its own runtime directory.

---

## Features

| Area | What V-Client does |
|---|---|
| 🧱 **Environment isolation** | Each profile owns its own directory tree (`games/<version>/`, `resource_packs/`, `behavior_packs/`, `skins/`, `cache/`). Deleting a profile wipes exactly that sandbox and nothing else. |
| 👤 **Multi-profile** | Create, rename, switch and delete profiles from a bottom sheet. Each profile pins its own game version and launch method. |
| 📦 **Version runtimes** | Lists the official Bedrock version manifest (Mojang `versionManifest.json`, with a community mirror as fallback). Import the **official APK** of any version into an isolated runtime: the APK is copied and its native `.so` libraries are extracted per-ABI. |
| 🚀 **Direct isolated launch** | Starts a V-Client-owned game Activity, loads the imported APK's native libraries in-process, and redirects the game's Java storage accessors to the selected profile. The official APK is never installed by V-Client. |
| 🧩 **Add-ons** | Import `.mcpack` / `.mcaddon` / `.zip` packs straight into the selected profile. Packs are classified automatically (resource / behavior / skins) from their `manifest.json`, and can be toggled on/off (prefix-rename trick — no data loss) or deleted. |
| 📋 **Session log** | A live monospace log of everything the client does (installs, launches, sandbox switches). |

## On-disk layout

```
<app filesDir>/vclient/
├── profiles.json                 # profile registry
├── profiles/<profileId>/
│   ├── profile.json              # metadata
│   ├── games/<versionId>/        # ISOLATED world/options/cache + vclient-sandbox.json
│   ├── resource_packs/           # active packs (disabled ones prefixed `.disabled-`)
│   ├── behavior_packs/
│   ├── skins/
│   └── cache/                    # clearable from Settings
├── runtimes/<versionId>/
│   ├── base.apk                  # official APK you imported
│   ├── lib/<abi>/*.so            # extracted native libraries
│   └── runtime.json
└── downloads/
```

## UI

Professional dark theme (`#0B0E17` base, violet `#8866FF` → teal `#4FE3C1` gradients),
Material 3 + Jetpack Compose:

- **Home** — profile hero card, gradient PLAY button, sandbox info, live session log
- **Versions** — stable/beta tabs, per-version install state chips
- **Add-ons** — pack list with enable/disable switches
- **Profile** — rename, pin version, launch method, cache wipe, full sandbox delete

## Requirements

- Android **9.0+** (API 28), ARM64 recommended
- A **legitimate copy of Minecraft Bedrock Edition** (Google Play) — V-Client never ships game files
- Android Studio (Ladybug or newer) to build

## ⬇️ Download the APK from GitHub Actions

Every push is built automatically by the **Build APK** workflow:

1. Open the [Actions tab](https://github.com/abdullahshoieb90-source/V-Client/actions) of this repo.
2. Click the latest **Build APK** run (green ✓).
3. Scroll down to **Artifacts** and download **`vclient-apk`**.
4. Unzip it → install `V-Client-<commit>-debug.apk` on your phone
   (enable "Install from unknown sources" when asked).

## Build locally

```bash
git clone <this repo>
cd V-Client
./gradlew assembleDebug        # or open in Android Studio and hit Run
```

(AGP 8.5.2 · Kotlin 1.9.25 · Compose BOM 2024.06.00 · Gradle 8.13 wrapper included.)

## Architecture

```
<repo root>/
├── minecraft/                    # Bedrock runtime module (port of LeviLaunchroid's)
└── app/
    └── src/main/java/com/vclient/app/
        ├── MainActivity.kt        # Compose shell: nav, sheets, pickers, install overlay
        ├── App.kt                 # ServiceLocator (manual DI)
        ├── data/
        │   ├── model/Models.kt    # Profile, VersionMeta, AddonPack, …
        │   ├── store/AppStorage.kt# the isolated directory layout (single source of truth)
        │   └── repo/
        │       ├── ProfileRepository.kt  # profiles.json CRUD
        │       ├── VersionRepository.kt  # Mojang Bedrock manifest
        │       ├── ApkImporter.kt        # APK → isolated runtime (+ ELF ABI check)
        │       ├── AddonManager.kt       # pack import / toggle / delete
        │       └── GameLauncher.kt       # direct in-process isolated launch
        ├── game/
        │   ├── GameRuntimeLoader.kt      # load imported APK .so files + assets
        │   └── MinecraftActivity.kt      # game Activity with profile storage paths
        └── ui/
            ├── theme/Theme.kt     # VColors palette, typography, shapes
            ├── components/VComponents.kt # VCard, VPrimaryButton, VChip, VLogo, …
            ├── screens/           # Home, Versions, Modules, Settings
            └── viewmodel/MainViewModel.kt
```

### The `:minecraft` module

A library module ported from [LeviLaunchroid](https://github.com/LiteLDev/LeviLaunchroid)
(namespace `com.mojang.minecraftpe`). It contains the Java stub implementations of the
Microsoft/Xbox classes that a Minecraft Bedroid process resolves at runtime — Xbox
Identity Provider, Xbox Live people-hub services, Microsoft telemetry
(`com.microsoft.applications.events`), FCM notification service, billing activity,
XAL browser stack, FMOD/audio glue and the in-game `com.mojang.minecraftpe` service
shims. The launcher links it into the in-process game Activity so the imported native
runtime can resolve those Microsoft dependencies against the stubs instead of the real SDKs.

> Note: `res/layout/iconfont_toggle_btn_view.xml` references
> `@color/common_button_textcolor`, which is provided **transitively** by the
> Play-services resources pulled in through `firebase-messaging` (as in the original
> LeviLaunchroid build) — keep that dependency if you touch this module.

## Roadmap (v0.2+)

- [ ] Optional native filesystem hook for engines that bypass the Java storage accessors
      (the direct runtime Activity and profile-specific Java paths are now in place)
- [ ] Direct version downloads via signed URLs from the version detail JSON
- [ ] Multiple Xbox/Microsoft accounts per profile
- [ ] World backup / export to `.mcworld`

## License

Project scaffold is provided as-is for personal use. Minecraft and Minecraft Bedrock are
trademarks of Mojang/Microsoft — this project is not affiliated with or endorsed by them.
