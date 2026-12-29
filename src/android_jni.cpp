// Android JNI bridge for live native runtime settings and virtual touch gamepad.
// All targets are lock-free atomics in d3d11_dxvk.cpp and input_sdl3.cpp.

#include <jni.h>

#include <cstdint>

extern "C" {
void spel2_set_vsync_mode(int mode);
void spel2_set_stick_deadzone(int pct);
void spel2_touch_set_enabled(bool enabled);
void spel2_touch_set_state(uint32_t buttons, int16_t lx, int16_t ly,
                           uint8_t lt, uint8_t rt);
bool spel2_has_physical_gamepad();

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
}  // extern "C"
