#include "Runtime.hpp"
#include "GameHooks.hpp"
#include "config/ConfigManager.hpp"
#include "launcher/ExternalButtonRefresh.hpp"
#include "launcher/ModuleMenu.hpp"
#include "modules/ModuleRegistry.hpp"
#include "core/memory/Hooks.hpp"
#include <bedrocktools/events/EventBus.hpp>
#include <bedrocktools/memory/Signatures.hpp>
#include <pl/Input.hpp>
#include <pl/ModMenu.hpp>
#include <atomic>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <mutex>
#include <unistd.h>

namespace bedrocktools::core {
namespace {
std::atomic_bool enabled = false;
std::atomic_bool resolved = false;
std::atomic_bool installed = false;
std::mutex resolveMutex;
std::mutex installMutex;
thread_local bool resolvingFromDlopen = false;
void* (*dlopenOriginal)(const char*, int) = nullptr;
bedrocktools::hooks::Handle dlopenHook = nullptr;
void* (*androidDlopenExtOriginal)(const char*, int, const void*) = nullptr;
bedrocktools::hooks::Handle androidDlopenExtHook = nullptr;
bool eventsWired = false;
int containerDepth = 0;
int chatDepth = 0;

class ResolveGuard {
public:
    ResolveGuard() : mPrevious(resolvingFromDlopen) { resolvingFromDlopen = true; }
    ~ResolveGuard() { resolvingFromDlopen = mPrevious; }
private:
    bool mPrevious;
};

bool observesMinecraft(const char* filename) {
    return filename && std::strstr(filename, "libminecraftpe.so") != nullptr && !resolvingFromDlopen;
}

void* dlopenDetour(const char* filename, int flags) {
    void* handle = dlopenOriginal ? dlopenOriginal(filename, flags) : nullptr;
    if (handle && observesMinecraft(filename)) Runtime::get().minecraftLoaded();
    return handle;
}

// V Client loads Minecraft's own libraries from Java, and ART goes through
// android_dlopen_ext rather than dlopen, so watching dlopen alone would miss
// the moment libminecraftpe.so lands in the process.
void* androidDlopenExtDetour(const char* filename, int flags, const void* info) {
    void* handle = androidDlopenExtOriginal ? androidDlopenExtOriginal(filename, flags, info) : nullptr;
    if (handle && observesMinecraft(filename)) Runtime::get().minecraftLoaded();
    return handle;
}

// The launcher tears native mods down (ModManager.disableAndUnloadLoadedMods()) when the
// Minecraft activity is destroyed, and the preloader's input-callback registry is append-only:
// the key/mouse/touch callbacks this mod installs stay in libpreloader for the rest of the
// process. Without an extra reference, the dlclose there would unmap the code those callbacks
// point at, and the next tap in the launcher would jump into unmapped memory. Holding our own
// dlopen reference makes that dlclose a no-op for this library, which is the correct lifetime
// for an inbuilt mod: it is never removed while the process lives.
void pinLibrary() {
    static void* handle = [] {
        Dl_info info{};
        if (dladdr(reinterpret_cast<void*>(&pinLibrary), &info) == 0 || !info.dli_fname) return static_cast<void*>(nullptr);
        return dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD);
    }();
    (void)handle;
}

// Takes the launcher-side registration down before the library could be unloaded: every module
// stops drawing (its onDisable clears its overlay layer) and is unregistered, which also drops
// the buttons and the onToggle/onConfigChanged/onKeybind callbacks the preloader holds. The game
// hooks stay installed; a later enable() re-registers the modules from the persisted config.
void unregisterModulesFromLauncher() {
    for (auto* module : ModuleRegistry::get().modules()) {
        module->setMasterEnabled(false);
        pl::modmenu::unregisterModule(module->moduleId);
    }
}
}

Runtime& Runtime::get() {
    static Runtime runtime;
    return runtime;
}

const std::filesystem::path& Runtime::resourceDirectory() const noexcept {
    return mResourceDirectory;
}

bool Runtime::launcherContext() const {
    int fd = open("/proc/self/cmdline", O_RDONLY);
    if (fd < 0) return false;
    char command[256]{};
    const auto size = read(fd, command, sizeof(command) - 1);
    close(fd);
    if (size <= 0) return false;
    return std::strcmp(command, "org.vclient.launcher") == 0
        || std::strcmp(command, "org.vclient.launcher:minecraft") == 0
        || std::strcmp(command, "org.levimc.launcher") == 0
        || std::strcmp(command, "org.levimc.launcher:minecraft") == 0
        || std::strcmp(command, "com.mojang.minecraftpe") == 0;
}

bool Runtime::resolveSignatures() {
    std::lock_guard lock(resolveMutex);
    if (resolved.load(std::memory_order_acquire)) return true;
    ResolveGuard guard;
    const bool ok = bedrocktools::memory::resolveAll("libminecraftpe.so");
    resolved.store(ok, std::memory_order_release);
    return ok;
}

