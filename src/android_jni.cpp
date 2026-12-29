// Android JNI bridge for live native runtime settings and virtual touch gamepad.
// All targets are lock-free atomics in d3d11_dxvk.cpp and input_sdl3.cpp.

#include <jni.h>

#include <cstdint>
#include <mutex>

namespace {
std::mutex g_jni_mu;
JavaVM* g_jvm = nullptr;
jobject g_activity_ref = nullptr;
jmethodID g_gamepad_cb_mid = nullptr;
}  // namespace

extern "C" {
void spel2_set_vsync_mode(int mode);
void spel2_set_stick_deadzone(int pct);
void spel2_touch_set_enabled(bool enabled);
void spel2_touch_set_state(uint32_t buttons, int16_t lx, int16_t ly,
                           uint8_t lt, uint8_t rt);
bool spel2_has_physical_gamepad();
void spel2_fmod_set_suspended(bool suspended);
void spel2_android_set_surface_active(bool active);
void spel2_get_perf_overlay_text(int mode, char* out, size_t cap);

void spel2_android_on_gamepad_changed(bool connected) {
  JavaVM* vm = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_jni_mu);
    if (!g_jvm || !g_activity_ref || !g_gamepad_cb_mid) return;
    vm = g_jvm;
  }

  JNIEnv* env = nullptr;
  bool attached = false;
  jint rc = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
  if (rc == JNI_EDETACHED) {
    if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) return;
    attached = true;
  } else if (rc != JNI_OK || !env) {
    return;
  }

  jobject local_act = nullptr;
  jmethodID mid = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_jni_mu);
    if (g_activity_ref && g_gamepad_cb_mid) {
      local_act = env->NewLocalRef(g_activity_ref);
      mid = g_gamepad_cb_mid;
    }
  }

  if (local_act && mid) {
    env->CallVoidMethod(local_act, mid, connected ? JNI_TRUE : JNI_FALSE);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
    }
    env->DeleteLocalRef(local_act);
  }

  if (attached) {
    vm->DetachCurrentThread();
  }
}

JNIEXPORT void JNICALL
Java_com_spel2recomp_app_NativeBridge_nativeRegisterActivity(JNIEnv* env, jclass, jobject activity) {
  if (!env || !activity) return;
  JavaVM* vm = nullptr;
  if (env->GetJavaVM(&vm) != JNI_OK) return;

  jclass cls = env->GetObjectClass(activity);
  jmethodID mid = cls ? env->GetMethodID(cls, "onNativeGamepadStateChanged", "(Z)V") : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    mid = nullptr;
  }
  if (cls) env->DeleteLocalRef(cls);

  jobject new_ref = env->NewGlobalRef(activity);
  jobject old_ref = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_jni_mu);
    g_jvm = vm;
    old_ref = g_activity_ref;
    g_activity_ref = new_ref;
    g_gamepad_cb_mid = mid;
  }
  if (old_ref) env->DeleteGlobalRef(old_ref);
}

JNIEXPORT void JNICALL
Java_com_spel2recomp_app_NativeBridge_nativeUnregisterActivity(JNIEnv* env, jclass) {
  jobject old_ref = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_jni_mu);
    old_ref = g_activity_ref;
    g_activity_ref = nullptr;
    g_gamepad_cb_mid = nullptr;
  }
  if (env && old_ref) env->DeleteGlobalRef(old_ref);
}

JNIEXPORT void JNICALL
Java_com_spel2recomp_app_NativeBridge_nativeSetVsyncMode(JNIEnv*, jclass, jint mode) {
  spel2_set_vsync_mode(int(mode));
}

JNIEXPORT void JNICALL
Java_com_spel2recomp_app_NativeBridge_nativeSetDeadzonePercent(JNIEnv*, jclass, jint pct) {
  spel2_set_stick_deadzone(int(pct));
}

JNIEXPORT void JNICALL
Java_com_spel2recomp_app_NativeBridge_nativeSetTouchEnabled(JNIEnv*, jclass, jboolean enabled) {
  spel2_touch_set_enabled(enabled == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_com_spel2recomp_app_NativeBridge_nativeSetTouchState(JNIEnv*, jclass,
                                                          jint buttons,
                                                          jint lx, jint ly,
                                                          jint lt, jint rt) {
  spel2_touch_set_state(uint32_t(buttons), int16_t(lx), int16_t(ly),
                        uint8_t(lt & 0xFF), uint8_t(rt & 0xFF));
}

JNIEXPORT jboolean JNICALL
Java_com_spel2recomp_app_NativeBridge_nativeHasPhysicalGamepad(JNIEnv*, jclass) {
  return spel2_has_physical_gamepad() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_spel2recomp_app_NativeBridge_nativeSetAudioSuspended(JNIEnv*, jclass, jboolean suspended) {
  spel2_fmod_set_suspended(suspended == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_com_spel2recomp_app_NativeBridge_nativeSetSurfaceActive(JNIEnv*, jclass, jboolean active) {
  spel2_android_set_surface_active(active == JNI_TRUE);
}

JNIEXPORT jstring JNICALL
Java_com_spel2recomp_app_NativeBridge_nativeGetPerfOverlayText(JNIEnv* env, jclass, jint mode) {
  char buf[384];
  buf[0] = '\0';
  spel2_get_perf_overlay_text(int(mode), buf, sizeof(buf));
  return env ? env->NewStringUTF(buf) : nullptr;
}
}  // extern "C"
