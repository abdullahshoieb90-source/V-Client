#include "KeyInjection.hpp"
#include "ExternalButtonRefresh.hpp"

#include <string>

#if defined(__ANDROID__)
#include <jni.h>
#endif

namespace bedrocktools::launcher {
namespace {

// The launcher's bridge. The class lives in the same APK and process as the
// game (the launcher hosts Minecraft in its own activity). Application-class
// lookup needs the Android class-loader fallback below when this is called from
// a native-attached game thread.
constexpr const char* kBridgeClass =
    "org/vclient/launcher/core/mods/inbuilt/nativemod/MoreButtonsMod";
constexpr const char* kBridgeClassBinary =
    "org.vclient.launcher.core.mods.inbuilt.nativemod.MoreButtonsMod";

#if defined(__ANDROID__)

void clearJavaException(JNIEnv* env) {
    if (env && env->ExceptionCheck()) env->ExceptionClear();
}

// FindClass cannot resolve application classes reliably when the game thread
// was attached to the VM from native code. Fall back to that thread's Android
// context ClassLoader so Auto Close works from the ClientInstance update hook.
jclass findBridgeClass(JNIEnv* env) {
    jclass bridgeClass = env->FindClass(kBridgeClass);
    if (bridgeClass && !env->ExceptionCheck()) return bridgeClass;
    if (bridgeClass) env->DeleteLocalRef(bridgeClass);
    clearJavaException(env);

    jclass threadClass = env->FindClass("java/lang/Thread");
    jclass loaderClass = env->FindClass("java/lang/ClassLoader");
    if (!threadClass || !loaderClass || env->ExceptionCheck()) {
        clearJavaException(env);
        if (loaderClass) env->DeleteLocalRef(loaderClass);
        if (threadClass) env->DeleteLocalRef(threadClass);
        return nullptr;
    }

    const jmethodID currentThread = env->GetStaticMethodID(
        threadClass, "currentThread", "()Ljava/lang/Thread;");
    const jmethodID getContextClassLoader = env->GetMethodID(
        threadClass, "getContextClassLoader", "()Ljava/lang/ClassLoader;");
    const jmethodID getSystemClassLoader = env->GetStaticMethodID(
        loaderClass, "getSystemClassLoader", "()Ljava/lang/ClassLoader;");
    const jmethodID loadClass = env->GetMethodID(
        loaderClass, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    if (!currentThread || !getContextClassLoader || !getSystemClassLoader ||
        !loadClass || env->ExceptionCheck()) {
        clearJavaException(env);
        env->DeleteLocalRef(loaderClass);
        env->DeleteLocalRef(threadClass);
        return nullptr;
    }

    jobject thread = env->CallStaticObjectMethod(threadClass, currentThread);
    jobject loader = thread ? env->CallObjectMethod(thread, getContextClassLoader) : nullptr;
    if (env->ExceptionCheck()) {
        clearJavaException(env);
        loader = nullptr;
    }
    if (!loader) loader = env->CallStaticObjectMethod(loaderClass, getSystemClassLoader);
    jstring className = loader && !env->ExceptionCheck()
        ? env->NewStringUTF(kBridgeClassBinary) : nullptr;
    jobject loaded = className ? env->CallObjectMethod(loader, loadClass, className) : nullptr;
    if (env->ExceptionCheck()) {
        clearJavaException(env);
        if (loaded) env->DeleteLocalRef(loaded);
        loaded = nullptr;
    }

    if (className) env->DeleteLocalRef(className);
    if (loader) env->DeleteLocalRef(loader);
    if (thread) env->DeleteLocalRef(thread);
    env->DeleteLocalRef(loaderClass);
    env->DeleteLocalRef(threadClass);
    return static_cast<jclass>(loaded);
}

bool callBridgeSendKey(JNIEnv* env, int keyCode, bool down) {
    jclass bridgeClass = findBridgeClass(env);
    if (!bridgeClass) return false;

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

bool callBridgeCloseScreen(JNIEnv* env) {
    jclass bridgeClass = findBridgeClass(env);
    if (!bridgeClass) return false;

    const jmethodID closeScreen = env->GetStaticMethodID(
        bridgeClass, "closeCurrentScreen", "()Z");
    if (!closeScreen) {
        clearJavaException(env);
        env->DeleteLocalRef(bridgeClass);
        return false;
    }

    const jboolean delivered = env->CallStaticBooleanMethod(bridgeClass, closeScreen);
    clearJavaException(env);
    env->DeleteLocalRef(bridgeClass);
    return delivered == JNI_TRUE;
}

bool callBridgeOpenInventory(JNIEnv* env) {
    jclass bridgeClass = findBridgeClass(env);
    if (!bridgeClass) return false;

    const jmethodID openScreen = env->GetStaticMethodID(
        bridgeClass, "openInventoryScreen", "()Z");
    if (!openScreen) {
        clearJavaException(env);
        env->DeleteLocalRef(bridgeClass);
        return false;
    }

    const jboolean delivered = env->CallStaticBooleanMethod(bridgeClass, openScreen);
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

bool closeGameScreen() {
#if defined(__ANDROID__)
    auto* vm = static_cast<JavaVM*>(javaVm());
    if (!vm) return false;

    JNIEnv* env = nullptr;
    bool attached = false;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return false;
        attached = true;
    }

    // Prefer the Android Back path used by Minecraft itself. The native
    // Escape bridge remains a compatibility fallback for older launcher APKs.
    bool delivered = callBridgeCloseScreen(env);
    if (!delivered) {
        delivered = callBridgeSendKey(env, GameKeyEscape, true);
        delivered = callBridgeSendKey(env, GameKeyEscape, false) && delivered;
    }

    if (attached) vm->DetachCurrentThread();
    return delivered;
#else
    return false;
#endif
}

bool openGameInventory() {
#if defined(__ANDROID__)
    auto* vm = static_cast<JavaVM*>(javaVm());
    if (!vm) return false;

    JNIEnv* env = nullptr;
    bool attached = false;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return false;
        attached = true;
    }

    // Try opening via Android KeyCode E on UI thread, and also native key bridge ('e' / 'E')
    bool delivered = callBridgeOpenInventory(env);
    callBridgeSendKey(env, 'e', true);
    callBridgeSendKey(env, 'e', false);
    callBridgeSendKey(env, 'E', true);
    callBridgeSendKey(env, 'E', false);

    if (attached) vm->DetachCurrentThread();
    return delivered;
#else
    return false;
#endif
}

}
