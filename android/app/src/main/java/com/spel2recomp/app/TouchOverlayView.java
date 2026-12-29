package com.spel2recomp.app;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;

/**
 * Hardware-accelerated virtual XInput controller overlay for Spelunky 2.
 * Zero allocations in onDraw/onTouchEvent, deduplicated JNI updates,
 * repaints only on state change, and completely skipped when View.GONE.
 */
public class TouchOverlayView extends View {
    public interface EditListener {
        void onEditFinished();
    }

    // Standard XInput button bitmasks
    private static final int BTN_DPAD_UP    = 0x0001;
    private static final int BTN_DPAD_DOWN  = 0x0002;
    private static final int BTN_DPAD_LEFT  = 0x0004;
    private static final int BTN_DPAD_RIGHT = 0x0008;
    private static final int BTN_START      = 0x0010;
    private static final int BTN_BACK       = 0x0020;
    private static final int BTN_LB         = 0x0100;
    private static final int BTN_RB         = 0x0200;
    private static final int BTN_A          = 0x1000; // Jump
    private static final int BTN_B          = 0x2000; // Bomb
    private static final int BTN_X          = 0x4000; // Whip
    private static final int BTN_Y          = 0x8000; // Rope

    private static final int CLUSTER_DPAD = 0;
    private static final int CLUSTER_ABXY = 1;
    private static final int CLUSTER_LB   = 2;
    private static final int CLUSTER_RB   = 3;
    private static final int CLUSTER_MENU = 4;
    private static final int CLUSTER_COUNT = 5;

    private static final int MAX_POINTERS = 16;

    private final AppPrefs prefs;
    private final float density;
    private EditListener editListener;

    private int opacityPct = 55;
    private float scale = 1.0f;
    private boolean haptics = true;
    private boolean editMode = false;

    // Normalized cluster centers (0..1 of view width/height)
    private final float[] cxNorm = new float[CLUSTER_COUNT];
    private final float[] cyNorm = new float[CLUSTER_COUNT];

    // Precomputed pixel centers
    private final float[] cxPx = new float[CLUSTER_COUNT];
    private final float[] cyPx = new float[CLUSTER_COUNT];

    // Pre-allocated paints and geometry
    private final Paint fillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint fillActivePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint strokePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint editOutlinePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint subTextPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint bannerBgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final RectF rectTmp = new RectF();
    private final RectF doneBtnRect = new RectF();
    private final RectF resetBtnRect = new RectF();

    // Pointer tracking (no boxing/allocations)
    private final int[] ptrIds = new int[MAX_POINTERS];
    private final int[] ptrRoles = new int[MAX_POINTERS]; // -1 none, 0..N cluster/button
    private int dpadPtrId = -1;
    private float dpadKnobX = 0f;
    private float dpadKnobY = 0f;

    // Edit drag state
    private int dragCluster = -1;
    private int dragPtrId = -1;
    private float dragOffX = 0f;
    private float dragOffY = 0f;

    // Deduplicated XInput output state
    private int activeButtons = 0;
    private int activeLx = 0;
    private int activeLy = 0;
    private int lastSentButtons = -1;
    private int lastSentLx = 0;
    private int lastSentLy = 0;

    // Derived layout radii in px
    private float dpadRadius = 0f;
    private float abxyBtnRadius = 0f;
    private float abxySpread = 0f;
    private float shoulderW = 0f;
    private float shoulderH = 0f;
    private float menuW = 0f;
    private float menuH = 0f;
    private float menuGap = 0f;

