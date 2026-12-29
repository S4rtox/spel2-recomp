package com.spel2recomp.app;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;

import com.spel2recomp.app.TouchLayout.ControlType;
import com.spel2recomp.app.TouchLayout.TouchControl;

import java.util.ArrayList;
import java.util.List;

/**
 * Hardware-accelerated thematic virtual XInput overlay for Spelunky 2.
 *
 * - High-DPI aware sizing (independent per-control sizeScale + global scale)
 * - Floating-on-tap virtual joystick (optional Fixed mode)
 * - Carved volcanic-stone & brushed-gold medallions via TouchIconRenderer
 * - Zero allocations in onDraw() / onTouchEvent()
 * - Completely skipped (View.GONE) when hidden or when a physical gamepad is active
 */
public class TouchOverlayView extends View {
    public interface EditListener {
        void onEditFinished();
        void onSelectionChanged(TouchControl selected);
    }

    private static final int BTN_DPAD_UP    = 0x0001;
    private static final int BTN_DPAD_DOWN  = 0x0002;
    private static final int BTN_DPAD_LEFT  = 0x0004;
    private static final int BTN_DPAD_RIGHT = 0x0008;

    private static final int MAX_POINTERS = 16;

    private final AppPrefs prefs;
    private final TouchIconRenderer renderer;
    private final float density;
    private EditListener editListener;

    private int opacityPct = 75;
    private float globalScale = 1.0f;
    private boolean haptics = true;
    private boolean floatingStick = true;
    private boolean editMode = false;

    private List<TouchControl> controls = new ArrayList<>();
    private int nextControlId = 100;

    // Pre-allocated drawing primitives (zero allocation in onDraw)
    private final Paint bitmapPaint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
    private final Paint stickArrowGlowPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint editRingPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint selectedRingPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint selectedFillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint labelBgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint labelTextPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final RectF dstRect = new RectF();
    private final Path stickArrowPath = new Path();

    // Pointer tracking (pointer id -> control id, no boxing)
    private final int[] ptrIds = new int[MAX_POINTERS];
    private final int[] ptrCtrlIds = new int[MAX_POINTERS];

    // Virtual joystick runtime state
    private TouchControl stickCtrl = null;
    private int stickPtrId = -1;
    private float stickOriginX = 0f;
    private float stickOriginY = 0f;
    private float stickKnobX = 0f;
    private float stickKnobY = 0f;
    private int stickDirMask = 0;

    // Edit mode selection / drag / pinch state
    private int selectedId = -1;
    private int dragPtrId = -1;
    private float dragOffX = 0f;
    private float dragOffY = 0f;
    private boolean pinching = false;
    private float pinchStartDist = 1f;
    private float pinchStartScale = 1f;

    // Deduplicated XInput output state
    private int activeButtons = 0;
    private int activeLx = 0;
    private int activeLy = 0;
    private int activeLt = 0;
    private int activeRt = 0;
    private int lastSentButtons = -1;
    private int lastSentLx = 0;
    private int lastSentLy = 0;
    private int lastSentLt = 0;
    private int lastSentRt = 0;

    public TouchOverlayView(Context context, AppPrefs prefs, TouchIconRenderer renderer) {
        super(context);
        this.prefs = prefs;
        this.renderer = renderer;
        this.density = context.getResources().getDisplayMetrics().density;

        setLayerType(LAYER_TYPE_NONE, null);
        setFocusable(false);
        setClickable(false);

        stickArrowGlowPaint.setStyle(Paint.Style.FILL);
        stickArrowGlowPaint.setColor(Color.rgb(255, 224, 128));

        editRingPaint.setStyle(Paint.Style.STROKE);
        editRingPaint.setStrokeWidth(Math.max(1.5f, 1.6f * density));
        editRingPaint.setColor(Color.argb(150, 232, 198, 120));

        selectedRingPaint.setStyle(Paint.Style.STROKE);
        selectedRingPaint.setStrokeWidth(Math.max(2.5f, 2.8f * density));
        selectedRingPaint.setColor(Color.argb(240, 108, 224, 255));

        selectedFillPaint.setStyle(Paint.Style.FILL);
        selectedFillPaint.setColor(Color.argb(42, 108, 224, 255));

        labelBgPaint.setStyle(Paint.Style.FILL);
        labelBgPaint.setColor(Color.argb(200, 18, 16, 14));

        labelTextPaint.setTextAlign(Paint.Align.CENTER);
        labelTextPaint.setColor(Color.rgb(248, 224, 158));
        labelTextPaint.setTextSize(11f * density);
        labelTextPaint.setFakeBoldText(true);

        for (int i = 0; i < MAX_POINTERS; i++) {
            ptrIds[i] = -1;
            ptrCtrlIds[i] = -1;
        }
        reloadPrefs();
    }

