# V Client built-in native modules (Hitbox, Inventory HUD, Armor HUD, Cape
# Physics).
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
        src/launcher/ModuleMenu.cpp
        src/modules/ModuleRegistry.cpp
        src/modules/hud/armorhud.cpp
        src/modules/hud/crosshair.cpp
        src/modules/hud/huditems.cpp
        src/modules/hud/inventoryhud.cpp
        src/modules/visual/capephysics.cpp
        src/modules/visual/hitbox.cpp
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

# Cape Physics writes the game's own cape vertex array. Whether that is allowed
# at all is a build decision rather than a user one: an APK that a player
# downloads should not contain an unverified writer, while a debug build has to
# be able to prove the array is found and driven correctly before the flag is
# flipped for a release. Debug builds get writes; any other build type is opt-in
# with -DVCLIENT_CAPE_PHYSICS_WRITES=ON.
option(VCLIENT_CAPE_PHYSICS_WRITES
        "Let the Cape Physics module write into the game's cape vertex array" OFF)
if(VCLIENT_CAPE_PHYSICS_WRITES OR CMAKE_BUILD_TYPE STREQUAL "Debug")
    target_compile_definitions(vmods PRIVATE VCLIENT_CAPE_PHYSICS_WRITES=1)
    message(STATUS "vmods: Cape Physics vertex writes ENABLED")
else()
    message(STATUS "vmods: Cape Physics runs in preview mode (no vertex writes)")
endif()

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
