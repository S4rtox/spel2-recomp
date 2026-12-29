package com.spel2recomp.app;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RadialGradient;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Shader;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.util.HashMap;
import java.util.Map;

/**
 * Carved volcanic-stone & brushed-gold medallion renderer for Spelunky 2 touch controls.
 *
 * Supports 3-tier asset resolution:
 *   - "sprites": bundled BYOC Spel2.exe icons (assets/spel2_icons/) -> built-in Temple Gold vectors
 *   - "vector":  built-in Temple Gold vectors only
 *   - "custom":  user/modded PNGs from external or internal touch_skin/ -> bundled sprites -> vectors
 *
 * Pre-renders every medallion state into cached Bitmaps so TouchOverlayView.onDraw()
 * performs zero allocations and minimal GPU overdraw.
 */
public final class TouchIconRenderer {
    public static final int STATE_NORMAL  = 0;
    public static final int STATE_PRESSED = 1;
    public static final int STATE_LATCHED = 2;

    private static final String ASSET_ICON_DIR = "spel2_icons";

    private static final Map<String, String[]> SKIN_ALIASES = new HashMap<>();
    static {
        SKIN_ALIASES.put("jump",     new String[]{"jump.png", "a.png"});
        SKIN_ALIASES.put("whip",     new String[]{"whip.png", "x.png"});
        SKIN_ALIASES.put("bomb",     new String[]{"bomb.png", "b.png"});
        SKIN_ALIASES.put("rope",     new String[]{"rope.png", "y.png"});
        SKIN_ALIASES.put("door",     new String[]{"door.png", "rb.png"});
        SKIN_ALIASES.put("run",      new String[]{"run.png", "lb.png"});
        SKIN_ALIASES.put("journal",  new String[]{"journal.png", "back.png"});
        SKIN_ALIASES.put("pause",    new String[]{"pause.png", "start.png"});
        SKIN_ALIASES.put("lt",       new String[]{"lt.png"});
        SKIN_ALIASES.put("rt",       new String[]{"rt.png"});
        SKIN_ALIASES.put("up",       new String[]{"up.png", "dpad_up.png"});
        SKIN_ALIASES.put("down",     new String[]{"down.png", "dpad_down.png"});
        SKIN_ALIASES.put("left",     new String[]{"left.png", "dpad_left.png"});
        SKIN_ALIASES.put("right",    new String[]{"right.png", "dpad_right.png"});
        SKIN_ALIASES.put("settings", new String[]{"settings.png", "gear.png"});
        SKIN_ALIASES.put("bg_normal",  new String[]{"bg_normal.png", "frame.png"});
        SKIN_ALIASES.put("bg_pressed", new String[]{"bg_pressed.png", "frame_pressed.png"});
        SKIN_ALIASES.put("stick_base", new String[]{"stick_base.png"});
        SKIN_ALIASES.put("stick_knob", new String[]{"stick_knob.png"});
    }

    private final Context ctx;
    private String theme = "sprites";

    // Cache of decoded raw PNG icons (key -> Bitmap, null sentinel absent from map)
    private final Map<String, Bitmap> rawIconCache = new HashMap<>();
    // Cache of final composed medallions (key -> Bitmap)
    private final Map<String, Bitmap> composedCache = new HashMap<>();
    // Lowercase filename -> File index for custom skin folders
    private final Map<String, File> customFileIndex = new HashMap<>();

    public TouchIconRenderer(Context ctx) {
        this.ctx = ctx.getApplicationContext();
        forceReloadTheme("sprites");
    }

    public static boolean hasBundledSprites(Context ctx) {
        try {
            String[] list = ctx.getAssets().list(ASSET_ICON_DIR);
            if (list == null) return false;
            for (String name : list) {
                if (name.toLowerCase(java.util.Locale.US).endsWith(".png")) return true;
            }
        } catch (IOException ignored) {}
        return false;
    }

    public static boolean hasCustomSkin(Context ctx) {
        return dirHasPng(AppPrefs.getExternalSkinDir(ctx))
                || dirHasPng(AppPrefs.getInternalSkinDir(ctx));
    }

