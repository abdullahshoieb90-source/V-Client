#include "KeyInjection.hpp"
#include "ExternalButtonRefresh.hpp"

#include <string>

#if defined(__ANDROID__)
#include <dlfcn.h>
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

// The game's activity and the game's own back action, as the Java layer
// declares them.
constexpr const char* kMainActivityClass = "com/mojang/minecraftpe/MainActivity";
constexpr const char* kMainActivitySignature = "Lcom/mojang/minecraftpe/MainActivity;";
constexpr const char* kMainActivityInstanceField = "mInstance";
constexpr const char* kBackPressedSymbol =
    "Java_com_mojang_minecraftpe_MainActivity_nativeBackPressed";

// The game's library, as the launcher always loads it. Used as a second chance
// when the symbol is not visible to the default lookup scope.
constexpr const char* kGameLibrary = "libminecraftpe.so";

// Android's own key event values: ACTION_DOWN is 0, ACTION_UP is 1. Reading
// them here keeps the Java side out of building the event.
constexpr jint kAndroidActionDown = 0;
constexpr jint kAndroidActionUp = 1;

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

// Finds an application class from whatever thread the game calls us on: the
// game's own threads are attached to the VM by the game, and such a thread
// resolves names through the boot class loader, which does not know the app's
// classes. The application class loader - the one every component of the app
// was loaded with - is used as a fallback.
jclass findAppClass(JNIEnv* env, const char* name) {
    jclass found = env->FindClass(name);
    if (found) return found;
    clearJavaException(env);

    jclass threadClass = env->FindClass("android/app/ActivityThread");
    jmethodID currentApplication = threadClass
        ? env->GetStaticMethodID(threadClass, "currentApplication", "()Landroid/app/Application;")
        : nullptr;
    clearJavaException(env);

    jobject application = currentApplication
        ? env->CallStaticObjectMethod(threadClass, currentApplication) : nullptr;
    clearJavaException(env);

    jclass objectClass = env->FindClass("java/lang/Object");
    jclass classClass = env->FindClass("java/lang/Class");
    jclass loaderClass = env->FindClass("java/lang/ClassLoader");
    const jmethodID getClass = objectClass
        ? env->GetMethodID(objectClass, "getClass", "()Ljava/lang/Class;") : nullptr;
    const jmethodID getClassLoader = classClass
        ? env->GetMethodID(classClass, "getClassLoader", "()Ljava/lang/ClassLoader;") : nullptr;
    const jmethodID loadClass = loaderClass
        ? env->GetMethodID(loaderClass, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;") : nullptr;
    clearJavaException(env);

    jclass result = nullptr;
    if (application && getClass && getClassLoader && loadClass) {
        jobject applicationClass = env->CallObjectMethod(application, getClass);
        jobject loader = applicationClass ? env->CallObjectMethod(applicationClass, getClassLoader) : nullptr;
        clearJavaException(env);
        if (loader) {
            std::string dotted(name);
            for (char& character : dotted) {
                if (character == '/') character = '.';
            }
            jstring requested = env->NewStringUTF(dotted.c_str());
            jobject loaded = requested ? env->CallObjectMethod(loader, loadClass, requested) : nullptr;
            clearJavaException(env);
            result = static_cast<jclass>(loaded);
            if (requested) env->DeleteLocalRef(requested);
        }
    }

    clearJavaException(env);
    if (loaderClass) env->DeleteLocalRef(loaderClass);
    if (classClass) env->DeleteLocalRef(classClass);
    if (objectClass) env->DeleteLocalRef(objectClass);
    return result;
}

// The running game activity, or null when the launcher build does not expose
// it. The reference belongs to the caller's local frame.
jobject currentActivity(JNIEnv* env) {
    jclass activityClass = findAppClass(env, kMainActivityClass);
    if (!activityClass) return nullptr;

    const jfieldID instanceField = env->GetStaticFieldID(
        activityClass, kMainActivityInstanceField, kMainActivitySignature);
    clearJavaException(env);
    jobject activity = instanceField ? env->GetStaticObjectField(activityClass, instanceField) : nullptr;
    clearJavaException(env);
    env->DeleteLocalRef(activityClass);
    return activity;
}

bool callNativeBackPressed(JNIEnv* env, jobject activity) {
    using BackPressed = void (*)(JNIEnv*, jobject);

    // The game's Java layer declares the back action as a native method, so the
    // game's own library exports its JNI entry point by name: it can be called
    // without resolving any Java class or method.
    static const BackPressed backPressed = [] {
        void* symbol = nullptr;
        if (void* library = dlopen(kGameLibrary, RTLD_NOW | RTLD_NOLOAD)) {
            symbol = dlsym(library, kBackPressedSymbol);
            dlclose(library);
        }
        if (!symbol) symbol = dlsym(RTLD_DEFAULT, kBackPressedSymbol);
        return reinterpret_cast<BackPressed>(symbol);
    }();

    if (!backPressed) return false;
    backPressed(env, activity);
    clearJavaException(env);
    return true;
}

// Attaches the calling (game) thread to the VM for the duration of the call,
// and detaches it again when we were the ones who attached it.
template <typename Body>
bool withEnv(Body&& body) {
    auto* vm = static_cast<JavaVM*>(javaVm());
    if (!vm) return false;

    JNIEnv* env = nullptr;
    bool attached = false;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return false;
        attached = true;
    }

    const bool result = body(env);
    if (attached) vm->DetachCurrentThread();
    return result;
}

