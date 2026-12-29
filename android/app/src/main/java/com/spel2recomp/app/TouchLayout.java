package com.spel2recomp.app;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * Independent per-control data model for the virtual touch overlay.
 * Every control (joystick or action button, including duplicates) owns its
 * own position, size scale, and hold/toggle latch flag.
 */
public final class TouchLayout {
    public enum ControlType {
        STICK("STICK", "Joystick", "stick", 0, false, false, 1.00f),
        A("A", "Jump (A)", "jump", 0x1000, false, false, 1.18f),
        X("X", "Whip (X)", "whip", 0x4000, false, false, 1.12f),
        B("B", "Bomb (B)", "bomb", 0x2000, false, false, 0.96f),
        Y("Y", "Rope (Y)", "rope", 0x8000, false, false, 0.96f),
        LB("LB", "Door (LB)", "door", 0x0100, false, false, 0.88f),
        RB("RB", "Run (RB)", "run", 0x0200, false, false, 0.94f),
        BACK("BACK", "Journal", "journal", 0x0020, false, false, 0.72f),
        START("START", "Pause", "pause", 0x0010, false, false, 0.72f),
        LT("LT", "Left Trigger (LT)", "lt", 0, true, false, 0.85f),
        RT("RT", "Right Trigger (RT)", "rt", 0, false, true, 0.85f),
        DPAD_UP("UP", "D-Pad Up", "up", 0x0001, false, false, 0.82f),
        DPAD_DOWN("DOWN", "D-Pad Down", "down", 0x0002, false, false, 0.82f),
        DPAD_LEFT("LEFT", "D-Pad Left", "left", 0x0004, false, false, 0.82f),
        DPAD_RIGHT("RIGHT", "D-Pad Right", "right", 0x0008, false, false, 0.82f);

        public final String code;
        public final String displayName;
        public final String iconKey;
        public final int xinputMask;
        public final boolean isTriggerLeft;
        public final boolean isTriggerRight;
        public final float defaultSize;

        ControlType(String code, String displayName, String iconKey, int xinputMask,
                    boolean isTriggerLeft, boolean isTriggerRight, float defaultSize) {
            this.code = code;
            this.displayName = displayName;
            this.iconKey = iconKey;
            this.xinputMask = xinputMask;
            this.isTriggerLeft = isTriggerLeft;
            this.isTriggerRight = isTriggerRight;
            this.defaultSize = defaultSize;
        }

        public static ControlType fromCode(String code) {
            if (code == null) return null;
            String trimmed = code.trim();
            for (ControlType t : values()) {
                if (t.code.equalsIgnoreCase(trimmed)) {
                    return t;
                }
            }
            return null;
        }
    }

    public static final float MIN_X = 0.04f;
    public static final float MAX_X = 0.96f;
    public static final float MIN_Y = 0.05f;
    public static final float MAX_Y = 0.95f;
    public static final float MIN_SIZE = 0.55f;
    public static final float MAX_SIZE = 1.85f;

    public static final class TouchControl {
        public final int id;
        public final ControlType type;
        public float xNorm;
        public float yNorm;
        public float sizeScale;
        public boolean toggleMode;

        // Runtime-only layout & input state (not serialized)
        public float px;
        public float py;
        public float radius;
        public boolean pressed;
        public boolean latched;

        public TouchControl(int id, ControlType type, float xNorm, float yNorm,
                            float sizeScale, boolean toggleMode) {
            this.id = id;
            this.type = type;
            this.xNorm = clamp(xNorm, MIN_X, MAX_X);
            this.yNorm = clamp(yNorm, MIN_Y, MAX_Y);
            this.sizeScale = clamp(sizeScale, MIN_SIZE, MAX_SIZE);
            this.toggleMode = (type != ControlType.STICK) && toggleMode;
        }

        public boolean isActive() {
            return pressed || latched;
        }
    }

    private TouchLayout() {}

    /**
     * Ergonomic Hades-inspired default layout for landscape phones.
     */
    public static List<TouchControl> createDefault() {
        List<TouchControl> list = new ArrayList<>(10);
        int id = 1;
        list.add(new TouchControl(id++, ControlType.STICK, 0.14f, 0.73f, 1.00f, false));
        list.add(new TouchControl(id++, ControlType.A,     0.82f, 0.80f, 1.18f, false));
        list.add(new TouchControl(id++, ControlType.X,     0.72f, 0.64f, 1.12f, false));
        list.add(new TouchControl(id++, ControlType.B,     0.92f, 0.64f, 0.96f, false));
        list.add(new TouchControl(id++, ControlType.Y,     0.82f, 0.47f, 0.96f, false));
        list.add(new TouchControl(id++, ControlType.LB,    0.93f, 0.40f, 0.88f, false));
        list.add(new TouchControl(id++, ControlType.RB,    0.09f, 0.42f, 0.94f, false));
        list.add(new TouchControl(id++, ControlType.BACK,  0.44f, 0.09f, 0.72f, false));
        list.add(new TouchControl(id++, ControlType.START, 0.53f, 0.09f, 0.72f, false));
        return list;
    }

    public static String serialize(List<TouchControl> controls) {
        StringBuilder sb = new StringBuilder(controls.size() * 28);
        for (int i = 0; i < controls.size(); i++) {
            TouchControl c = controls.get(i);
            if (i > 0) sb.append(';');
            sb.append(String.format(Locale.US, "%s:%.3f,%.3f,%.3f,%d",
                    c.type.code,
                    clamp(c.xNorm, MIN_X, MAX_X),
                    clamp(c.yNorm, MIN_Y, MAX_Y),
                    clamp(c.sizeScale, MIN_SIZE, MAX_SIZE),
                    c.toggleMode ? 1 : 0));
        }
        return sb.toString();
    }

    public static List<TouchControl> deserialize(String raw) {
        if (raw == null || raw.trim().isEmpty()) {
            return createDefault();
        }
        List<TouchControl> out = new ArrayList<>();
        boolean hasStick = false;
        int nextId = 1;
        String[] entries = raw.split(";");
        for (String entry : entries) {
            if (entry.isEmpty()) continue;
            int colon = entry.indexOf(':');
            if (colon <= 0 || colon >= entry.length() - 1) continue;
            ControlType type = ControlType.fromCode(entry.substring(0, colon));
            if (type == null) continue;
            if (type == ControlType.STICK && hasStick) continue;
            String[] fields = entry.substring(colon + 1).split(",");
            if (fields.length < 3) continue;
            try {
                float x = Float.parseFloat(fields[0].trim());
                float y = Float.parseFloat(fields[1].trim());
                float scale = Float.parseFloat(fields[2].trim());
                boolean toggle = false;
                if (fields.length >= 4) {
                    toggle = "1".equals(fields[3].trim()) || "true".equalsIgnoreCase(fields[3].trim());
                }
                if (Float.isNaN(x) || Float.isNaN(y) || Float.isNaN(scale)
                        || Float.isInfinite(x) || Float.isInfinite(y) || Float.isInfinite(scale)) {
                    continue;
                }
                TouchControl ctrl = new TouchControl(nextId++, type, x, y, scale, toggle);
                if (type == ControlType.STICK) hasStick = true;
                out.add(ctrl);
            } catch (NumberFormatException ignored) {
                // Skip malformed entry
            }
        }
        if (out.isEmpty()) {
            return createDefault();
        }
        if (!hasStick) {
            out.add(0, new TouchControl(nextId, ControlType.STICK, 0.14f, 0.73f, 1.00f, false));
        }
        return out;
    }

    public static float clamp(float v, float lo, float hi) {
        return Math.max(lo, Math.min(hi, v));
    }
}