    private static boolean dirHasPng(File dir) {
        if (dir == null || !dir.isDirectory()) return false;
        File[] files = dir.listFiles();
        if (files == null) return false;
        for (File f : files) {
            if (f.isFile() && f.getName().toLowerCase(java.util.Locale.US).endsWith(".png")) {
                return true;
            }
        }
        return false;
    }

    public void reloadTheme(String newTheme) {
        String normalized = (newTheme == null || newTheme.isEmpty()) ? "sprites" : newTheme;
        if (normalized.equalsIgnoreCase(this.theme)
                && !"custom".equalsIgnoreCase(normalized)
                && !composedCache.isEmpty()) {
            return;
        }
        forceReloadTheme(normalized);
    }

    public void forceReloadTheme(String newTheme) {
        this.theme = (newTheme == null || newTheme.isEmpty()) ? "sprites" : newTheme;
        release();
        indexCustomSkinDir(AppPrefs.getInternalSkinDir(ctx));
        // External drop-in takes precedence over internal imported folder
        indexCustomSkinDir(AppPrefs.getExternalSkinDir(ctx));
    }

    private void indexCustomSkinDir(File dir) {
        if (dir == null || !dir.isDirectory()) return;
        File[] files = dir.listFiles();
        if (files == null) return;
        for (File f : files) {
            if (f.isFile() && f.length() > 0 && f.length() <= 4 * 1024 * 1024) {
                String lower = f.getName().toLowerCase(java.util.Locale.US);
                if (lower.endsWith(".png")) {
                    customFileIndex.put(lower, f);
                }
            }
        }
    }

    public void release() {
        // Do NOT call Bitmap.recycle() here: cached medallions may still be held by
        // ImageView (settingsButton) or queued HWUI DisplayLists during visibility transitions.
        composedCache.clear();
        rawIconCache.clear();
        customFileIndex.clear();
    }

    public Bitmap getButtonMedallion(String iconKey, int diameterPx, int state) {
        int d = Math.max(24, diameterPx);
        String key = "btn_" + iconKey + "_" + d + "_" + state;
        Bitmap cached = composedCache.get(key);
        if (cached != null && !cached.isRecycled()) return cached;

        Bitmap bmp = Bitmap.createBitmap(d, d, Bitmap.Config.ARGB_8888);
        Canvas c = new Canvas(bmp);

        Bitmap customBg = "custom".equalsIgnoreCase(theme)
                ? resolveRawIcon(state == STATE_NORMAL ? "bg_normal" : "bg_pressed")
                : null;
        if (customBg != null) {
            Paint bp = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
            RectF dst = new RectF(0, 0, d, d);
            c.drawBitmap(customBg, null, dst, bp);
        } else {
            drawCarvedMedallionFrame(c, d, state);
        }

        float scaleInner = (state == STATE_PRESSED) ? 0.92f : 1.0f;
        c.save();
        c.translate(d * 0.5f, d * 0.5f);
        c.scale(scaleInner, scaleInner);
        c.translate(-d * 0.5f, -d * 0.5f);

        Bitmap sprite = resolveIconForTheme(iconKey);
        if (sprite != null) {
            drawBitmapCentered(c, sprite, d, 0.62f, state == STATE_PRESSED);
        } else {
            drawVectorIcon(c, iconKey, d, state);
        }
        c.restore();

        composedCache.put(key, bmp);
        return bmp;
    }

    public Bitmap renderSettingsMedallion(int diameterPx) {
        return getButtonMedallion("settings", diameterPx, STATE_NORMAL);
    }