#endif // __ANDROID__

} // namespace

bool injectGameKey(int keyCode) {
#if defined(__ANDROID__)
    if (keyCode <= 0 || keyCode >= 256) return false;

    return withEnv([keyCode](JNIEnv* env) {
        // A press, not just a state change: the game acts on the down event and
        // the screen never sees a key that stays held.
        bool delivered = callBridgeSendKey(env, keyCode, true);
        delivered = callBridgeSendKey(env, keyCode, false) && delivered;
        return delivered;
    });
#else
    (void)keyCode;
    return false;
#endif
}

bool pressActivityBack() {
#if defined(__ANDROID__)
    return withEnv([](JNIEnv* env) {
        if (env->PushLocalFrame(16) != JNI_OK) return false;
        jobject activity = currentActivity(env);
        const bool issued = callNativeBackPressed(env, activity);
        env->PopLocalFrame(nullptr);
        return issued;
    });
#else
    return false;
#endif
}

bool dispatchActivityKey(int androidKeyCode) {
#if defined(__ANDROID__)
    if (androidKeyCode <= 0) return false;

    return withEnv([androidKeyCode](JNIEnv* env) {
        if (env->PushLocalFrame(16) != JNI_OK) return false;

        jobject activity = currentActivity(env);
        jclass keyEventClass = env->FindClass("android/view/KeyEvent");
        const jmethodID constructor = keyEventClass
            ? env->GetMethodID(keyEventClass, "<init>", "(II)V") : nullptr;
        jclass activityClass = activity ? env->GetObjectClass(activity) : nullptr;
        const jmethodID dispatch = activityClass
            ? env->GetMethodID(activityClass, "dispatchKeyEvent", "(Landroid/view/KeyEvent;)Z") : nullptr;
        clearJavaException(env);

        bool issued = false;
        if (activity && keyEventClass && constructor && dispatch) {
            const jint actions[] = {kAndroidActionDown, kAndroidActionUp};
            for (const jint action : actions) {
                jobject keyEvent = env->NewObject(
                    keyEventClass, constructor, action, static_cast<jint>(androidKeyCode));
                if (!keyEvent) {
                    clearJavaException(env);
                    break;
                }
                env->CallBooleanMethod(activity, dispatch, keyEvent);
                clearJavaException(env);
            }
            issued = true;
        }

        env->PopLocalFrame(nullptr);
        return issued;
    });
#else
    (void)androidKeyCode;
    return false;
#endif
}

}