    public TouchOverlayView(Context context, AppPrefs prefs) {
        super(context);
        this.prefs = prefs;
        this.density = context.getResources().getDisplayMetrics().density;
        setLayerType(LAYER_TYPE_NONE, null);
        setFocusable(false);
        setClickable(false);

        strokePaint.setStyle(Paint.Style.STROKE);
        strokePaint.setStrokeWidth(Math.max(1.5f, 1.8f * density));

        editOutlinePaint.setStyle(Paint.Style.STROKE);
        editOutlinePaint.setStrokeWidth(Math.max(2f, 2.2f * density));
        editOutlinePaint.setColor(Color.argb(220, 96, 188, 255));

        textPaint.setTextAlign(Paint.Align.CENTER);
        textPaint.setFakeBoldText(true);

        subTextPaint.setTextAlign(Paint.Align.CENTER);

        bannerBgPaint.setColor(Color.argb(200, 18, 22, 30));

        for (int i = 0; i < MAX_POINTERS; i++) {
            ptrIds[i] = -1;
            ptrRoles[i] = -1;
        }
        reloadPrefs();
    }

    public void setEditListener(EditListener listener) {
        this.editListener = listener;
    }

    public void reloadPrefs() {
        prefs.reload();
        opacityPct = prefs.getTouchOpacity();
        scale = prefs.getTouchScale() / 100.0f;
        haptics = prefs.getTouchHaptics();

        cxNorm[CLUSTER_DPAD] = prefs.getFloat(AppPrefs.KEY_POS_DPAD_X, 0.14f, 0.05f, 0.48f);
        cyNorm[CLUSTER_DPAD] = prefs.getFloat(AppPrefs.KEY_POS_DPAD_Y, 0.72f, 0.25f, 0.90f);

        cxNorm[CLUSTER_ABXY] = prefs.getFloat(AppPrefs.KEY_POS_ABXY_X, 0.86f, 0.52f, 0.95f);
        cyNorm[CLUSTER_ABXY] = prefs.getFloat(AppPrefs.KEY_POS_ABXY_Y, 0.72f, 0.25f, 0.90f);

        cxNorm[CLUSTER_LB] = prefs.getFloat(AppPrefs.KEY_POS_LB_X, 0.11f, 0.05f, 0.45f);
        cyNorm[CLUSTER_LB] = prefs.getFloat(AppPrefs.KEY_POS_LB_Y, 0.28f, 0.08f, 0.65f);

        cxNorm[CLUSTER_RB] = prefs.getFloat(AppPrefs.KEY_POS_RB_X, 0.89f, 0.55f, 0.95f);
        cyNorm[CLUSTER_RB] = prefs.getFloat(AppPrefs.KEY_POS_RB_Y, 0.28f, 0.08f, 0.65f);

        cxNorm[CLUSTER_MENU] = prefs.getFloat(AppPrefs.KEY_POS_MENU_X, 0.50f, 0.25f, 0.75f);
        cyNorm[CLUSTER_MENU] = prefs.getFloat(AppPrefs.KEY_POS_MENU_Y, 0.10f, 0.05f, 0.40f);

        updatePaints();
        recomputeGeometry(getWidth(), getHeight());
        invalidate();
    }

    public boolean isEditMode() {
        return editMode;
    }

    public void setEditMode(boolean enabled) {
        if (this.editMode == enabled) return;
        this.editMode = enabled;
        dragCluster = -1;
        dragPtrId = -1;
        clearInputs();
        if (!enabled) {
            savePositions();
        }
        invalidate();
    }

    public void resetLayout() {
        prefs.resetTouchLayout();
        reloadPrefs();
    }

    public void clearInputs() {
        for (int i = 0; i < MAX_POINTERS; i++) {
            ptrIds[i] = -1;
            ptrRoles[i] = -1;
        }
        dpadPtrId = -1;
        dpadKnobX = 0f;
        dpadKnobY = 0f;
        activeButtons = 0;
        activeLx = 0;
        activeLy = 0;
        pushStateIfChanged();
        invalidate();
    }

    private void updatePaints() {
        int aFill = Math.round(opacityPct * 0.85f * 2.55f);
        int aAct = Math.min(255, Math.round(Math.min(100, opacityPct + 35) * 2.55f));
        int aStroke = Math.min(255, Math.round(Math.min(100, opacityPct + 25) * 2.55f));
        int aText = Math.min(255, Math.round(Math.min(100, opacityPct + 40) * 2.55f));

        fillPaint.setColor(Color.argb(aFill / 2, 24, 28, 38));
        fillActivePaint.setColor(Color.argb(aAct, 232, 168, 56));
        strokePaint.setColor(Color.argb(aStroke, 235, 240, 250));
        textPaint.setColor(Color.argb(aText, 255, 255, 255));
        subTextPaint.setColor(Color.argb(Math.max(80, aText - 40), 220, 228, 240));
    }

