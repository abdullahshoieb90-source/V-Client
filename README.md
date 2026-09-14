<div align="center">

<img src="docs/public/appicon.png" alt="V Client" width="128" />

# V Client

![Banner](https://capsule-render.vercel.app/api?type=Waving&color=timeGradient&height=220&section=header&text=V%20Client&fontSize=88&animation=fadeIn&fontAlignY=38&desc=A%20lightweight%20Android%20launcher%20for%20Minecraft%3A%20Bedrock%20Edition&descAlignY=60)

**A lightweight, open-source Android launcher for Minecraft: Bedrock Edition**

[![Release](https://img.shields.io/github/v/release/LiteLDev/LeviLaunchroid?style=flat-square&color=blue)](https://github.com/LiteLDev/LeviLaunchroid/releases)
[![Downloads](https://img.shields.io/github/downloads/LiteLDev/LeviLaunchroid/total.svg?style=flat-square)](https://github.com/LiteLDev/LeviLaunchroid/releases)
[![License: Apache 2.0](https://img.shields.io/github/license/LiteLDev/LeviLaunchroid?style=flat-square)](LICENSE)
[![Issues](https://img.shields.io/github/issues/LiteLDev/LeviLaunchroid?style=flat-square&color=red)](https://github.com/LiteLDev/LeviLaunchroid/issues)
[![Docs](https://img.shields.io/badge/docs-levilaunchroid.levimc.org-6c5ce7?style=flat-square)](https://levilaunchroid.levimc.org)
[![Android](https://img.shields.io/badge/Android-9.0%2B%20%2F%20arm64--v8a-green?style=flat-square&logo=android)](#requirements)

</div>

---

## What is V Client?

V Client runs your **official** Minecraft: Bedrock Edition installation without a second install step: import the game APK, keep several versions side by side with fully separated data, switch between Xbox accounts, organize worlds and packs, and launch straight into a server, a Realm or a world.

It is built for legitimate players. The launcher never ships Minecraft, does not provide a license, and validates that a licensed copy from Google Play is present. Native mods are an optional extension point — most users never touch them.

**Not the same thing as a mod loader.** Mods that do run native code are loaded through the in-tree *Preloader*, which is also a public SDK for third-party mod authors (see [Writing native mods](#writing-native-mods)).

---

## Features

### Launcher

| Area | What you get |
| --- | --- |
| **Game import** | Import the official Minecraft APK and launch it directly — no reinstall, no duplicate game data. |
| **Versions & instances** | Keep several Minecraft setups in parallel. Version isolation separates data per instance, so an experiment never touches your main world collection. |
| **Content management** | Browse, import, export and back up worlds, resource packs and launcher data from one redesigned screen, including a custom flat-world editor. |
| **Xbox accounts** | Store multiple Microsoft/Xbox accounts and pick the identity the game starts with. |
| **Quick Launch** | Fire `minecraft:` URI actions to open a game screen, connect to or add a server, join a Realm, load a local world, or run a slash command. |
| **Background play** | A foreground service keeps the Minecraft runtime at foreground priority while the launcher is backgrounded. |
| **Catalog & mod scanning** | Download mods from a built-in external catalog, or scan storage and select which detected mods to add. |
| **News & changelog** | In-app release notes and a news inbox, backed by `resources/launcher/*.json`, with optional push notifications. |
| **Comfort** | Light and dark themes, personalized layout options, improved gyroscope controls, and a UI translated into 10 languages. |
| **Diagnostics** | Launch failures surface a readable log, and crashes are reported through Firebase Crashlytics with native symbols. |

### Built-in game modules

The APK ships a curated set of native modules, registered with the Preloader like any other mod, so every one of them is toggled and configured from the in-game mod menu. Per-version settings persist in the module's `config.json`.

| Module | Behaviour |
| --- | --- |
| Hitbox | Configurable actor hitbox rendering (client-side, visual only). |
| Nametag | Shows your own nametag in third-person view. |
| Fullbright | Maxes out the light level everywhere. |
| NoFog | Pushes fog range out and zeroes density for clear long-distance visibility. |
| Fog Color | Tints world fog — solid color or animated rainbow. |
| Inventory HUD | 27-slot inventory grid on the HUD with stack counts and durability bars. |
| Armor HUD | Armor and offhand on the HUD with durability numbers and a horizontal layout. |
| Crosshair | Custom shapes, colors, size, outline, RGB animation and a hit indicator. |
| Keystrokes | W/A/S/D, jump, sneak, LMB/RMB state with mouse CPS counters. |
| Ping Counter | Current server ping, with an optional background box. |
| Arrow Counter / Totem Counter | Items carried in the main inventory plus offhand, without double counting. |
| Reach Counter | Reach distance of your last attack. |
| AutoSprint | Holds the native sprint input for you. |

Sources and provenance: [`app/src/main/cpp/vmods/README.md`](app/src/main/cpp/vmods/README.md).

---

## Requirements

- **Android:** 9.0 (API 28) or later — target SDK 35, compiled against API 36.
- **ABI:** `arm64-v8a` only.
- **RAM / storage:** 1 GB free RAM and 2 GB free storage minimum; 3 GB / 5 GB recommended when several instances and large worlds are involved.
- **Game:** a licensed Minecraft Bedrock Edition installation from Google Play. Versions older than **1.21.80** are rejected; the runtime adapters currently cover the 1.21.110 → 1.21.130 package layouts.
- **Network:** required for license checks, Xbox sign-in, catalog downloads and the news feed.

V Client is not affiliated with Mojang or Microsoft, and it does not replace owning the game.

---

## Install

1. Download the latest APK from the [Releases page](https://github.com/LiteLDev/LeviLaunchroid/releases).
2. Install the official Minecraft Bedrock Edition app from Google Play first — the launcher needs it as its game source.
3. Install the V Client APK, allowing "install unknown apps" for the browser or file manager you used.
4. Open V Client, accept the agreement, and grant the storage permissions it requests.
5. Pick a version (enable version isolation for imported versions whose data should stay separate) and press **Launch**.

Prefer a development build? Every push and pull request produces a debug APK in the [Actions runs](https://github.com/LiteLDev/LeviLaunchroid/actions) under the `vclient-apk` artifact (kept for 30 days).

If the game refuses to start, open the launch log from the failure screen before changing settings, then check [Compatibility and FAQ](https://levilaunchroid.levimc.org/guide/compatibility).

---

## Documentation

Published docs live at **[levilaunchroid.levimc.org](https://levilaunchroid.levimc.org)** and in [`docs/`](docs) in this repository (VitePress, English plus 简体中文).

| Start here | |
| --- | --- |
| [Getting Started](docs/guide/getting-started.md) | Install, prepare Minecraft, choose a version, launch. |
| [Features](docs/guide/features.md) | Isolation, content management, accounts, Quick Launch, native modules. |
| [Compatibility & FAQ](docs/guide/compatibility.md) | Devices, Minecraft versions, storage migration, module safety. |
| [Native Mod Quick Start](docs/guide/developer.md) | Package layout, `manifest.json`, lifecycle, Mod Menu, config. |
| [Build from Source](docs/guide/build.md) | Toolchain and Gradle commands. |
| [Preloader API reference](docs/api/mod.md) | Mod entry, Mod Menu, config, input, hooks, signatures, patches. |
| [Privacy policy](docs/privacy-policy.md) | What the app collects and why. |
| [Release content workflow](docs/RELEASE_CONTENT.md) | Changelog and news JSON, version tags, publishing. |

---

## Repository layout

```text
app/                  Launcher module (Kotlin/Java UI + native preloader, vmods, libHttpClient)
minecraft/            Microsoft/Xbox and PlayFab auth library used for account sign-in
docs/                 VitePress documentation site (guide, API reference, zh-CN mirror)
examples/             Reference native mods: full-cpp-mod and mod-menu-api
resources/            Bundled launcher data: changelog.json, news.json, mod_catalog.json, preloader rules
scripts/              CI helpers: release-content validation, news publishing, release notes
.github/workflows/    build.yml — debug APK build on every push, PR and manual run
```

Gradle root is `VClient` with the `:app` and `:minecraft` modules. `versionName` is declared in `app/build.gradle`, and `versionCode` is generated from the build timestamp.

---

## Building from source

**Toolchain:** Git · Android Studio · JDK 21 · Android SDK platform 36 with build-tools 36.0.0 · NDK `28.2.13676358` · CMake 3.22.1 · Python 3 for the helper scripts.

```bash
git clone https://github.com/LiteLDev/LeviLaunchroid.git
cd LeviLaunchroid
./gradlew assembleDebug          # Windows: .\gradlew.bat assembleDebug
```

The debug APK lands in `app/build/outputs/apk/debug/`. Install it on a device or emulator (API 28+, arm64) that already has Minecraft installed.

### Native dependencies

`app/src/main/cpp/libHttpClient/` vendors libHttpClient without its zlib submodule. Fetch the pinned revision before a local native build (CI does this for you):

```bash
external_dir="app/src/main/cpp/libHttpClient/External"
git init -q "$external_dir/zlib"
git -C "$external_dir/zlib" remote add origin https://github.com/madler/zlib.git
git -C "$external_dir/zlib" fetch --depth 1 origin 09155eaa2f9270dc4ed1fa13e2b4b2613e6e4851
git -C "$external_dir/zlib" checkout --detach FETCH_HEAD
```

### Optional local configuration

Both files are git-ignored:

| Key | Where | Effect |
| --- | --- | --- |
| `curseforge.api_key` | `local.properties` (or `-Pcurseforge.api_key=...`) | Enables the in-app CurseForge mod catalog. Without it the catalog stays empty. |
| `firebase.crashlytics.symbolUpload` | `local.properties` | Set to `false` to skip native symbol uploads. |

`app/google-services.json` is required by the Google Services plugin. If you do not have the project's Firebase config, drop in a placeholder file with the `org.vclient.launcher` package name and disable symbol uploads — the app builds and runs, without analytics or push.

### Variants and checks

- `assembleDebug`, `assembleRelease`, `assembleBeta` — the beta variant uses the "V Client Beta" label and `IS_BETA` build flag.
- Documentation changes should at least pass the VitePress build from `docs/`.
- Release content changes must pass `python3 scripts/validate_release_content.py`.

---

## Writing native mods

Native mods are plain `.so` libraries plus a `manifest.json`, loaded by the Preloader at game start. The public SDK is published in [LiteLDev/preloader-android](https://github.com/LiteLDev/preloader-android); standalone projects should start from the [mod template](https://github.com/QYCottage/levilauncher-android-mod-template).

- **In-repo reference implementation:** [`examples/full-cpp-mod`](examples/full-cpp-mod) — lifecycle registration, typed config, Mod Menu integration, Android packaging and `.levipack` output.
- **Mod Menu example:** [`examples/mod-menu-api`](examples/mod-menu-api).

```bash
./examples/full-cpp-mod/build.ps1 -Clean     # Windows
```

produces `examples/full-cpp-mod/dist/arm64-v8a/full-cpp-mod.levipack`, which you import through the launcher or unpack into the native mod directory.

The directory name is the runtime mod id — keep it stable after release, since paths, Mod Menu ownership and persisted user state are derived from it. API reference: [Mod entry](docs/api/mod.md) · [Mod Menu](docs/api/mod-menu.md) · [Config](docs/api/config.md) · [Input](docs/api/input.md) · [Hook](docs/api/hook.md) · [Signature](docs/api/signature.md) · [Patch](docs/api/patch.md) · [Memory hook macros](docs/api/memory-hook-macros.md) · [Types and macros](docs/api/types-and-macros.md).

---

## Contributing

Contributions are welcome — bug fixes, translations, mod SDK improvements and documentation.

- Keep commits small and focused; one feature or fix per commit, with an imperative subject such as `Fix memory leak in version manager`.
- Follow the existing Kotlin/Java and C++ style in the touched area; prefer clear, modular code over broad rewrites.
- Build the app and test the changed flow on a device before opening a pull request. Add a short note for documentation-only changes.
- Update docs with behavior changes: user-facing flows in `docs/guide/`, new or changed Preloader APIs in `docs/api/` (and their `docs/zh-CN/` counterparts), release notes in `resources/launcher/changelog.json`.
- New features that affect the UI benefit from a screenshot or a short video in the PR description.

Please keep the tone respectful and constructive; see the Code of Conduct expectations in the org profile.

---

## Terms of use

**Allowed:** personal gameplay and testing, educational content, forks and derivative projects, and redistribution — all provided the Apache License 2.0 terms are met.

**Not allowed:** claiming V Client or the LeviMC work as your own, or using the launcher to violate Mojang or Microsoft user agreements.

> **Disclaimer:** the authors and contributors are not responsible for bans, data loss, or damage arising from use of this software. Native modules execute code inside the game process — install only what you trust, and try it on an isolated version first. Back up worlds outside app storage.

Licensed under **Apache License 2.0** — see [LICENSE](LICENSE). Not affiliated with or endorsed by Mojang Studios or Microsoft. Minecraft is a trademark of Mojang Synergies AB.

---

## Credits & support

- **LeviMC / LiteLDev** — project maintenance and infrastructure.
- **[BedrockToolsPlus](https://github.com/abdullahshoieb90-source/BedrockToolsPlus-)** and **[BedrockTools](https://github.com/QYCottage/BedrockTools)** — the built-in native modules vendored into `app/src/main/cpp/vmods`.
- **[libHttpClient](https://github.com/microsoft/libHttpClient)** and **OpenSSL** — native HTTP and TLS stack in `app/src/main/cpp`.
- **All [contributors](https://github.com/LiteLDev/LeviLaunchroid/graphs/contributors)** who keep improving the launcher.

**Issues:** [GitHub Issues](https://github.com/LiteLDev/LeviLaunchroid/issues) · **Docs:** [levilaunchroid.levimc.org](https://levilaunchroid.levimc.org) · **Contact:** contact@levimc.org

<div align="center">

**Made with ❤️ by the LeviMC Community**

</div>