    public void setEditListener(EditListener listener) {
        this.editListener = listener;
    }

    public void reloadPrefs() {
        prefs.reload();
        opacityPct = prefs.getTouchOpacity();
        globalScale = prefs.getTouchScale() / 100.0f;
        haptics = prefs.getTouchHaptics();
        floatingStick = !"fixed".equalsIgnoreCase(prefs.getTouchStickMode());
        renderer.reloadTheme(prefs.getTouchTheme());

        controls = TouchLayout.deserialize(prefs.getTouchLayoutRaw());
        syncStickAndNextId();
        recomputeGeometry(getWidth(), getHeight());
        invalidate();
        if (editMode) notifySelectionChanged();
    }

    private void syncStickAndNextId() {
        stickCtrl = null;
        int maxId = 0;
        for (int i = 0; i < controls.size(); i++) {
            TouchControl c = controls.get(i);
            if (c.id > maxId) maxId = c.id;
            if (c.type == ControlType.STICK && stickCtrl == null) {
                stickCtrl = c;
            }
        }
        nextControlId = maxId + 1;
        if (selectedId != -1 && findControlById(selectedId) == null) {
            selectedId = (stickCtrl != null) ? stickCtrl.id : (controls.isEmpty() ? -1 : controls.get(0).id);
        }
    }

    public boolean isEditMode() {
        return editMode;
    }

    public void setEditMode(boolean enabled) {
        if (this.editMode == enabled) return;
        this.editMode = enabled;
        dragPtrId = -1;
        pinching = false;
        clearInputs();
        if (enabled) {
            if (selectedId == -1 && !controls.isEmpty()) {
                selectedId = controls.get(0).id;
            }
            notifySelectionChanged();
        } else {
            saveLayout();
        }
        invalidate();
    }

    public TouchControl getSelectedControl() {
        return findControlById(selectedId);
    }

    public void adjustSelectedSize(float delta) {
        TouchControl c = findControlById(selectedId);
        if (c == null) return;
        c.sizeScale = TouchLayout.clamp(c.sizeScale + delta, TouchLayout.MIN_SIZE, TouchLayout.MAX_SIZE);
        recomputeGeometry(getWidth(), getHeight());
        notifySelectionChanged();
        invalidate();
    }

    public void duplicateSelected() {
        TouchControl src = findControlById(selectedId);
        if (src == null || src.type == ControlType.STICK) return;
        TouchControl copy = new TouchControl(
                nextControlId++,
                src.type,
                TouchLayout.clamp(src.xNorm + 0.055f, TouchLayout.MIN_X, TouchLayout.MAX_X),
                TouchLayout.clamp(src.yNorm - 0.055f, TouchLayout.MIN_Y, TouchLayout.MAX_Y),
                src.sizeScale,
                src.toggleMode);
        controls.add(copy);
        selectedId = copy.id;
        recomputeGeometry(getWidth(), getHeight());
        notifySelectionChanged();
        invalidate();
    }

    public void addControl(ControlType type) {
        if (type == null || type == ControlType.STICK) return;
        float stagger = ((controls.size() % 5) - 2) * 0.025f;
        TouchControl c = new TouchControl(
                nextControlId++,
                type,
                TouchLayout.clamp(0.50f + stagger, TouchLayout.MIN_X, TouchLayout.MAX_X),
                TouchLayout.clamp(0.50f + stagger * 0.8f, TouchLayout.MIN_Y, TouchLayout.MAX_Y),
                type.defaultSize,
                false);
        controls.add(c);
        selectedId = c.id;
        recomputeGeometry(getWidth(), getHeight());
        notifySelectionChanged();
        invalidate();
    }

    public void toggleSelectedLatchMode() {
        TouchControl c = findControlById(selectedId);
        if (c == null || c.type == ControlType.STICK) return;
        c.toggleMode = !c.toggleMode;
        c.latched = false;
        notifySelectionChanged();
        invalidate();
    }