    private void recomputeGeometry(int w, int h) {
        if (w <= 0 || h <= 0) return;
        float base = Math.min(w, h) / 420f;
        float s = scale * Math.max(0.75f, Math.min(1.5f, base));

        dpadRadius = 56f * s;
        abxyBtnRadius = 26f * s;
        abxySpread = 38f * s;
        shoulderW = 68f * s;
        shoulderH = 30f * s;
        menuW = 62f * s;
        menuH = 26f * s;
        menuGap = 14f * s;

        textPaint.setTextSize(16f * s);
        subTextPaint.setTextSize(10.5f * s);

        for (int i = 0; i < CLUSTER_COUNT; i++) {
            cxPx[i] = cxNorm[i] * w;
            cyPx[i] = cyNorm[i] * h;
        }

        float bw = Math.min(w * 0.56f, 380f * density);
        float bh = 44f * density;
        float bx = (w - bw) * 0.5f;
        float by = 18f * density;
        float btnW = 92f * density;
        float btnH = 30f * density;
        resetBtnRect.set(bx + bw - btnW * 2f - 18f * density, by + (bh - btnH) * 0.5f,
                bx + bw - btnW - 10f * density, by + (bh + btnH) * 0.5f);
        doneBtnRect.set(bx + bw - btnW - 4f * density, by + (bh - btnH) * 0.5f,
                bx + bw - 4f * density, by + (bh + btnH) * 0.5f);
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        recomputeGeometry(w, h);
    }

    private void savePositions() {
        prefs.setFloat(AppPrefs.KEY_POS_DPAD_X, cxNorm[CLUSTER_DPAD]);
        prefs.setFloat(AppPrefs.KEY_POS_DPAD_Y, cyNorm[CLUSTER_DPAD]);
        prefs.setFloat(AppPrefs.KEY_POS_ABXY_X, cxNorm[CLUSTER_ABXY]);
        prefs.setFloat(AppPrefs.KEY_POS_ABXY_Y, cyNorm[CLUSTER_ABXY]);
        prefs.setFloat(AppPrefs.KEY_POS_LB_X, cxNorm[CLUSTER_LB]);
        prefs.setFloat(AppPrefs.KEY_POS_LB_Y, cyNorm[CLUSTER_LB]);
        prefs.setFloat(AppPrefs.KEY_POS_RB_X, cxNorm[CLUSTER_RB]);
        prefs.setFloat(AppPrefs.KEY_POS_RB_Y, cyNorm[CLUSTER_RB]);
        prefs.setFloat(AppPrefs.KEY_POS_MENU_X, cxNorm[CLUSTER_MENU]);
        prefs.setFloat(AppPrefs.KEY_POS_MENU_Y, cyNorm[CLUSTER_MENU]);
        prefs.save();
    }