    public Bitmap getStickBase(int diameterPx) {
        int d = Math.max(48, diameterPx);
        String key = "stick_base_" + d;
        Bitmap cached = composedCache.get(key);
        if (cached != null && !cached.isRecycled()) return cached;

        Bitmap bmp = Bitmap.createBitmap(d, d, Bitmap.Config.ARGB_8888);
        Canvas c = new Canvas(bmp);

        Bitmap custom = "custom".equalsIgnoreCase(theme) ? resolveRawIcon("stick_base") : null;
        if (custom != null) {
            Paint bp = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
            c.drawBitmap(custom, null, new RectF(0, 0, d, d), bp);
        } else {
            float cx = d * 0.5f;
            float cy = d * 0.5f;
            float r = d * 0.46f;
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);

            // Soft outer halo
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(d * 0.035f);
            p.setColor(Color.argb(120, 0, 0, 0));
            c.drawCircle(cx, cy, r + d * 0.015f, p);

            // Translucent dark obsidian compass well
            p.setStyle(Paint.Style.FILL);
            p.setShader(new RadialGradient(cx, cy, r,
                    Color.argb(72, 22, 18, 14),
                    Color.argb(150, 14, 11, 8),
                    Shader.TileMode.CLAMP));
            c.drawCircle(cx, cy, r, p);
            p.setShader(null);

            // Brushed gold outer rim
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(Math.max(2f, d * 0.038f));
            p.setShader(new LinearGradient(0, 0, d, d,
                    Color.rgb(242, 204, 112), Color.rgb(156, 106, 36), Shader.TileMode.CLAMP));
            c.drawCircle(cx, cy, r, p);
            p.setShader(null);

            // Subtle inner guide ring
            p.setStrokeWidth(Math.max(1f, d * 0.012f));
            p.setColor(Color.argb(110, 232, 192, 104));
            c.drawCircle(cx, cy, r * 0.64f, p);

            // Recessed cardinal direction triangles (BOTW/Hades style)
            Paint triFill = new Paint(Paint.ANTI_ALIAS_FLAG);
            triFill.setStyle(Paint.Style.FILL);
            triFill.setColor(Color.argb(155, 190, 155, 88));
            Paint triStroke = new Paint(Paint.ANTI_ALIAS_FLAG);
            triStroke.setStyle(Paint.Style.STROKE);
            triStroke.setStrokeWidth(Math.max(1f, d * 0.01f));
            triStroke.setColor(Color.argb(180, 20, 14, 10));

            Path tri = new Path();
            float dist = r * 0.80f;
            float sz = d * 0.058f;
            // Up
            tri.moveTo(cx, cy - dist - sz * 0.7f);
            tri.lineTo(cx - sz * 0.75f, cy - dist + sz * 0.5f);
            tri.lineTo(cx + sz * 0.75f, cy - dist + sz * 0.5f);
            tri.close();
            // Down
            tri.moveTo(cx, cy + dist + sz * 0.7f);
            tri.lineTo(cx - sz * 0.75f, cy + dist - sz * 0.5f);
            tri.lineTo(cx + sz * 0.75f, cy + dist - sz * 0.5f);
            tri.close();
            // Left
            tri.moveTo(cx - dist - sz * 0.7f, cy);
            tri.lineTo(cx - dist + sz * 0.5f, cy - sz * 0.75f);
            tri.lineTo(cx - dist + sz * 0.5f, cy + sz * 0.75f);
            tri.close();
            // Right
            tri.moveTo(cx + dist + sz * 0.7f, cy);
            tri.lineTo(cx + dist - sz * 0.5f, cy - sz * 0.75f);
            tri.lineTo(cx + dist - sz * 0.5f, cy + sz * 0.75f);
            tri.close();
            c.drawPath(tri, triFill);
            c.drawPath(tri, triStroke);
        }

