package com.spel2recomp.app;

/**
 * Safe JNI wrapper to live native settings and virtual touch gamepad in libspel2.so.
 * Calls are guarded against UnsatisfiedLinkError so LauncherActivity (main process,
 * where libspel2.so is not loaded) can share SettingsDialog cleanly.
 */
public final class NativeBridge {
    private NativeBridge() {}

    public static native void nativeSetVsyncMode(int mode);
    public static native void nativeSetDeadzonePercent(int pct);
    public static native void nativeSetTouchEnabled(boolean enabled);
    public static native void nativeSetTouchState(int buttons, int lx, int ly, int lt, int rt);
    public static native boolean nativeHasPhysicalGamepad();
    public static native void nativeRegisterActivity(Object activity);
    public static native void nativeUnregisterActivity();
    public static native void nativeSetAudioSuspended(boolean suspended);
    public static native void nativeSetSurfaceActive(boolean active);
    public static native String nativeGetPerfOverlayText(int mode);

    public static void setAudioSuspended(boolean suspended) {
        try {
            nativeSetAudioSuspended(suspended);
        } catch (UnsatisfiedLinkError ignored) {}
    }

    public static void setSurfaceActive(boolean active) {
        try {
            nativeSetSurfaceActive(active);
        } catch (UnsatisfiedLinkError ignored) {}
    }

    public static String getPerfOverlayText(String mode) {
        int m = 0;
        if ("fps".equalsIgnoreCase(mode)) {
            m = 1;
        } else if ("verbose".equalsIgnoreCase(mode)) {
            m = 2;
        }
        try {
            String s = nativeGetPerfOverlayText(m);
            return s != null ? s : "";
        } catch (UnsatisfiedLinkError ignored) {
            return "";
        }
    }

    public static void registerActivity(Object activity) {
        try {
            nativeRegisterActivity(activity);
        } catch (UnsatisfiedLinkError ignored) {}
    }

    public static void unregisterActivity() {
        try {
            nativeUnregisterActivity();
        } catch (UnsatisfiedLinkError ignored) {}
    }

    public static void setVsyncMode(String mode) {
        int val = -1;
        if ("off".equalsIgnoreCase(mode)) {
            val = 0;
        } else if ("on".equalsIgnoreCase(mode)) {
            val = 1;
        }
        try {
            nativeSetVsyncMode(val);
        } catch (UnsatisfiedLinkError ignored) {}
    }

    public static void setDeadzonePercent(int pct) {
        int clamped = Math.max(0, Math.min(50, pct));
        try {
            nativeSetDeadzonePercent(clamped);
        } catch (UnsatisfiedLinkError ignored) {}
    }

    public static void setTouchEnabled(boolean enabled) {
        try {
            nativeSetTouchEnabled(enabled);
        } catch (UnsatisfiedLinkError ignored) {}
    }

    public static void setTouchState(int buttons, int lx, int ly, int lt, int rt) {
        try {
            nativeSetTouchState(buttons, lx, ly, lt, rt);
        } catch (UnsatisfiedLinkError ignored) {}
    }

    public static boolean hasPhysicalGamepad() {
        try {
            return nativeHasPhysicalGamepad();
        } catch (UnsatisfiedLinkError ignored) {
            return false;
        }
    }
}
