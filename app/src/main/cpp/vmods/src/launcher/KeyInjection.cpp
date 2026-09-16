#include "KeyInjection.hpp"
#include "ExternalButtonRefresh.hpp"

#include <string>

#if defined(__ANDROID__)
#include <jni.h>
#endif

namespace bedrocktools::launcher {
namespace {

// The launcher's bridge. The class lives in the same APK and the same process
// as the game (the launcher hosts Minecraft in its own activity), so a plain
// JNI lookup finds it; the static entry point creates the native side of the
// bridge on first use and reports whether the injection is available at all.
constexpr const char* kBridgeClass =
    "org/vclient/launcher/core/mods/inbuilt/nativemod/MoreButtonsMod";

#if defined(__ANDROID__)

void clearJavaException(JNIEnv* env) {
    if (env && env->ExceptionCheck()) env->ExceptionClear();
}

bool callBridgeSendKey(JNIEnv* env, int keyCode, bool down) {
    jclass bridgeClass = env->FindClass(kBridgeClass);
    if (!bridgeClass) {
        clearJavaException(env);
        return false;
    }

    const jmethodID sendKey = env->GetStaticMethodID(bridgeClass, "sendKey", "(IZ)Z");
    if (!sendKey) {
        clearJavaException(env);
        env->DeleteLocalRef(bridgeClass);
        return false;
    }

    const jboolean delivered = env->CallStaticBooleanMethod(
        bridgeClass, sendKey, static_cast<jint>(keyCode), down ? JNI_TRUE : JNI_FALSE);
    clearJavaException(env);
    env->DeleteLocalRef(bridgeClass);
    return delivered == JNI_TRUE;
}

#endif

}

bool injectGameKey(int keyCode) {
#if defined(__ANDROID__)
    if (keyCode <= 0 || keyCode >= 256) return false;

    auto* vm = static_cast<JavaVM*>(javaVm());
    if (!vm) return false;

    // The module runs on the game's own thread, which is not necessarily a
    // Java thread, so attach for the call and detach again when we were the
    // ones who attached it.
    JNIEnv* env = nullptr;
    bool attached = false;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return false;
        attached = true;
    }

    // A press, not just a state change: the game acts on the down event and
    // the screen never sees a key that stays held.
    bool delivered = callBridgeSendKey(env, keyCode, true);
    delivered = callBridgeSendKey(env, keyCode, false) && delivered;

    if (attached) vm->DetachCurrentThread();
    return delivered;
#else
    (void)keyCode;
    return false;
#endif
}

}