    public void deleteSelected() {
        TouchControl c = findControlById(selectedId);
        if (c == null || c.type == ControlType.STICK) return;
        controls.remove(c);
        selectedId = (stickCtrl != null) ? stickCtrl.id : (controls.isEmpty() ? -1 : controls.get(0).id);
        notifySelectionChanged();
        invalidate();
    }

    public void resetLayout() {
        prefs.resetTouchLayout();
        controls = TouchLayout.createDefault();
        syncStickAndNextId();
        selectedId = -1;
        for (int i = 0; i < controls.size(); i++) {
            if (controls.get(i).type == ControlType.A) {
                selectedId = controls.get(i).id;
                break;
            }
        }
        recomputeGeometry(getWidth(), getHeight());
        if (editMode) notifySelectionChanged();
        invalidate();
    }

    public void saveLayout() {
        prefs.setTouchLayoutRaw(TouchLayout.serialize(controls));
        prefs.save();
    }

    public void clearInputs() {
        for (int i = 0; i < MAX_POINTERS; i++) {
            ptrIds[i] = -1;
            ptrCtrlIds[i] = -1;
        }
        for (int i = 0; i < controls.size(); i++) {
            TouchControl c = controls.get(i);
            c.pressed = false;
            c.latched = false;
        }
        stickPtrId = -1;
        stickKnobX = 0f;
        stickKnobY = 0f;
        stickDirMask = 0;
        activeButtons = 0;
        activeLx = 0;
        activeLy = 0;
        activeLt = 0;
        activeRt = 0;
        pushStateIfChanged();
        invalidate();
    }

    private void notifySelectionChanged() {
        if (editListener != null) {
            editListener.onSelectionChanged(findControlById(selectedId));
        }
    }

    private void recomputeGeometry(int w, int h) {
        if (w <= 0 || h <= 0) return;
        float shortSide = Math.min(w, h);
        // High-DPI friendly sizing: scales naturally with screen height without tiny clamp on phones
        float baseBtnDiameter = Math.min(shortSide * 0.132f, 88f * density) * globalScale;
        float baseStickRadius = Math.min(shortSide * 0.130f, 82f * density) * globalScale;

        for (int i = 0; i < controls.size(); i++) {
            TouchControl c = controls.get(i);
            c.px = c.xNorm * w;
            c.py = c.yNorm * h;
            if (c.type == ControlType.STICK) {
                c.radius = baseStickRadius * c.sizeScale;
            } else {
                c.radius = Math.max(20f, 0.5f * baseBtnDiameter * c.sizeScale);
            }
        }
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        recomputeGeometry(w, h);
    }

    @Override
    protected void onDetachedFromWindow() {
        super.onDetachedFromWindow();
        renderer.release();
    }

    private void pushStateIfChanged() {
        if (activeButtons != lastSentButtons || activeLx != lastSentLx || activeLy != lastSentLy
                || activeLt != lastSentLt || activeRt != lastSentRt) {
            lastSentButtons = activeButtons;
            lastSentLx = activeLx;
            lastSentLy = activeLy;
            lastSentLt = activeLt;
            lastSentRt = activeRt;
            NativeBridge.setTouchState(activeButtons, activeLx, activeLy, activeLt, activeRt);
        }
    }

    private void tickHaptic() {
        if (haptics) {
            performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
        }
    }