    private void pushStateIfChanged() {
        if (activeButtons != lastSentButtons || activeLx != lastSentLx || activeLy != lastSentLy) {
            lastSentButtons = activeButtons;
            lastSentLx = activeLx;
            lastSentLy = activeLy;
            NativeBridge.setTouchState(activeButtons, activeLx, activeLy, 0, 0);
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

        // 1. Virtual stick / D-pad
        float dx = cxPx[CLUSTER_DPAD];
        float dy = cyPx[CLUSTER_DPAD];
        canvas.drawCircle(dx, dy, dpadRadius, fillPaint);
        canvas.drawCircle(dx, dy, dpadRadius, strokePaint);
        float knobR = dpadRadius * 0.42f;
        boolean dpadActive = (dpadPtrId != -1);
        canvas.drawCircle(dx + dpadKnobX, dy + dpadKnobY, knobR,
                dpadActive ? fillActivePaint : fillPaint);
        canvas.drawCircle(dx + dpadKnobX, dy + dpadKnobY, knobR, strokePaint);
        if (editMode) {
            canvas.drawCircle(dx, dy, dpadRadius + 6f * density, editOutlinePaint);
        }

        // 2. ABXY diamond (Y top=Rope, X left=Whip, B right=Bomb, A bottom=Jump)
        float ax = cxPx[CLUSTER_ABXY];
        float ay = cyPx[CLUSTER_ABXY];
        drawRoundBtn(canvas, ax, ay + abxySpread, abxyBtnRadius, "A", "JUMP", (activeButtons & BTN_A) != 0);
        drawRoundBtn(canvas, ax - abxySpread, ay, abxyBtnRadius, "X", "WHIP", (activeButtons & BTN_X) != 0);
        drawRoundBtn(canvas, ax + abxySpread, ay, abxyBtnRadius, "B", "BOMB", (activeButtons & BTN_B) != 0);
        drawRoundBtn(canvas, ax, ay - abxySpread, abxyBtnRadius, "Y", "ROPE", (activeButtons & BTN_Y) != 0);
        if (editMode) {
            float boxR = abxySpread + abxyBtnRadius + 6f * density;
            rectTmp.set(ax - boxR, ay - boxR, ax + boxR, ay + boxR);
            canvas.drawRoundRect(rectTmp, 16f * density, 16f * density, editOutlinePaint);
        }

        // 3. Shoulders (LB Door, RB Run)
        drawPillBtn(canvas, cxPx[CLUSTER_LB], cyPx[CLUSTER_LB], shoulderW, shoulderH,
                "LB / DOOR", (activeButtons & BTN_LB) != 0, editMode);
        drawPillBtn(canvas, cxPx[CLUSTER_RB], cyPx[CLUSTER_RB], shoulderW, shoulderH,
                "RB / RUN", (activeButtons & BTN_RB) != 0, editMode);

        // 4. Menu pills (BACK Journal, START Pause)
        float mx = cxPx[CLUSTER_MENU];
        float my = cyPx[CLUSTER_MENU];
        float offset = (menuW + menuGap) * 0.5f;
        drawPillBtn(canvas, mx - offset, my, menuW, menuH,
                "JRNL", (activeButtons & BTN_BACK) != 0, false);
        drawPillBtn(canvas, mx + offset, my, menuW, menuH,
                "PAUSE", (activeButtons & BTN_START) != 0, false);
        if (editMode) {
            float halfW = menuW + menuGap * 0.5f + 6f * density;
            float halfH = menuH * 0.5f + 6f * density;
            rectTmp.set(mx - halfW, my - halfH, mx + halfW, my + halfH);
            canvas.drawRoundRect(rectTmp, 12f * density, 12f * density, editOutlinePaint);
        }

        // 5. Edit mode banner
        if (editMode) {
            float bw = Math.min(w * 0.56f, 380f * density);
            float bh = 44f * density;
            float bx = (w - bw) * 0.5f;
            float by = 18f * density;
            rectTmp.set(bx, by, bx + bw, by + bh);
            canvas.drawRoundRect(rectTmp, 12f * density, 12f * density, bannerBgPaint);
            canvas.drawRoundRect(rectTmp, 12f * density, 12f * density, editOutlinePaint);

            float oldSz = textPaint.getTextSize();
            int oldColor = textPaint.getColor();
            Paint.Align oldAlign = textPaint.getTextAlign();

            textPaint.setTextSize(13f * density);
            textPaint.setColor(Color.WHITE);
            textPaint.setTextAlign(Paint.Align.LEFT);
            canvas.drawText("Drag controls", bx + 14f * density,
                    by + bh * 0.5f + 4.5f * density, textPaint);

            textPaint.setTextAlign(Paint.Align.CENTER);
            fillPaint.setColor(Color.argb(200, 62, 70, 88));
            canvas.drawRoundRect(resetBtnRect, 8f * density, 8f * density, fillPaint);
            canvas.drawText("Reset", resetBtnRect.centerX(),
                    resetBtnRect.centerY() + 4.5f * density, textPaint);

            fillPaint.setColor(Color.argb(230, 56, 142, 232));
            canvas.drawRoundRect(doneBtnRect, 8f * density, 8f * density, fillPaint);
            canvas.drawText("Done", doneBtnRect.centerX(),
                    doneBtnRect.centerY() + 4.5f * density, textPaint);

            textPaint.setTextSize(oldSz);
            textPaint.setColor(oldColor);
            textPaint.setTextAlign(oldAlign);
            updatePaints();
        }
    }

    private void drawRoundBtn(Canvas canvas, float cx, float cy, float r,
                              String label, String sub, boolean active) {
        canvas.drawCircle(cx, cy, r, active ? fillActivePaint : fillPaint);
        canvas.drawCircle(cx, cy, r, strokePaint);
        float baseline = cy + (textPaint.getTextSize() * 0.22f);
        canvas.drawText(label, cx, baseline - subTextPaint.getTextSize() * 0.25f, textPaint);
        canvas.drawText(sub, cx, baseline + subTextPaint.getTextSize() * 0.95f, subTextPaint);
    }

    private void drawPillBtn(Canvas canvas, float cx, float cy, float w, float h,
                             String label, boolean active, boolean outline) {
        rectTmp.set(cx - w * 0.5f, cy - h * 0.5f, cx + w * 0.5f, cy + h * 0.5f);
        float rad = h * 0.45f;
        canvas.drawRoundRect(rectTmp, rad, rad, active ? fillActivePaint : fillPaint);
        canvas.drawRoundRect(rectTmp, rad, rad, strokePaint);
        float oldSz = textPaint.getTextSize();
        textPaint.setTextSize(Math.min(oldSz * 0.72f, h * 0.44f));
        canvas.drawText(label, cx, cy + textPaint.getTextSize() * 0.35f, textPaint);
        textPaint.setTextSize(oldSz);
        if (outline) {
            rectTmp.inset(-5f * density, -5f * density);
            canvas.drawRoundRect(rectTmp, rad + 4f * density, rad + 4f * density, editOutlinePaint);
        }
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
                int pid = ev.getPointerId(idx);
                float x = ev.getX(idx);
                float y = ev.getY(idx);
                int hit = hitTestButton(x, y);
                if (hit != 0) {
                    setPtrRole(pid, hit);
                    if (hit == CLUSTER_DPAD + 1000) {
                        dpadPtrId = pid;
                        updateDpadFromPoint(x, y);
                    }
                    tickHaptic();
                    changed = true;
                } else {
                    return false;
                }
                break;
            }
            case MotionEvent.ACTION_MOVE: {
                int count = ev.getPointerCount();
                for (int i = 0; i < count; i++) {
                    int pid = ev.getPointerId(i);
                    if (pid == dpadPtrId) {
                        if (updateDpadFromPoint(ev.getX(i), ev.getY(i))) {
                            changed = true;
                        }
                    } else {
                        int slot = findPtrSlot(pid);
                        if (slot >= 0 && ptrRoles[slot] > 0 && ptrRoles[slot] != CLUSTER_DPAD + 1000) {
                            // Allow sliding thumb between ABXY buttons smoothly
                            int newHit = hitTestButton(ev.getX(i), ev.getY(i));
                            if (newHit != 0 && newHit != CLUSTER_DPAD + 1000 && newHit != ptrRoles[slot]) {
                                ptrRoles[slot] = newHit;
                                changed = true;
                            }
                        }
                    }
                }
                break;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
            case MotionEvent.ACTION_CANCEL: {
                if (action == MotionEvent.ACTION_CANCEL) {
                    clearInputs();
                    return true;
                }
                int pid = ev.getPointerId(idx);
                if (pid == dpadPtrId) {
                    dpadPtrId = -1;
                    dpadKnobX = 0f;
                    dpadKnobY = 0f;
                    changed = true;
                }
                if (clearPtrRole(pid)) {
                    changed = true;
                }
                break;
            }
        }

        if (changed) {
            recomputeButtonsAndAxes();
            pushStateIfChanged();
            invalidate();
            return true;
        }
        return hasAnyActivePointer();
    }