        composedCache.put(key, bmp);
        return bmp;
    }

    public Bitmap getStickKnob(int diameterPx, boolean active) {
        int d = Math.max(24, diameterPx);
        String key = "stick_knob_" + d + "_" + (active ? 1 : 0);
        Bitmap cached = composedCache.get(key);
        if (cached != null && !cached.isRecycled()) return cached;

        Bitmap bmp = Bitmap.createBitmap(d, d, Bitmap.Config.ARGB_8888);
        Canvas c = new Canvas(bmp);

        Bitmap custom = "custom".equalsIgnoreCase(theme) ? resolveRawIcon("stick_knob") : null;
        if (custom != null) {
            Paint bp = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
            if (active) bp.setColorFilter(new android.graphics.PorterDuffColorFilter(
                    Color.argb(65, 255, 200, 90), android.graphics.PorterDuff.Mode.SRC_ATOP));
            c.drawBitmap(custom, null, new RectF(0, 0, d, d), bp);
        } else {
            float cx = d * 0.5f;
            float cy = d * 0.5f;
            float r = d * 0.44f;
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);

            // Drop shadow
            p.setColor(Color.argb(145, 0, 0, 0));
            c.drawCircle(cx, cy + d * 0.03f, r + d * 0.02f, p);

            // Outer gold ring
            p.setShader(new LinearGradient(0, 0, d, d,
                    active ? Color.rgb(255, 232, 152) : Color.rgb(235, 194, 98),
                    active ? Color.rgb(196, 114, 24) : Color.rgb(138, 92, 32),
                    Shader.TileMode.CLAMP));
            c.drawCircle(cx, cy, r, p);
            p.setShader(null);

            // Dark inner recess
            float innerR = r * 0.80f;
            p.setShader(new RadialGradient(cx - innerR * 0.25f, cy - innerR * 0.30f, innerR * 1.2f,
                    active ? Color.rgb(245, 184, 65) : Color.rgb(58, 46, 35),
                    active ? Color.rgb(165, 86, 18) : Color.rgb(20, 16, 12),
                    Shader.TileMode.CLAMP));
            c.drawCircle(cx, cy, innerR, p);
            p.setShader(null);

            // Subtle concentric thumb grip ring
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(Math.max(1.2f, d * 0.028f));
            p.setColor(active ? Color.argb(200, 255, 242, 198) : Color.argb(135, 232, 192, 106));
            c.drawCircle(cx, cy, innerR * 0.56f, p);
        }

        composedCache.put(key, bmp);
        return bmp;
    }

    private void drawCarvedMedallionFrame(Canvas c, int d, int state) {
        float cx = d * 0.5f;
        float cy = d * 0.5f;
        float rOuter = d * 0.455f;
        float ringW = Math.max(2.5f, d * 0.062f);

        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);

        // Soft outer shadow halo
        p.setStyle(Paint.Style.FILL);
        p.setColor(Color.argb(145, 0, 0, 0));
        c.drawCircle(cx, cy + d * 0.018f, rOuter + d * 0.026f, p);

        // Latched persistent outer glow halo
        if (state == STATE_LATCHED) {
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(Math.max(2f, d * 0.036f));
            p.setColor(Color.argb(210, 96, 230, 168));
            c.drawCircle(cx, cy, rOuter + d * 0.022f, p);
        }

        // Brushed gold/bronze beveled outer ring
        int topGold = (state == STATE_PRESSED) ? Color.rgb(255, 229, 146)
                : (state == STATE_LATCHED ? Color.rgb(160, 242, 196) : Color.rgb(242, 201, 107));
        int botGold = (state == STATE_PRESSED) ? Color.rgb(198, 122, 24)
                : (state == STATE_LATCHED ? Color.rgb(54, 152, 102) : Color.rgb(148, 98, 30));

        p.setStyle(Paint.Style.FILL);
        p.setShader(new LinearGradient(cx - rOuter, cy - rOuter, cx + rOuter, cy + rOuter,
                topGold, botGold, Shader.TileMode.CLAMP));
        c.drawCircle(cx, cy, rOuter, p);
        p.setShader(null);

        // Recessed dark bronze groove ring
        float rGroove = rOuter - ringW * 0.78f;
        p.setColor(Color.rgb(36, 25, 15));
        c.drawCircle(cx, cy, rGroove, p);

        // Carved volcanic stone / torchlight interior
        float rInner = rGroove - Math.max(1.5f, d * 0.018f);
        if (state == STATE_PRESSED) {
            p.setShader(new RadialGradient(cx, cy - rInner * 0.15f, rInner * 1.15f,
                    Color.rgb(245, 184, 65), Color.rgb(156, 78, 16), Shader.TileMode.CLAMP));
        } else if (state == STATE_LATCHED) {
            p.setShader(new RadialGradient(cx, cy - rInner * 0.15f, rInner * 1.15f,
                    Color.rgb(58, 92, 72), Color.rgb(20, 38, 30), Shader.TileMode.CLAMP));
        } else {
            p.setShader(new RadialGradient(cx, cy - rInner * 0.18f, rInner * 1.15f,
                    Color.rgb(52, 42, 33), Color.rgb(20, 16, 12), Shader.TileMode.CLAMP));
        }
        c.drawCircle(cx, cy, rInner, p);
        p.setShader(null);

        // Subtle inner hairline accent ring
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(Math.max(1f, d * 0.013f));
        p.setColor(state == STATE_PRESSED
                ? Color.argb(190, 255, 244, 200)
                : Color.argb(120, 232, 192, 102));
        c.drawCircle(cx, cy, rInner - d * 0.018f, p);

        // 4 cardinal temple diamond accents on the gold bevel
        p.setStyle(Paint.Style.FILL);
        p.setColor(state == STATE_PRESSED ? Color.rgb(255, 248, 214) : Color.rgb(56, 40, 22));
        float accentDist = rOuter - ringW * 0.40f;
        float ar = Math.max(1.8f, d * 0.022f);
        Path diamond = new Path();
        for (int i = 0; i < 4; i++) {
            float ax = cx + (i == 1 ? accentDist : (i == 3 ? -accentDist : 0f));
            float ay = cy + (i == 2 ? accentDist : (i == 0 ? -accentDist : 0f));
            diamond.reset();
            diamond.moveTo(ax, ay - ar);
            diamond.lineTo(ax + ar, ay);
            diamond.lineTo(ax, ay + ar);
            diamond.lineTo(ax - ar, ay);
            diamond.close();
            c.drawPath(diamond, p);
        }
    }

    private Bitmap resolveIconForTheme(String iconKey) {
        if ("vector".equalsIgnoreCase(theme)) {
            return null;
        }
        if ("custom".equalsIgnoreCase(theme)) {
            Bitmap custom = resolveRawIcon(iconKey);
            if (custom != null) return custom;
            return resolveBundledAssetIcon(iconKey);
        }
        // "sprites" (default): bundled BYOC Spelunky 2 icons, else Temple Gold vector
        return resolveBundledAssetIcon(iconKey);
    }

    private Bitmap resolveRawIcon(String key) {
        String cacheKey = "custom:" + key;
        if (rawIconCache.containsKey(cacheKey)) {
            return rawIconCache.get(cacheKey);
        }
        String[] aliases = SKIN_ALIASES.get(key);
        Bitmap decoded = null;
        if (aliases != null) {
            for (String name : aliases) {
                File f = customFileIndex.get(name.toLowerCase(java.util.Locale.US));
                if (f != null && f.isFile()) {
                    decoded = BitmapFactory.decodeFile(f.getAbsolutePath());
                    if (decoded != null) break;
                }
            }
        }
        rawIconCache.put(cacheKey, decoded);
        return decoded;
    }

    private Bitmap resolveBundledAssetIcon(String key) {
        String cacheKey = "asset:" + key;
        if (rawIconCache.containsKey(cacheKey)) {
            return rawIconCache.get(cacheKey);
        }
        Bitmap decoded = null;
        String path = ASSET_ICON_DIR + "/" + key + ".png";
        try (InputStream in = ctx.getAssets().open(path)) {
            decoded = BitmapFactory.decodeStream(in);
        } catch (IOException ignored) {
            // Optional icon not bundled; fall back cleanly to built-in Temple Gold vector.
        }
        rawIconCache.put(cacheKey, decoded);
        return decoded;
    }

    private static void drawBitmapCentered(Canvas c, Bitmap bmp, int d, float fraction, boolean bright) {
        int bw = bmp.getWidth();
        int bh = bmp.getHeight();
        if (bw <= 0 || bh <= 0) return;
        float maxBox = d * fraction;
        float ratio = Math.min(maxBox / bw, maxBox / bh);
        float drawW = bw * ratio;
        float drawH = bh * ratio;
        float left = (d - drawW) * 0.5f;
        float top = (d - drawH) * 0.5f;

        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
        // Subtle dark drop shadow beneath sprite for crisp separation on dark stone
        Rect src = new Rect(0, 0, bw, bh);
        RectF shadowDst = new RectF(left, top + d * 0.025f, left + drawW, top + drawH + d * 0.025f);
        p.setColorFilter(new android.graphics.PorterDuffColorFilter(
                Color.argb(145, 10, 6, 4), android.graphics.PorterDuff.Mode.SRC_IN));
        c.drawBitmap(bmp, src, shadowDst, p);

        p.setColorFilter(bright
                ? new android.graphics.PorterDuffColorFilter(
                        Color.argb(55, 255, 240, 185), android.graphics.PorterDuff.Mode.SRC_ATOP)
                : null);
        RectF dst = new RectF(left, top, left + drawW, top + drawH);
        c.drawBitmap(bmp, src, dst, p);
    }

    private static void drawVectorIcon(Canvas c, String key, int d, int state) {
        int mainColor = (state == STATE_PRESSED) ? Color.rgb(34, 22, 10) : Color.rgb(250, 232, 186);
        int accentColor = (state == STATE_PRESSED) ? Color.rgb(255, 248, 212) : Color.rgb(242, 186, 66);
        int shadowColor = Color.argb(150, 12, 8, 4);

        // Two-pass draw: dark offset drop shadow, then crisp ivory-gold glyph
        drawVectorGlyphPass(c, key, d, d * 0.022f, shadowColor, shadowColor);
        drawVectorGlyphPass(c, key, d, 0f, mainColor, accentColor);
    }

    private static void drawVectorGlyphPass(Canvas c, String key, int d, float yOff,
                                            int mainColor, int accentColor) {
        float cx = d * 0.5f;
        float cy = d * 0.5f + yOff;
        float u = d * 0.24f; // unit half-extent

        Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(mainColor);

        Paint stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
        stroke.setStyle(Paint.Style.STROKE);
        stroke.setStrokeCap(Paint.Cap.ROUND);
        stroke.setStrokeJoin(Paint.Join.ROUND);
        stroke.setStrokeWidth(Math.max(2f, d * 0.068f));
        stroke.setColor(mainColor);

        Path path = new Path();

        switch (key) {
            case "jump": {
                // Bold stacked upward chevrons
                for (int i = 0; i < 2; i++) {
                    float oy = (i == 0 ? -u * 0.22f : u * 0.34f);
                    path.reset();
                    path.moveTo(cx - u * 0.72f, cy + oy + u * 0.28f);
                    path.lineTo(cx, cy + oy - u * 0.34f);
                    path.lineTo(cx + u * 0.72f, cy + oy + u * 0.28f);
                    stroke.setColor(i == 0 ? mainColor : accentColor);
                    c.drawPath(path, stroke);
                }
                break;
            }
            case "whip": {
                // Coiled explorer's whip curve + handle + crack spark
                stroke.setStrokeWidth(Math.max(2f, d * 0.056f));
                path.moveTo(cx - u * 0.68f, cy + u * 0.60f);
                path.lineTo(cx - u * 0.34f, cy + u * 0.26f);
                path.cubicTo(cx + u * 0.15f, cy - u * 0.22f,
                        cx - u * 0.45f, cy - u * 0.66f,
                        cx + u * 0.28f, cy - u * 0.50f);
                path.cubicTo(cx + u * 0.72f, cy - u * 0.38f,
                        cx + u * 0.70f, cy + u * 0.08f,
                        cx + u * 0.44f, cy + u * 0.18f);
                c.drawPath(path, stroke);
                // Crack star at tip
                fill.setColor(accentColor);
                float sx = cx + u * 0.46f;
                float sy = cy + u * 0.22f;
                drawFourPointStar(c, sx, sy, u * 0.28f, fill);
                break;
            }
            case "bomb": {
                // Round iron bomb + cap + curved fuse + spark
                float br = u * 0.64f;
                float by = cy + u * 0.16f;
                c.drawCircle(cx - u * 0.08f, by, br, fill);
                // Collar
                c.drawRect(cx + u * 0.08f, by - br - u * 0.08f,
                        cx + u * 0.42f, by - br + u * 0.18f, fill);
                // Fuse
                stroke.setStrokeWidth(Math.max(1.8f, d * 0.044f));
                stroke.setColor(accentColor);
                path.moveTo(cx + u * 0.26f, by - br - u * 0.08f);
                path.quadTo(cx + u * 0.46f, cy - u * 0.78f, cx + u * 0.70f, cy - u * 0.50f);
                c.drawPath(path, stroke);
                fill.setColor(accentColor);
                drawFourPointStar(c, cx + u * 0.72f, cy - u * 0.50f, u * 0.28f, fill);
                break;
            }
            case "rope": {
                // Coiled golden rope loop + top knot
                stroke.setStrokeWidth(Math.max(2f, d * 0.056f));
                RectF loop = new RectF(cx - u * 0.62f, cy - u * 0.30f, cx + u * 0.62f, cy + u * 0.68f);
                c.drawOval(loop, stroke);
                loop.inset(u * 0.22f, u * 0.20f);
                stroke.setColor(accentColor);
                c.drawOval(loop, stroke);
                // Top vertical knot tie
                stroke.setColor(mainColor);
                c.drawLine(cx, cy - u * 0.70f, cx, cy - u * 0.12f, stroke);
                break;
            }
            case "door": {
                // Carved temple archway doorway
                stroke.setStrokeWidth(Math.max(2f, d * 0.058f));
                path.moveTo(cx - u * 0.58f, cy + u * 0.68f);
                path.lineTo(cx - u * 0.58f, cy - u * 0.10f);
                RectF arch = new RectF(cx - u * 0.58f, cy - u * 0.68f, cx + u * 0.58f, cy + u * 0.48f);
                path.arcTo(arch, 180f, 180f, false);
                path.lineTo(cx + u * 0.58f, cy + u * 0.68f);
                path.close();
                c.drawPath(path, stroke);
                // Inner glowing doorway threshold
                fill.setColor(accentColor);
                path.reset();
                path.moveTo(cx - u * 0.28f, cy + u * 0.64f);
                path.lineTo(cx - u * 0.28f, cy - u * 0.04f);
                RectF inArch = new RectF(cx - u * 0.28f, cy - u * 0.36f, cx + u * 0.28f, cy + u * 0.28f);
                path.arcTo(inArch, 180f, 180f, false);
                path.lineTo(cx + u * 0.28f, cy + u * 0.64f);
                path.close();
                c.drawPath(path, fill);
                break;
            }
            case "run": {
                // Dynamic winged dash boot / forward sprint lines
                stroke.setStrokeWidth(Math.max(2f, d * 0.062f));
                path.moveTo(cx - u * 0.12f, cy - u * 0.42f);
                path.lineTo(cx + u * 0.56f, cy);
                path.lineTo(cx - u * 0.12f, cy + u * 0.42f);
                c.drawPath(path, stroke);
                stroke.setColor(accentColor);
                c.drawLine(cx - u * 0.72f, cy - u * 0.28f, cx - u * 0.28f, cy - u * 0.28f, stroke);
                c.drawLine(cx - u * 0.80f, cy, cx - u * 0.04f, cy, stroke);
                c.drawLine(cx - u * 0.72f, cy + u * 0.28f, cx - u * 0.28f, cy + u * 0.28f, stroke);
                break;
            }
            case "journal": {
                // Open two-page explorer's journal
                stroke.setStrokeWidth(Math.max(1.8f, d * 0.050f));
                path.moveTo(cx, cy - u * 0.36f);
                path.lineTo(cx - u * 0.70f, cy - u * 0.52f);
                path.lineTo(cx - u * 0.70f, cy + u * 0.42f);
                path.lineTo(cx, cy + u * 0.58f);
                path.lineTo(cx + u * 0.70f, cy + u * 0.42f);
                path.lineTo(cx + u * 0.70f, cy - u * 0.52f);
                path.close();
                c.drawPath(path, stroke);
                c.drawLine(cx, cy - u * 0.36f, cx, cy + u * 0.58f, stroke);
                break;
            }
            case "pause": {
                // Twin beveled vertical pause bars
                float bw = u * 0.28f;
                float bh = u * 0.62f;
                float gap = u * 0.24f;
                float rr = bw * 0.35f;
                c.drawRoundRect(new RectF(cx - gap - bw, cy - bh, cx - gap, cy + bh), rr, rr, fill);
                c.drawRoundRect(new RectF(cx + gap, cy - bh, cx + gap + bw, cy + bh), rr, rr, fill);
                break;
            }
            case "lt": {
                // Explorer compass / eye
                stroke.setStrokeWidth(Math.max(1.8f, d * 0.050f));
                c.drawCircle(cx, cy, u * 0.62f, stroke);
                fill.setColor(accentColor);
                path.moveTo(cx, cy - u * 0.46f);
                path.lineTo(cx + u * 0.16f, cy);
                path.lineTo(cx, cy + u * 0.46f);
                path.lineTo(cx - u * 0.16f, cy);
                path.close();
                c.drawPath(path, fill);
                break;
            }
            case "rt": {
                // Double forward boost chevrons
                for (int i = 0; i < 2; i++) {
                    float ox = (i == 0 ? -u * 0.32f : u * 0.26f);
                    path.reset();
                    path.moveTo(cx + ox - u * 0.28f, cy - u * 0.48f);
                    path.lineTo(cx + ox + u * 0.26f, cy);
                    path.lineTo(cx + ox - u * 0.28f, cy + u * 0.48f);
                    stroke.setColor(i == 0 ? accentColor : mainColor);
                    c.drawPath(path, stroke);
                }
                break;
            }
            case "up":
                drawChevron(c, cx, cy, u, 0f, stroke);
                break;
            case "right":
                drawChevron(c, cx, cy, u, 90f, stroke);
                break;
            case "down":
                drawChevron(c, cx, cy, u, 180f, stroke);
                break;
            case "left":
                drawChevron(c, cx, cy, u, 270f, stroke);
                break;
            case "settings":
            default: {
                // 8-tooth carved gear
                float rOuter = u * 0.78f;
                float rBase = u * 0.54f;
                float rHole = u * 0.26f;
                path.reset();
                for (int i = 0; i < 8; i++) {
                    double a0 = (i * 45.0 - 11.0) * Math.PI / 180.0;
                    double a1 = (i * 45.0 - 7.0) * Math.PI / 180.0;
                    double a2 = (i * 45.0 + 7.0) * Math.PI / 180.0;
                    double a3 = (i * 45.0 + 11.0) * Math.PI / 180.0;
                    float x0 = cx + (float) Math.cos(a0) * rBase;
                    float y0 = cy + (float) Math.sin(a0) * rBase;
                    if (i == 0) path.moveTo(x0, y0);
                    else path.lineTo(x0, y0);
                    path.lineTo(cx + (float) Math.cos(a1) * rOuter, cy + (float) Math.sin(a1) * rOuter);
                    path.lineTo(cx + (float) Math.cos(a2) * rOuter, cy + (float) Math.sin(a2) * rOuter);
                    path.lineTo(cx + (float) Math.cos(a3) * rBase, cy + (float) Math.sin(a3) * rBase);
                }
                path.close();
                c.drawPath(path, fill);
                // Punch center hole visually with dark stone
                Paint hole = new Paint(Paint.ANTI_ALIAS_FLAG);
                hole.setColor(Color.rgb(30, 24, 18));
                c.drawCircle(cx, cy, rHole, hole);
                stroke.setStrokeWidth(Math.max(1.2f, d * 0.025f));
                stroke.setColor(accentColor);
                c.drawCircle(cx, cy, rHole, stroke);
                break;
            }
        }
    }

    private static void drawChevron(Canvas c, float cx, float cy, float u, float rotDeg, Paint stroke) {
        c.save();
        c.rotate(rotDeg, cx, cy);
        Path p = new Path();
        p.moveTo(cx - u * 0.56f, cy + u * 0.26f);
        p.lineTo(cx, cy - u * 0.34f);
        p.lineTo(cx + u * 0.56f, cy + u * 0.26f);
        c.drawPath(p, stroke);
        c.restore();
    }

    private static void drawFourPointStar(Canvas c, float cx, float cy, float r, Paint p) {
        Path s = new Path();
        float inner = r * 0.30f;
        s.moveTo(cx, cy - r);
        s.lineTo(cx + inner, cy - inner);
        s.lineTo(cx + r, cy);
        s.lineTo(cx + inner, cy + inner);
        s.lineTo(cx, cy + r);
        s.lineTo(cx - inner, cy + inner);
        s.lineTo(cx - r, cy);
        s.lineTo(cx - inner, cy - inner);
        s.close();
        c.drawPath(s, p);
    }
}