    @Override
    protected void onDraw(Canvas canvas) {
        final int w = getWidth();
        final int h = getHeight();
        if (w <= 0 || h <= 0) return;

        final int baseAlpha = Math.max(38, Math.min(255, Math.round(opacityPct * 2.55f)));

        // 1. Virtual joystick (resting anchor or floating touch origin)
        if (stickCtrl != null) {
            boolean stickActive = (stickPtrId != -1) && !editMode;
            float sx = stickActive ? stickOriginX : stickCtrl.px;
            float sy = stickActive ? stickOriginY : stickCtrl.py;
            float sr = stickCtrl.radius;
            int baseDiam = Math.max(48, Math.round(sr * 2f));
            int knobDiam = Math.max(24, Math.round(sr * 0.92f));

            // Keep floating stick subtly dimmed when idle so gameplay stays uncluttered
            int stickAlpha = (stickActive || editMode) ? baseAlpha
                    : (floatingStick ? Math.round(baseAlpha * 0.58f) : Math.round(baseAlpha * 0.85f));
            bitmapPaint.setAlpha(stickAlpha);

            Bitmap baseBmp = renderer.getStickBase(baseDiam);
            dstRect.set(sx - sr, sy - sr, sx + sr, sy + sr);
            canvas.drawBitmap(baseBmp, null, dstRect, bitmapPaint);

            if (stickActive && stickDirMask != 0) {
                drawStickActiveArrows(canvas, sx, sy, sr, stickAlpha);
            }

            float kr = knobDiam * 0.5f;
            Bitmap knobBmp = renderer.getStickKnob(knobDiam, stickActive);
            float kx = sx + (stickActive ? stickKnobX : 0f);
            float ky = sy + (stickActive ? stickKnobY : 0f);
            dstRect.set(kx - kr, ky - kr, kx + kr, ky + kr);
            canvas.drawBitmap(knobBmp, null, dstRect, bitmapPaint);

            if (editMode) {
                drawEditDecoration(canvas, stickCtrl, sx, sy, sr);
            }
        }

        // 2. Action medallions
        for (int i = 0; i < controls.size(); i++) {
            TouchControl c = controls.get(i);
            if (c.type == ControlType.STICK) continue;

            int state = TouchIconRenderer.STATE_NORMAL;
            if (!editMode) {
                if (c.pressed) state = TouchIconRenderer.STATE_PRESSED;
                else if (c.latched) state = TouchIconRenderer.STATE_LATCHED;
            }

            int diam = Math.max(24, Math.round(c.radius * 2f));
            Bitmap medallion = renderer.getButtonMedallion(c.type.iconKey, diam, state);
            bitmapPaint.setAlpha(state == TouchIconRenderer.STATE_NORMAL
                    ? baseAlpha
                    : Math.min(255, baseAlpha + 48));
            dstRect.set(c.px - c.radius, c.py - c.radius, c.px + c.radius, c.py + c.radius);
            canvas.drawBitmap(medallion, null, dstRect, bitmapPaint);

            if (editMode) {
                drawEditDecoration(canvas, c, c.px, c.py, c.radius);
            }
        }
    }

    private void drawStickActiveArrows(Canvas canvas, float cx, float cy, float r, int alpha) {
        stickArrowGlowPaint.setAlpha(Math.min(255, alpha + 40));
        float d = r * 2f;
        float dist = r * 0.92f * 0.80f;
        float sz = d * 0.062f;

        if ((stickDirMask & BTN_DPAD_UP) != 0) {
            stickArrowPath.reset();
            stickArrowPath.moveTo(cx, cy - dist - sz * 0.72f);
            stickArrowPath.lineTo(cx - sz * 0.78f, cy - dist + sz * 0.52f);
            stickArrowPath.lineTo(cx + sz * 0.78f, cy - dist + sz * 0.52f);
            stickArrowPath.close();
            canvas.drawPath(stickArrowPath, stickArrowGlowPaint);
        }
        if ((stickDirMask & BTN_DPAD_DOWN) != 0) {
            stickArrowPath.reset();
            stickArrowPath.moveTo(cx, cy + dist + sz * 0.72f);
            stickArrowPath.lineTo(cx - sz * 0.78f, cy + dist - sz * 0.52f);
            stickArrowPath.lineTo(cx + sz * 0.78f, cy + dist - sz * 0.52f);
            stickArrowPath.close();
            canvas.drawPath(stickArrowPath, stickArrowGlowPaint);
        }
        if ((stickDirMask & BTN_DPAD_LEFT) != 0) {
            stickArrowPath.reset();
            stickArrowPath.moveTo(cx - dist - sz * 0.72f, cy);
            stickArrowPath.lineTo(cx - dist + sz * 0.52f, cy - sz * 0.78f);
            stickArrowPath.lineTo(cx - dist + sz * 0.52f, cy + sz * 0.78f);
            stickArrowPath.close();
            canvas.drawPath(stickArrowPath, stickArrowGlowPaint);
        }
        if ((stickDirMask & BTN_DPAD_RIGHT) != 0) {
            stickArrowPath.reset();
            stickArrowPath.moveTo(cx + dist + sz * 0.72f, cy);
            stickArrowPath.lineTo(cx + dist - sz * 0.52f, cy - sz * 0.78f);
            stickArrowPath.lineTo(cx + dist - sz * 0.52f, cy + sz * 0.78f);
            stickArrowPath.close();
            canvas.drawPath(stickArrowPath, stickArrowGlowPaint);
        }
    }

