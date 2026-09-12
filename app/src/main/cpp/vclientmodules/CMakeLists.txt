cmake_minimum_required(VERSION 3.22)
project(vclientmodules LANGUAGES CXX)

# V-Client's inbuilt native mod (Hitbox, Crosshair, Inventory HUD, Armor,
# CommentKey and Command Hotkey). Ported from BedrockToolsPlus, which is
# GPL-3.0 licensed; see vclientmodules/README.md for the provenance and
# LICENSE.md for the license text that governs this directory.
#
# The library is a normal preloader native mod: it exports
# PLGetModRegistration() and talks to the launcher through <pl/ModMenu.hpp>.
# Gradle builds it next to the preloader and packages it into the APK; the
# launcher then installs it into its private mod root and loads it before the
# game starts (see core/mods/inbuilt/InbuiltNativeMod.java).

if(NOT ANDROID)
    message(STATUS
            "vclientmodules is an Android native mod target; skipping it in a "
            "non-Android configure.")
    return()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(VCLIENT_MODS_SOURCES
        src/main.cpp
        src/config/ConfigManager.cpp
        src/core/Api.cpp
        src/core/GameHooks.cpp
        src/core/InventoryAccess.cpp
        src/core/Runtime.cpp
        src/core/events/Events.cpp
        src/core/memory/Signatures.cpp
        src/launcher/ExternalButtonRefresh.cpp
        src/launcher/ModuleMenu.cpp
        src/modules/ModuleRegistry.cpp
        src/modules/hud/armorhud.cpp
        src/modules/hud/crosshair.cpp
        src/modules/hud/huditems.cpp
        src/modules/hud/inventoryhud.cpp
        src/modules/misc/commandhotkey.cpp
        src/modules/misc/commentkey.cpp
        src/modules/visual/hitbox.cpp)

add_library(vclientmodules SHARED ${VCLIENT_MODS_SOURCES})

target_include_directories(vclientmodules PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src")

# The mod reads the game's entity registry through EnTT to resolve the local
# player's inventory component, exactly like the upstream mod does. EnTT is
# header-only here: only its single header is needed, so the release archive
# is fetched and its single_include directory is used directly (running EnTT's
# own CMake build would also build its tests and docs).
include(FetchContent)
FetchContent_Declare(
        entt
        URL https://github.com/skypjack/entt/archive/refs/tags/v3.16.0.tar.gz
        URL_HASH SHA256=7d7b4037b737992342049ffab14f22fa10243e01664f8c3a0657aa247ac52f71)
FetchContent_Populate(entt)
target_include_directories(vclientmodules SYSTEM PRIVATE "${entt_SOURCE_DIR}/single_include")

# nlohmann_json backs config.json. The preloader already fetches it in the same
# build, so reuse that target and only fetch it for a standalone configure.
if(NOT TARGET nlohmann_json::nlohmann_json)
    FetchContent_Declare(
            nlohmann_json
            GIT_REPOSITORY https://github.com/nlohmann/json.git
            GIT_TAG v3.11.3)
    set(JSON_BuildTests OFF CACHE BOOL "Disable nlohmann_json tests" FORCE)
    set(JSON_Install OFF CACHE BOOL "Disable nlohmann_json install rules" FORCE)
    FetchContent_MakeAvailable(nlohmann_json)
endif()
target_link_libraries(vclientmodules PRIVATE nlohmann_json::nlohmann_json)

# The preloader target provides the pl/ headers and the exported symbols. A
# standalone configure (this directory only) has no such target, so fall back
# to the sibling checkout and let the symbols resolve against the preloader
# that is already loaded in the process at runtime.
if(TARGET preloader)
    target_link_libraries(vclientmodules PRIVATE preloader)
else()
    target_include_directories(vclientmodules PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/../preloader/include")
    target_link_options(vclientmodules PRIVATE
            "-Wl,--unresolved-symbols=ignore-all")
endif()

find_library(VCLIENT_MODS_LOG_LIB log)
find_library(VCLIENT_MODS_ANDROID_LIB android)
find_library(VCLIENT_MODS_EGL_LIB EGL)
find_library(VCLIENT_MODS_GLES_LIB GLESv3)

foreach(lib VCLIENT_MODS_LOG_LIB VCLIENT_MODS_ANDROID_LIB VCLIENT_MODS_EGL_LIB VCLIENT_MODS_GLES_LIB)
    if(${lib})
        target_link_libraries(vclientmodules PRIVATE "${${lib}}")
    endif()
endforeach()

target_compile_options(vclientmodules PRIVATE
        $<$<COMPILE_LANG_AND_ID:CXX,Clang,GNU>:-Wall -Wextra -fvisibility=hidden -fvisibility-inlines-hidden>)

set_target_properties(vclientmodules PROPERTIES OUTPUT_NAME "vclientmodules")