void Runtime::wireEvents() {
    if (eventsWired) return;
    eventsWired = true;
    using namespace bedrocktools::events;
    bus().subscribe<FrameEvent>([](auto&) { ModuleRegistry::get().onFrame(); });
    bus().subscribe<MouseInputEvent>([](auto& event) {
        if (ModuleRegistry::get().onMouseEvent(event.button, event.down)) event.cancel();
    });
    bus().subscribe<ScreenStateEvent>([](auto& event) {
        int& depth = event.screen == ScreenKind::Container ? containerDepth : chatDepth;
        if (event.phase == ScreenPhase::Opened) ++depth;
        else if (depth > 0) --depth;
        ModuleRegistry::get().setKeybindBlocked(containerDepth > 0 || chatDepth > 0);
    });
    pl::input::registerMouseCallback([](const pl::input::MouseEvent& input) {
        MouseInputEvent event{input.button, input.isDown};
        bus().publish(event);
        return event.cancelled();
    });
    pl::input::registerKeyCallback([](const pl::input::KeyEvent& input) {
        return ModuleRegistry::get().onKeyEvent(input.keyCode, input.isKeyDown);
    });
    pl::input::registerTouchCallback([](const pl::input::TouchEvent& input) {
        // Android MotionEvent actions: 0 = DOWN, 1 = UP, 3 = CANCEL.
        // Move/pointer-shift events are ignored; modules only track press state.
        if (input.action != 0 && input.action != 1 && input.action != 3) return false;
        const bool isDown = input.action == 0;
        return ModuleRegistry::get().onTouchEvent(input.x, input.y, isDown);
    });
}

bool Runtime::install() {
    std::lock_guard lock(installMutex);
    if (installed.load(std::memory_order_acquire)) return true;
    if (!resolved.load(std::memory_order_acquire) && !resolveSignatures()) return false;
    if (!gamehooks::install()) return false;
    registerAllModules();
    wireEvents();
    ModuleRegistry::get().initialize();
    bedrocktools::config::ConfigManager::get().load();
    registerModulesWithLauncher();
    installed.store(true, std::memory_order_release);
    return true;
}

void Runtime::minecraftLoaded() {
    if (!resolveSignatures()) return;
    if (enabled.load(std::memory_order_acquire)) install();
}

bool Runtime::load(pl::mod::ModContext& context) {
    pinLibrary();
    bedrocktools::launcher::setJavaVm(context.javaVm());
    mResourceDirectory = context.resourceDir();
    bedrocktools::config::ConfigManager::get().setConfigPath((context.configDir() / "config.json").string());
    if (!launcherContext()) return true;
    void* minecraft = dlopen("libminecraftpe.so", RTLD_NOW | RTLD_NOLOAD);
    if (minecraft) {
        resolveSignatures();
        dlclose(minecraft);
        return true;
    }
    bedrocktools::hooks::LibraryHandle libdl = bedrocktools::hooks::openLibrary("libdl.so");
    if (!libdl) return true;
    void* symbol = reinterpret_cast<void*>(bedrocktools::hooks::symbol(libdl, "dlopen"));
    if (symbol) dlopenHook = bedrocktools::hooks::install(symbol, reinterpret_cast<void*>(dlopenDetour), reinterpret_cast<void**>(&dlopenOriginal));
    void* extendedSymbol = reinterpret_cast<void*>(bedrocktools::hooks::symbol(libdl, "android_dlopen_ext"));
    if (extendedSymbol) androidDlopenExtHook = bedrocktools::hooks::install(extendedSymbol, reinterpret_cast<void*>(androidDlopenExtDetour), reinterpret_cast<void**>(&androidDlopenExtOriginal));
    bedrocktools::hooks::closeLibrary(libdl);
    return true;
}

bool Runtime::enable(pl::mod::ModContext&) {
    enabled.store(true, std::memory_order_release);
    if (!launcherContext()) return true;
    if (!resolved.load(std::memory_order_acquire)) {
        void* minecraft = dlopen("libminecraftpe.so", RTLD_NOW | RTLD_NOLOAD);
        if (!minecraft) return true;
        resolveSignatures();
        dlclose(minecraft);
    }
    install();
    return true;
}

bool Runtime::disable(pl::mod::ModContext&) {
    enabled.store(false, std::memory_order_release);
    if (installed.load(std::memory_order_acquire)) {
        unregisterModulesFromLauncher();
        installed.store(false, std::memory_order_release);
    }
    bedrocktools::config::ConfigManager::get().flush();
    return true;
}

bool Runtime::unload(pl::mod::ModContext&) {
    enabled.store(false, std::memory_order_release);
    if (installed.load(std::memory_order_acquire)) {
        unregisterModulesFromLauncher();
        installed.store(false, std::memory_order_release);
    }
    bedrocktools::config::ConfigManager::get().flush();
    return true;
}

}