    private void drawEditDecoration(Canvas canvas, TouchControl c, float cx, float cy, float r) {
        boolean isSel = (c.id == selectedId);
        if (isSel) {
            canvas.drawCircle(cx, cy, r + 4f * density, selectedFillPaint);
            canvas.drawCircle(cx, cy, r + 4f * density, selectedRingPaint);
        } else {
            canvas.drawCircle(cx, cy, r + 2f * density, editRingPaint);
        }

        // Tiny pill tag above button in edit mode only (zero alloc)
        String tag = c.toggleMode ? (c.type.code + " T") : c.type.code;
        float tw = labelTextPaint.measureText(tag) + 12f * density;
        float th = 16f * density;
        float ly = Math.max(th * 0.6f, cy - r - 11f * density);
        dstRect.set(cx - tw * 0.5f, ly - th * 0.5f, cx + tw * 0.5f, ly + th * 0.5f);
        canvas.drawRoundRect(dstRect, th * 0.4f, th * 0.4f, labelBgPaint);
        canvas.drawText(tag, cx, ly + 4f * density, labelTextPaint);
    }

    @Override
    public boolean onTouchEvent(MotionEvent ev) {
        if (getVisibility() != VISIBLE) return false;
        if (editMode) {
            return handleEditTouch(ev);
        }

        final int action = ev.getActionMasked();
        final int idx = ev.getActionIndex();
        boolean changed = false;

        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                final int pid = ev.getPointerId(idx);
                final float x = ev.getX(idx);
                final float y = ev.getY(idx);

                // 1. Hit-test action medallions first (generous tolerance)
                TouchControl hit = hitTestButton(x, y, 1.18f);
                if (hit != null) {
                    if (hit.toggleMode) {
                        hit.latched = !hit.latched;
                    } else {
                        setPtrCtrl(pid, hit.id);
                    }
                    tickHaptic();
                    changed = true;
                } else if (stickCtrl != null && stickPtrId == -1) {
                    final int w = getWidth();
                    final int h = getHeight();
                    final float sr = stickCtrl.radius;
                    if (floatingStick) {
                        // Floating joystick spawns anywhere on the left half below top bar
                        if (x < w * 0.48f && y > h * 0.12f) {
                            stickPtrId = pid;
                            float margin = sr * 0.35f;
                            stickOriginX = TouchLayout.clamp(x, margin, w * 0.48f);
                            stickOriginY = TouchLayout.clamp(y, h * 0.12f + margin, h - margin);
                            stickKnobX = 0f;
                            stickKnobY = 0f;
                            tickHaptic();
                            changed = true;
                        } else {
                            return false;
                        }
                    } else {
                        if (dist(x, y, stickCtrl.px, stickCtrl.py) <= sr * 1.45f) {
                            stickPtrId = pid;
                            stickOriginX = stickCtrl.px;
                            stickOriginY = stickCtrl.py;
                            updateStickFromPoint(x, y);
                            tickHaptic();
                            changed = true;
                        } else {
                            return false;
                        }
                    }
                } else {
                    return false;
                }
                break;
            }
            case MotionEvent.ACTION_MOVE: {
                final int count = ev.getPointerCount();
                for (int i = 0; i < count; i++) {
                    final int pid = ev.getPointerId(i);
                    final float x = ev.getX(i);
                    final float y = ev.getY(i);
                    if (pid == stickPtrId) {
                        if (updateStickFromPoint(x, y)) {
                            changed = true;
                        }
                    } else {
                        int slot = findPtrSlot(pid);
                        if (slot >= 0) {
                            TouchControl cur = findControlById(ptrCtrlIds[slot]);
                            if (cur != null && dist(x, y, cur.px, cur.py) > cur.radius * 1.15f) {
                                // Smooth thumb roll onto adjacent non-toggle action buttons
                                TouchControl next = hitTestButton(x, y, 1.05f);
                                if (next != null && !next.toggleMode && next.id != cur.id) {
                                    ptrCtrlIds[slot] = next.id;
                                    tickHaptic();
                                    changed = true;
                                }
                            }
                        }
                    }
                }
                break;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP: {
                final int pid = ev.getPointerId(idx);
                if (pid == stickPtrId) {
                    stickPtrId = -1;
                    stickKnobX = 0f;
                    stickKnobY = 0f;
                    stickDirMask = 0;
                    changed = true;
                }
                if (clearPtrCtrl(pid)) {
                    changed = true;
                }
                break;
            }
            case MotionEvent.ACTION_CANCEL: {
                for (int i = 0; i < MAX_POINTERS; i++) {
                    ptrIds[i] = -1;
                    ptrCtrlIds[i] = -1;
                }
                stickPtrId = -1;
                stickKnobX = 0f;
                stickKnobY = 0f;
                stickDirMask = 0;
                changed = true;
                break;
            }
        }

