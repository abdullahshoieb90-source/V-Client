# V Client built-in native modules (Hitbox, Nametag, Fullbright, NoFog,
# Fog Color, Inventory HUD, Armor HUD, Crosshair, Keystrokes, Ping Counter,
# Arrow Counter, Totem Counter, Reach Counter, AutoSprint,
# ChestStealer, AutoArmor and InvHelper).
#
# Vendored from the BedrockToolsPlus project and built against the in-tree
# preloader, so the modules ship inside the launcher APK and are loaded by
# the preloader like any other native mod (see BuiltInMod.java on the Java
# side for the load path).
cmake_minimum_required(VERSION 3.22)
project(vmods LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(VMODS_SOURCES
        main.cpp
        src/config/ConfigManager.cpp
        src/core/Api.cpp
        src/core/GameHooks.cpp
        src/core/InventoryAccess.cpp
        src/core/Runtime.cpp
        src/core/events/Events.cpp
        src/core/memory/Signatures.cpp
        src/launcher/ExternalButtonRefresh.cpp
        src/launcher/KeyInjection.cpp
        src/launcher/ModuleMenu.cpp
        src/modules/ModuleRegistry.cpp
        src/modules/hud/armorhud.cpp
        src/modules/hud/crosshair.cpp
        src/modules/hud/huditems.cpp
        src/modules/hud/inventoryhud.cpp
        src/modules/hud/keystrokes.cpp
        src/modules/hud/pingcounter.cpp
        src/modules/hud/arrowcounter.cpp
        src/modules/hud/totemcounter.cpp
        src/modules/hud/reachcounter.cpp
        src/modules/player/autosprint.cpp
        src/modules/player/cheststealer.cpp
        src/modules/player/autoarmor.cpp
        src/modules/player/inventorymanager.cpp
        src/modules/visual/hitbox.cpp
        src/modules/visual/nametag.cpp
        src/modules/visual/fullbright.cpp
        src/modules/visual/nofog.cpp
        src/modules/visual/fogcolor.cpp
)

add_library(vmods SHARED ${VMODS_SOURCES})

target_include_directories(vmods
        PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)

# preloader (in-tree) exposes the pl::* SDK headers and the runtime the mod
# links against; nlohmann_json is made available by the preloader target's
# FetchContent step. EnTT is header-only and used by the vendored SDK
# wrappers (bedrocktools/sdk/input/MoveInput.hpp).
include(FetchContent)
FetchContent_Declare(
        entt
        GIT_REPOSITORY https://github.com/skypjack/entt.git
        GIT_TAG v3.15.0
)
set(ENTT_BUILD_TESTING OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(entt)

target_link_libraries(vmods
        PRIVATE
        preloader
        nlohmann_json::nlohmann_json
        EnTT::EnTT)

find_library(log-lib log REQUIRED)
find_library(egl-lib EGL REQUIRED)
find_library(glesv3-lib GLESv3 REQUIRED)
target_link_libraries(vmods PRIVATE ${log-lib} ${egl-lib} ${glesv3-lib})

if(ANDROID)
    target_compile_options(vmods PRIVATE
            $<$<COMPILE_LANG_AND_ID:CXX,Clang,GNU>:-fvisibility=hidden -fvisibility-inlines-hidden -fno-rtti>)
    target_link_options(vmods PRIVATE
            -Wl,--gc-sections -Wl,-z,max-page-size=16384)
endif()