    private boolean handleEditTouch(MotionEvent ev) {
        final int action = ev.getActionMasked();
        final int idx = ev.getActionIndex();
        final float x = ev.getX(idx);
        final float y = ev.getY(idx);

        switch (action) {
            case MotionEvent.ACTION_DOWN: {
                if (doneBtnRect.contains(x, y)) {
                    setEditMode(false);
                    if (editListener != null) editListener.onEditFinished();
                    return true;
                }
                if (resetBtnRect.contains(x, y)) {
                    resetLayout();
                    return true;
                }
                dragCluster = hitTestCluster(x, y);
                if (dragCluster >= 0) {
                    dragPtrId = ev.getPointerId(idx);
                    dragOffX = cxPx[dragCluster] - x;
                    dragOffY = cyPx[dragCluster] - y;
                }
                return true;
            }
            case MotionEvent.ACTION_MOVE: {
                if (dragCluster >= 0) {
                    int pi = ev.findPointerIndex(dragPtrId);
                    if (pi >= 0) {
                        int w = getWidth();
                        int h = getHeight();
                        if (w > 0 && h > 0) {
                            float nx = (ev.getX(pi) + dragOffX) / w;
                            float ny = (ev.getY(pi) + dragOffY) / h;
                            cxNorm[dragCluster] = clamp(nx, 0.06f, 0.94f);
                            cyNorm[dragCluster] = clamp(ny, 0.06f, 0.92f);
                            cxPx[dragCluster] = cxNorm[dragCluster] * w;
                            cyPx[dragCluster] = cyNorm[dragCluster] * h;
                            invalidate();
                        }
                    }
                }
                return true;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL: {
                dragCluster = -1;
                dragPtrId = -1;
                return true;
            }
        }
        return true;
    }

    private int hitTestCluster(float x, float y) {
        if (dist(x, y, cxPx[CLUSTER_DPAD], cyPx[CLUSTER_DPAD]) <= dpadRadius * 1.2f) {
            return CLUSTER_DPAD;
        }
        float abxyR = abxySpread + abxyBtnRadius * 1.2f;
        if (dist(x, y, cxPx[CLUSTER_ABXY], cyPx[CLUSTER_ABXY]) <= abxyR) {
            return CLUSTER_ABXY;
        }
        if (hitPill(x, y, cxPx[CLUSTER_LB], cyPx[CLUSTER_LB], shoulderW, shoulderH)) {
            return CLUSTER_LB;
        }
        if (hitPill(x, y, cxPx[CLUSTER_RB], cyPx[CLUSTER_RB], shoulderW, shoulderH)) {
            return CLUSTER_RB;
        }
        if (hitPill(x, y, cxPx[CLUSTER_MENU], cyPx[CLUSTER_MENU], menuW * 2f + menuGap, menuH)) {
            return CLUSTER_MENU;
        }
        return -1;
    }

    // Returns XInput button mask, CLUSTER_DPAD + 1000 for stick, or 0 for miss.
    private int hitTestButton(float x, float y) {
        if (dist(x, y, cxPx[CLUSTER_DPAD], cyPx[CLUSTER_DPAD]) <= dpadRadius * 1.35f) {
            return CLUSTER_DPAD + 1000;
        }
        float ax = cxPx[CLUSTER_ABXY];
        float ay = cyPx[CLUSTER_ABXY];
        float br = abxyBtnRadius * 1.32f;
        if (dist(x, y, ax, ay + abxySpread) <= br) return BTN_A;
        if (dist(x, y, ax - abxySpread, ay) <= br) return BTN_X;
        if (dist(x, y, ax + abxySpread, ay) <= br) return BTN_B;
        if (dist(x, y, ax, ay - abxySpread) <= br) return BTN_Y;

        if (hitPill(x, y, cxPx[CLUSTER_LB], cyPx[CLUSTER_LB], shoulderW * 1.15f, shoulderH * 1.3f)) {
            return BTN_LB;
        }
        if (hitPill(x, y, cxPx[CLUSTER_RB], cyPx[CLUSTER_RB], shoulderW * 1.15f, shoulderH * 1.3f)) {
            return BTN_RB;
        }
        float mx = cxPx[CLUSTER_MENU];
        float my = cyPx[CLUSTER_MENU];
        float off = (menuW + menuGap) * 0.5f;
        if (hitPill(x, y, mx - off, my, menuW * 1.1f, menuH * 1.35f)) return BTN_BACK;
        if (hitPill(x, y, mx + off, my, menuW * 1.1f, menuH * 1.35f)) return BTN_START;
        return 0;
    }

    private boolean updateDpadFromPoint(float x, float y) {
        float dx = x - cxPx[CLUSTER_DPAD];
        float dy = y - cyPx[CLUSTER_DPAD];
        float maxR = dpadRadius * 0.68f;
        float d = (float) Math.hypot(dx, dy);
        float newX = dx;
        float newY = dy;
        if (d > maxR && d > 0f) {
            newX = dx * (maxR / d);
            newY = dy * (maxR / d);
        }
        boolean moved = Math.abs(newX - dpadKnobX) > 1.0f || Math.abs(newY - dpadKnobY) > 1.0f;
        dpadKnobX = newX;
        dpadKnobY = newY;
        return moved;
    }

    private void recomputeButtonsAndAxes() {
        int btns = 0;
        for (int i = 0; i < MAX_POINTERS; i++) {
            int role = ptrRoles[i];
            if (role > 0 && role != CLUSTER_DPAD + 1000) {
                btns |= role;
            }
        }
        int lx = 0;
        int ly = 0;
        if (dpadPtrId != -1) {
            float maxR = Math.max(1f, dpadRadius * 0.68f);
            float nx = clamp(dpadKnobX / maxR, -1f, 1f);
            float ny = clamp(dpadKnobY / maxR, -1f, 1f);
            lx = Math.round(nx * 32767f);
            ly = Math.round(-ny * 32767f); // XInput Y+ is up
            if (nx < -0.32f) btns |= BTN_DPAD_LEFT;
            else if (nx > 0.32f) btns |= BTN_DPAD_RIGHT;
            if (ny < -0.32f) btns |= BTN_DPAD_UP;
            else if (ny > 0.32f) btns |= BTN_DPAD_DOWN;
        }
        activeButtons = btns;
        activeLx = lx;
        activeLy = ly;
    }

    private void setPtrRole(int pid, int role) {
        int existing = findPtrSlot(pid);
        if (existing >= 0) {
            ptrRoles[existing] = role;
            return;
        }
        for (int i = 0; i < MAX_POINTERS; i++) {
            if (ptrIds[i] == -1) {
                ptrIds[i] = pid;
                ptrRoles[i] = role;
                return;
            }
        }
    }

    private boolean clearPtrRole(int pid) {
        int slot = findPtrSlot(pid);
        if (slot < 0) return false;
        ptrIds[slot] = -1;
        ptrRoles[slot] = -1;
        return true;
    }

    private int findPtrSlot(int pid) {
        for (int i = 0; i < MAX_POINTERS; i++) {
            if (ptrIds[i] == pid) return i;
        }
        return -1;
    }

    private boolean hasAnyActivePointer() {
        for (int i = 0; i < MAX_POINTERS; i++) {
            if (ptrIds[i] != -1) return true;
        }
        return false;
    }

    private static boolean hitPill(float x, float y, float cx, float cy, float w, float h) {
        return Math.abs(x - cx) <= w * 0.5f && Math.abs(y - cy) <= h * 0.5f;
    }

    private static float dist(float x1, float y1, float x2, float y2) {
        return (float) Math.hypot(x2 - x1, y2 - y1);
    }

    private static float clamp(float v, float lo, float hi) {
        return Math.max(lo, Math.min(hi, v));
    }
}