        if (changed) {
            recomputeOutputs();
            pushStateIfChanged();
            invalidate();
            return true;
        }
        return hasAnyActivePointer();
    }

    private boolean handleEditTouch(MotionEvent ev) {
        final int action = ev.getActionMasked();
        final int idx = ev.getActionIndex();

        switch (action) {
            case MotionEvent.ACTION_DOWN: {
                float x = ev.getX(idx);
                float y = ev.getY(idx);
                TouchControl hit = hitTestAnyControl(x, y);
                if (hit != null) {
                    selectedId = hit.id;
                    dragPtrId = ev.getPointerId(idx);
                    dragOffX = hit.px - x;
                    dragOffY = hit.py - y;
                    pinching = false;
                    notifySelectionChanged();
                    invalidate();
                }
                return true;
            }
            case MotionEvent.ACTION_POINTER_DOWN: {
                if (ev.getPointerCount() >= 2) {
                    TouchControl sel = findControlById(selectedId);
                    if (sel != null) {
                        pinching = true;
                        dragPtrId = -1;
                        pinchStartDist = Math.max(10f,
                                dist(ev.getX(0), ev.getY(0), ev.getX(1), ev.getY(1)));
                        pinchStartScale = sel.sizeScale;
                    }
                }
                return true;
            }
            case MotionEvent.ACTION_MOVE: {
                if (pinching && ev.getPointerCount() >= 2) {
                    TouchControl sel = findControlById(selectedId);
                    if (sel != null) {
                        float curDist = dist(ev.getX(0), ev.getY(0), ev.getX(1), ev.getY(1));
                        float ratio = curDist / Math.max(10f, pinchStartDist);
                        sel.sizeScale = TouchLayout.clamp(pinchStartScale * ratio,
                                TouchLayout.MIN_SIZE, TouchLayout.MAX_SIZE);
                        recomputeGeometry(getWidth(), getHeight());
                        notifySelectionChanged();
                        invalidate();
                    }
                } else if (dragPtrId != -1) {
                    int pi = ev.findPointerIndex(dragPtrId);
                    TouchControl sel = findControlById(selectedId);
                    if (pi >= 0 && sel != null) {
                        int w = getWidth();
                        int h = getHeight();
                        if (w > 0 && h > 0) {
                            sel.xNorm = TouchLayout.clamp((ev.getX(pi) + dragOffX) / w,
                                    TouchLayout.MIN_X, TouchLayout.MAX_X);
                            sel.yNorm = TouchLayout.clamp((ev.getY(pi) + dragOffY) / h,
                                    TouchLayout.MIN_Y, TouchLayout.MAX_Y);
                            sel.px = sel.xNorm * w;
                            sel.py = sel.yNorm * h;
                            invalidate();
                        }
                    }
                }
                return true;
            }
            case MotionEvent.ACTION_POINTER_UP: {
                if (ev.getPointerCount() <= 2) {
                    pinching = false;
                }
                return true;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL: {
                pinching = false;
                dragPtrId = -1;
                return true;
            }
        }
        return true;
    }

    private TouchControl hitTestAnyControl(float x, float y) {
        TouchControl best = null;
        float bestDist = Float.MAX_VALUE;
        for (int i = 0; i < controls.size(); i++) {
            TouchControl c = controls.get(i);
            float d = dist(x, y, c.px, c.py);
            float tol = c.radius * 1.15f;
            if (d <= tol && d < bestDist) {
                bestDist = d;
                best = c;
            }
        }
        return best;
    }

    private TouchControl hitTestButton(float x, float y, float tolScale) {
        TouchControl best = null;
        float bestDist = Float.MAX_VALUE;
        for (int i = 0; i < controls.size(); i++) {
            TouchControl c = controls.get(i);
            if (c.type == ControlType.STICK) continue;
            float d = dist(x, y, c.px, c.py);
            if (d <= c.radius * tolScale && d < bestDist) {
                bestDist = d;
                best = c;
            }
        }
        return best;
    }

    private boolean updateStickFromPoint(float x, float y) {
        if (stickCtrl == null) return false;
        float dx = x - stickOriginX;
        float dy = y - stickOriginY;
        float maxR = Math.max(1f, stickCtrl.radius * 0.68f);
        float d = (float) Math.hypot(dx, dy);
        float nx = dx;
        float ny = dy;
        if (d > maxR && d > 0f) {
            nx = dx * (maxR / d);
            ny = dy * (maxR / d);
        }
        boolean moved = Math.abs(nx - stickKnobX) > 1.0f || Math.abs(ny - stickKnobY) > 1.0f;
        stickKnobX = nx;
        stickKnobY = ny;
        return moved;
    }

    private void recomputeOutputs() {
        for (int i = 0; i < controls.size(); i++) {
            controls.get(i).pressed = false;
        }
        int btns = 0;
        int lt = 0;
        int rt = 0;
        for (int i = 0; i < MAX_POINTERS; i++) {
            int cid = ptrCtrlIds[i];
            if (cid == -1) continue;
            TouchControl c = findControlById(cid);
            if (c != null) c.pressed = true;
        }
        for (int i = 0; i < controls.size(); i++) {
            TouchControl c = controls.get(i);
            if (c.type == ControlType.STICK) continue;
            if (c.isActive()) {
                btns |= c.type.xinputMask;
                if (c.type.isTriggerLeft) lt = 255;
                if (c.type.isTriggerRight) rt = 255;
            }
        }

        int lx = 0;
        int ly = 0;
        int dMask = 0;
        if (stickPtrId != -1 && stickCtrl != null) {
            float maxR = Math.max(1f, stickCtrl.radius * 0.68f);
            float fx = TouchLayout.clamp(stickKnobX / maxR, -1f, 1f);
            float fy = TouchLayout.clamp(stickKnobY / maxR, -1f, 1f);
            lx = Math.round(fx * 32767f);
            ly = Math.round(-fy * 32767f); // XInput Y+ is up
            if (fx < -0.28f) dMask |= BTN_DPAD_LEFT;
            else if (fx > 0.28f) dMask |= BTN_DPAD_RIGHT;
            if (fy < -0.28f) dMask |= BTN_DPAD_UP;
            else if (fy > 0.28f) dMask |= BTN_DPAD_DOWN;
        }
        stickDirMask = dMask;
        activeButtons = btns | dMask;
        activeLx = lx;
        activeLy = ly;
        activeLt = lt;
        activeRt = rt;
    }

    private TouchControl findControlById(int id) {
        for (int i = 0; i < controls.size(); i++) {
            TouchControl c = controls.get(i);
            if (c.id == id) return c;
        }
        return null;
    }

    private void setPtrCtrl(int pid, int ctrlId) {
        int slot = findPtrSlot(pid);
        if (slot >= 0) {
            ptrCtrlIds[slot] = ctrlId;
            return;
        }
        for (int i = 0; i < MAX_POINTERS; i++) {
            if (ptrIds[i] == -1) {
                ptrIds[i] = pid;
                ptrCtrlIds[i] = ctrlId;
                return;
            }
        }
    }

    private boolean clearPtrCtrl(int pid) {
        int slot = findPtrSlot(pid);
        if (slot < 0) return false;
        ptrIds[slot] = -1;
        ptrCtrlIds[slot] = -1;
        return true;
    }

    private int findPtrSlot(int pid) {
        for (int i = 0; i < MAX_POINTERS; i++) {
            if (ptrIds[i] == pid) return i;
        }
        return -1;
    }

    private boolean hasAnyActivePointer() {
        if (stickPtrId != -1) return true;
        for (int i = 0; i < MAX_POINTERS; i++) {
            if (ptrIds[i] != -1) return true;
        }
        return false;
    }

    private static float dist(float x1, float y1, float x2, float y2) {
        return (float) Math.hypot(x2 - x1, y2 - y1);
    }
}
