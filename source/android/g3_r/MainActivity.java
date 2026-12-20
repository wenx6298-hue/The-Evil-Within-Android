package com.tew1.recomp.tew1;

import android.app.Activity;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.res.Configuration;
import android.database.Cursor;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.provider.OpenableColumns;
import android.util.Log;
import android.view.DisplayCutout;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.PixelCopy;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import org.json.JSONObject;

public final class MainActivity extends Activity implements SurfaceHolder.Callback {
    private static final String TAG = "TEW1_G3_R";
    // Evil Within 1 dark asylum horror palette (pure OLED #000000 backdrop for true black 16:9 sidebars)
    private static final int BG_DARK = Color.BLACK;
    private static final int CARD_BG = 0xf2161012;
    private static final int CARD_STROKE = 0xff622226;
    private static final int CRIMSON = 0xffa81c20;
    private static final int CRIMSON_BRIGHT = 0xffe53935;
    private static final int AMBER = 0xffcfa36e;
    private static final int BONE = 0xfff0e8e0;
    private static final int ASH = 0xffa39592;
    private static final int IRON_FILL = 0xff22191b;
    private static final int IRON_STROKE = 0xff4d3b3e;
    static final int REQ_IMPORT_TREE = 4001;
    static final int REQ_IMPORT_FILES = 4002;
    private static final int REQ_IMPORT_DRIVER = 4003;
    private static final int REQ_EXPORT_LOG = 4004;

    private final Gamepad pad = new Gamepad();
    private boolean english;
    String t(String zh, String en) { return english ? en : zh; }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (running && loaded && mode == 0 && !drawerOpen && !editingHud && pad.motion(event)) return true;
        return super.dispatchGenericMotionEvent(event);
    }
    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        if (!loaded || !running || mode != 0) return super.dispatchKeyEvent(event);
        if (editingHud) {
            if (event.getKeyCode() == KeyEvent.KEYCODE_ESCAPE && event.getAction() == KeyEvent.ACTION_DOWN) {
                finishHudEdit(false);
                return true;
            }
            return super.dispatchKeyEvent(event);
        }
        if (drawerOpen) {
            if (event.getKeyCode() == KeyEvent.KEYCODE_ESCAPE && event.getAction() == KeyEvent.ACTION_DOWN) {
                setDrawerOpen(false);
                return true;
            }
            return super.dispatchKeyEvent(event);
        }
        if (pad.key(event)) return true;
        int k = event.getKeyCode(), vk = 0;
        if ((k == KeyEvent.KEYCODE_F7 || k == KeyEvent.KEYCODE_F8) &&
                getIntent().hasExtra("test_save") && getIntent().getBooleanExtra("measure_frames", false)) {
            if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0)
                Probe.plainYield(k == KeyEvent.KEYCODE_F7);
            return true;
        }
        if (k == KeyEvent.KEYCODE_F9) {
            if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0)
                toggleControls();
            return true;
        }
        // Debug capture controls are consumed here, never replayed as guest input.
        if (k == KeyEvent.KEYCODE_F12 || k == KeyEvent.KEYCODE_F11) {
            if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0)
                Probe.capture(k == KeyEvent.KEYCODE_F11);
            return true;
        }
        if (k >= KeyEvent.KEYCODE_A && k <= KeyEvent.KEYCODE_Z) vk = 65 + k - KeyEvent.KEYCODE_A;
        if (k >= KeyEvent.KEYCODE_0 && k <= KeyEvent.KEYCODE_9) vk = 48 + k - KeyEvent.KEYCODE_0;
        switch (k) {
            case KeyEvent.KEYCODE_DPAD_UP: vk = 38; break;
            case KeyEvent.KEYCODE_DPAD_DOWN: vk = 40; break;
            case KeyEvent.KEYCODE_DPAD_LEFT: vk = 37; break;
            case KeyEvent.KEYCODE_DPAD_RIGHT: vk = 39; break;
            case KeyEvent.KEYCODE_DPAD_CENTER:
            case KeyEvent.KEYCODE_NUMPAD_ENTER:
            case KeyEvent.KEYCODE_BUTTON_START:
            case KeyEvent.KEYCODE_BUTTON_A:
            case KeyEvent.KEYCODE_ENTER: vk = 13; break;
            case KeyEvent.KEYCODE_BUTTON_B:
            case KeyEvent.KEYCODE_ESCAPE: vk = 27; break;
            case KeyEvent.KEYCODE_DEL: vk = 8; break;
            case KeyEvent.KEYCODE_SPACE: vk = 32; break;
            case KeyEvent.KEYCODE_SHIFT_LEFT: vk = 0xa0; break;
            case KeyEvent.KEYCODE_SHIFT_RIGHT: vk = 0xa1; break;
            case KeyEvent.KEYCODE_CTRL_LEFT: vk = 0xa2; break;
            case KeyEvent.KEYCODE_CTRL_RIGHT: vk = 0xa3; break;
            case KeyEvent.KEYCODE_F10: vk = 256 + 12; break;
            case KeyEvent.KEYCODE_TAB: vk = 9; break;
        }
        if (vk == 0 || event.getAction() == KeyEvent.ACTION_MULTIPLE) return super.dispatchKeyEvent(event);
        if (event.getRepeatCount() == 0) key(vk, KEYBOARD, event.getAction() == KeyEvent.ACTION_DOWN);
        return true;
    }
    @Override public void onWindowFocusChanged(boolean focus) {
        super.onWindowFocusChanged(focus);
        if (focus) applyImmersiveMode();
        if (!focus && loaded && running) {
            releaseInputs();
            pad.reset();
        }
        if (surface != null) syncContextPoll();
    }

    private TextView heading, detail, location, tagLabel, subLabel, importStatus, driverStatus;
    private Button langZhBtn, langEnBtn, importDirBtn, importFileBtn, importDriverBtn, resetDriverBtn, exportLogBtn, startBtn;
    private Button fps30Btn, fps60Btn, aspect169Btn, aspectOrigBtn;
    private Button[] resButtons = new Button[3];
    private final String[] tiers = {"720p", "540p", "native"};
    private String selectedTier = "720p";
    private int targetFps = 30;
    private int fgTarget = 0; // 0=Off, 30, 45, 60
    private boolean aspectOrig = false; // default false => 16:9 (auto original during cutscenes)
    private boolean fixedStick = true; // default true => fixed virtual stick; false => floating dynamic stick
    private boolean perfMonitorVisible = true;
    private boolean perfLocked = false;
    private float perfCustomX = -1f, perfCustomY = -1f;
    private float perfDragRawX, perfDragRawY, perfStartX, perfStartY;
    private volatile boolean importing;
    private ImportScreen imports;

    void importBusy(boolean busy) {
        importing = busy;
        refreshGameStatus();
    }
    private ScrollView panel;
    private LinearLayout launcherBody;
    private TextView perfMonitor;
    private long lastPerfWallMs, lastPerfCpuMs;
    private int lastPerfTotalPresents = -1;
    private FrameLayout drawerScrim;
    private ScrollView drawerScroll;
    private TextView drawerTitle, drawerHint;
    private Button drawerToggleBtn, drawerFixedStickBtn, drawerEditHudBtn, drawerFpsBtn, drawerFgBtn, drawerAspectBtn, drawerPerfBtn, drawerPerfLockBtn, drawerLangBtn, drawerEscBtn, drawerCloseBtn;
    private LinearLayout editorBar;
    private TextView editorInfo;
    private Button editorMinusBtn, editorPlusBtn, editorResetBtn, editorCancelBtn, editorSaveBtn;
    private boolean drawerOpen, editingHud;
    private SurfaceView surface;
    private boolean started, running, resumed, backHint;
    private int safeLeft, safeTop, safeRight, safeBottom;
    private FrameLayout root;
    private OnBackInvokedCallback backCallback;

    private boolean inGame() {
        return started && running && panel.getVisibility() == View.GONE;
    }
    private void interceptBack() {
        if (editingHud) {
            finishHudEdit(false);
            return;
        }
        if (drawerOpen) {
            setDrawerOpen(false);
            return;
        }
        if (inGame()) Log.i(TAG, "BACK_INTERCEPTED guest_esc=0");
        if (inGame() && !backHint) {
            backHint = true;
            android.widget.Toast.makeText(this,
                    t("已拦截系统返回，请使用游戏内 ESC", "System Back blocked; use in-game ESC"),
                    android.widget.Toast.LENGTH_SHORT).show();
        }
    }
    private void updateBack(boolean enabled) {
        if (Build.VERSION.SDK_INT < 33) return;
        if (enabled && backCallback == null) {
            backCallback = this::interceptBack;
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    OnBackInvokedDispatcher.PRIORITY_DEFAULT, backCallback);
        } else if (!enabled && backCallback != null) {
            getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback(backCallback);
            backCallback = null;
        }
    }
    @Override public void onBackPressed() {
        if (editingHud) finishHudEdit(false);
        else if (drawerOpen) setDrawerOpen(false);
        else if (inGame()) interceptBack();
        else super.onBackPressed();
    }

    private void applyImmersiveMode() {
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController bars = getWindow().getInsetsController();
            if (bars != null) {
                bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                bars.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
            }
        } else {
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY |
                    View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION |
                    View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION |
                    View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
        }
    }
    @Override public void onConfigurationChanged(Configuration config) {
        super.onConfigurationChanged(config);
        applyImmersiveMode();
        releaseInputs();
        root.requestApplyInsets();
        layoutOverlays();
    }
    private void updateCutout(WindowInsets wi) {
        cutoutBounds = wi.getDisplayCutout() == null ?
                java.util.Collections.emptyList() : wi.getDisplayCutout().getBoundingRects();
        Insets i = Insets.NONE;
        if (Build.VERSION.SDK_INT >= 30) i = wi.getInsetsIgnoringVisibility(WindowInsets.Type.displayCutout());
        else {
            DisplayCutout c = wi.getDisplayCutout();
            if (c != null) i = Insets.of(c.getSafeInsetLeft(), c.getSafeInsetTop(),
                    c.getSafeInsetRight(), c.getSafeInsetBottom());
        }
        if (i.left == safeLeft && i.top == safeTop && i.right == safeRight && i.bottom == safeBottom) return;
        safeLeft = i.left; safeTop = i.top; safeRight = i.right; safeBottom = i.bottom;
        layoutOverlays();
    }
    private java.util.List<Rect> cutoutBounds = java.util.Collections.emptyList();
    private void layoutOverlays() {
        int edge = Math.max(safeLeft, safeRight);
        int w = root.getWidth() - 2 * edge, h = root.getHeight() - safeTop - safeBottom;
        if (w <= 0 || h <= 0) return;
        FrameLayout.LayoutParams card = (FrameLayout.LayoutParams) panel.getLayoutParams();
        card.gravity = Gravity.CENTER;
        card.width = Math.max(1, Math.min(dp(mode == 0 ? 640 : 410), w - dp(48)));
        card.setMargins(edge, safeTop + dp(6), edge, safeBottom + dp(6));
        panel.setLayoutParams(card);
        if (drawerScroll != null) {
            FrameLayout.LayoutParams blp = (FrameLayout.LayoutParams) drawerScroll.getLayoutParams();
            blp.rightMargin = Math.max(dp(20), safeRight + dp(14));
            blp.topMargin = safeTop + dp(10);
            blp.bottomMargin = safeBottom + dp(10);
            drawerScroll.setLayoutParams(blp);
        }
        if (perfMonitor != null) positionPerfMonitor();
        hud.positionKeys();
    }

    private volatile boolean loaded;
    private int lastX, lastY, touchId = -1, tapMode, skipPointer = -1;
    private int edgeId = -1;
    private float edgeDownX, edgeDownY;
    private boolean hudSkipVisible, hasWeapon, debugPreviewWeapon, aimToggled;
    private int currentUiContext = Probe.UI_UNKNOWN;
    private float downX, downY;

    private void setAimToggled(boolean on) {
        boolean allow = on && running && loaded && hasWeapon && currentUiContext == Probe.UI_GAMEPLAY && !drawerOpen && !editingHud;
        if (aimToggled == allow) return;
        aimToggled = allow;
        key(269, TOUCH, allow);
        Log.i(TAG, "AIM_TOGGLE active=" + allow);
        if (hud != null) hud.invalidate();
    }

    private void applyRuntimeConfig() {
        getSharedPreferences("display", MODE_PRIVATE).edit()
                .putInt("target_fps", targetFps)
                .putInt("fg_target", fgTarget)
                .putString("aspect_mode", aspectOrig ? "orig" : "16:9")
                .apply();
        try {
            android.system.Os.setenv("TEW1_TARGET_FPS", String.valueOf(targetFps), true);
            android.system.Os.setenv("TEW1_ASPECT_MODE", aspectOrig ? "orig" : "16:9", true);
        } catch (android.system.ErrnoException ignored) {}
        if (loaded && running) {
            Probe.setConfig(targetFps, aspectOrig ? 1 : 0);
            Probe.setFrameGen(fgTarget);
            Log.i(TAG, "RUNTIME_CONFIG fps=" + targetFps + " fg=" + fgTarget + " aspect=" + (aspectOrig ? "orig" : "16:9"));
        }
        refreshLauncherTexts();
        refreshDrawerTexts();
    }

    private void releaseSkipGesture() {
        if (skipPointer < 0) return;
        skipPointer = -1;
        key(269, TOUCH, false);
    }
    private void stopGesture() {
        touchId = -1;
        edgeId = -1;
        releaseSkipGesture();
        if (loaded && running) Probe.cancelMenuTap();
    }
    // Do not let a finger release a key still held by a keyboard (including adb).
    private static final int KEYBOARD = 1, MOUSE = 4, TOUCH = 8;
    private final int[] owners = new int[276];
    private void key(int vk, int source, boolean down) {
        int old = owners[vk];
        owners[vk] = down ? old | source : old & ~source;
        if ((old == 0) != (owners[vk] == 0) && running && loaded) Probe.key(vk, down);
    }
    private void releaseInputs() {
        aimToggled = false;
        releaseSticks();
        stopGesture();
        java.util.Arrays.fill(owners, 0);
        if (running && loaded) Probe.key(-1, false);
    }

    private TouchHud hud;
    private boolean touchAvailable() {
        return mode == 0 && resumed && inGame() && loaded && Probe.pointerTarget == surface && !pad.connected();
    }
    private static boolean opening(int context) {
        return context == Probe.UI_OPENING_WAIT || context == Probe.UI_OPENING_READY ||
                context == Probe.UI_TITLE_PRESS_START || context == Probe.UI_INTRO_MOVIE;
    }
    private static boolean pointerMenu(int context) {
        return context == Probe.UI_POINTER_MENU || context == Probe.UI_POINTER_DIALOG;
    }
    private static boolean cinematicOrLoading(int context) {
        return context == Probe.UI_UNKNOWN || context == Probe.UI_OPENING_WAIT ||
                context == Probe.UI_INTRO_MOVIE || context == Probe.UI_SKIPPABLE_CUTSCENE;
    }
    private void updateContext(int rawContext) {
        int context = rawContext & Probe.UI_MODE_MASK;
        boolean weapon = debugPreviewWeapon || ((rawContext & Probe.UI_FLAG_HAS_WEAPON) != 0);
        boolean changed = currentUiContext != context || hasWeapon != weapon;
        currentUiContext = context;
        hasWeapon = weapon;
        boolean skippable = context == Probe.UI_SKIPPABLE_CUTSCENE;
        if (!skippable) releaseSkipGesture();
        if (touchId >= 0 && tapMode != context) touchId = -1;
        if (opening(context) && (moveId >= 0 || lookId >= 0)) {
            moveId = lookId = -1;
            walk(0);
            hud.stick(0, 0);
        }
        if (aimToggled && (context != Probe.UI_GAMEPLAY || !weapon)) setAimToggled(false);
        if (!weapon) {
            for (TouchHud.ButtonKey b : hud.buttons)
                if (b.weaponOnly && b.pointer >= 0) b.release();
        }
        boolean skipVis = sticks && skippable;
        if (skipVis != hudSkipVisible || changed) {
            hudSkipVisible = skipVis;
            if (!skipVis && hud.skip.pointer >= 0) hud.skip.release();
            hud.invalidate();
        }
    }
    private final Runnable contextPoll = new Runnable() {
        @Override public void run() {
            if (!touchAvailable() || !hasWindowFocus() || isFinishing() || isDestroyed()) {
                updateContext(Probe.UI_UNKNOWN);
                return;
            }
            updateContext(Probe.inputContext());
            surface.postDelayed(this, 100);
        }
    };
    private void syncContextPoll() {
        surface.removeCallbacks(contextPoll);
        contextPoll.run();
    }
    private static String readSmallFile(String path) {
        try (BufferedReader br = new BufferedReader(new InputStreamReader(new FileInputStream(path), StandardCharsets.UTF_8))) {
            String line = br.readLine();
            return line == null ? null : line.trim();
        } catch (Exception ignored) {
            return null;
        }
    }

    private static int readGpuUsagePercent() {
        // 1) Qualcomm Adreno KGSL gpubusy ("<busy_us> <total_us>") — readable in Android 16 sandbox!
        String busy = readSmallFile("/sys/class/kgsl/kgsl-3d0/gpubusy");
        if (busy != null && !busy.isEmpty()) {
            String[] parts = busy.split("\\s+");
            if (parts.length >= 2) {
                try {
                    long b = Long.parseLong(parts[0]);
                    long tot = Long.parseLong(parts[1]);
                    if (tot > 0 && b >= 0) return (int)Math.max(0, Math.min(100, Math.round(100.0 * b / tot)));
                } catch (NumberFormatException ignored) {}
            }
        }
        // 2) Fallbacks across Snapdragon / MediaTek Mali / PanVK kernels
        String[] nodes = {
            "/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage",
            "/sys/class/misc/mali0/device/utilization",
            "/sys/module/ged/parameters/gpu_loading",
            "/proc/mali/utilization"
        };
        for (String node : nodes) {
            String raw = readSmallFile(node);
            if (raw == null || raw.isEmpty()) continue;
            String digits = raw.replace("%", "").trim();
            int sp = digits.indexOf(' ');
            if (sp > 0) digits = digits.substring(0, sp);
            try {
                int v = Math.round(Float.parseFloat(digits));
                if (v >= 0 && v <= 100) return v;
            } catch (NumberFormatException ignored) {}
        }
        return -1;
    }

    private float readBatteryTempC() {
        try {
            Intent bi = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
            if (bi != null) {
                int t10 = bi.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Integer.MIN_VALUE);
                if (t10 != Integer.MIN_VALUE) return t10 / 10.0f;
            }
        } catch (Exception ignored) {}
        return Float.NaN;
    }

    private final Runnable perfPoll = new Runnable() {
        @Override public void run() {
            if (perfMonitor == null || !perfMonitorVisible || !inGame() || !loaded || !resumed || isFinishing() || isDestroyed()) {
                if (perfMonitor != null) perfMonitor.setVisibility(View.GONE);
                return;
            }
            long nowWall = SystemClock.elapsedRealtime();
            long nowCpu = android.os.Process.getElapsedCpuTime();
            long packed = Probe.presentCounts();
            int totalPresents = (int)(packed & 0xffffffffL);
            int fpsVal = 0;
            int cpuPct = -1;
            if (lastPerfWallMs > 0 && nowWall > lastPerfWallMs) {
                long dWall = nowWall - lastPerfWallMs;
                if (lastPerfTotalPresents >= 0 && totalPresents >= lastPerfTotalPresents)
                    fpsVal = (int)Math.round((totalPresents - lastPerfTotalPresents) * 1000.0 / dWall);
                long dCpu = Math.max(0L, nowCpu - lastPerfCpuMs);
                int cores = Math.max(1, Runtime.getRuntime().availableProcessors());
                cpuPct = (int)Math.max(0, Math.min(100, Math.round(100.0 * dCpu / (dWall * cores))));
            }
            lastPerfWallMs = nowWall;
            lastPerfCpuMs = nowCpu;
            lastPerfTotalPresents = totalPresents;

            int gpuPct = readGpuUsagePercent();
            float tempC = readBatteryTempC();
            String cpuStr = cpuPct >= 0 ? (cpuPct + "%") : "--";
            String gpuStr = gpuPct >= 0 ? (gpuPct + "%") : "--";
            String tempStr = Float.isNaN(tempC) ? "--" : String.format(Locale.US, "%.1f°C", tempC);
            perfMonitor.setText(String.format(Locale.US, "FPS %d  CPU %s  GPU %s  %s", fpsVal, cpuStr, gpuStr, tempStr));
            perfMonitor.setVisibility(View.VISIBLE);
            positionPerfMonitor();
            surface.postDelayed(this, 500);
        }
    };

    private void positionPerfMonitor() {
        if (perfMonitor == null || root == null) return;
        int rw = root.getWidth(), rh = root.getHeight();
        int pw = perfMonitor.getWidth(), ph = perfMonitor.getHeight();
        if (rw <= 0 || rh <= 0 || pw <= 0 || ph <= 0) return;
        float minX = safeLeft + dp(4);
        float maxX = Math.max(minX, rw - safeRight - pw - dp(4));
        float minY = safeTop + dp(4);
        float maxY = Math.max(minY, rh - safeBottom - ph - dp(4));
        float x = (perfCustomX >= 0f && perfCustomY >= 0f) ? (perfCustomX * rw) : ((rw - pw) * 0.5f);
        float y = (perfCustomX >= 0f && perfCustomY >= 0f) ? (perfCustomY * rh) : (safeTop + dp(6));
        perfMonitor.setX(Math.max(minX, Math.min(maxX, x)));
        perfMonitor.setY(Math.max(minY, Math.min(maxY, y)));
    }

    private void updatePerfTouchMode() {
        if (perfMonitor == null) return;
        if (perfLocked) {
            perfMonitor.setOnTouchListener(null);
            perfMonitor.setClickable(false);
        } else {
            perfMonitor.setClickable(true);
            perfMonitor.setOnTouchListener((v, ev) -> {
                if (perfLocked || drawerOpen || editingHud) return false;
                int rw = root.getWidth(), rh = root.getHeight();
                int pw = v.getWidth(), ph = v.getHeight();
                if (rw <= 0 || rh <= 0 || pw <= 0 || ph <= 0) return false;
                switch (ev.getActionMasked()) {
                    case MotionEvent.ACTION_DOWN:
                        perfDragRawX = ev.getRawX();
                        perfDragRawY = ev.getRawY();
                        perfStartX = v.getX();
                        perfStartY = v.getY();
                        return true;
                    case MotionEvent.ACTION_MOVE:
                        float minX = safeLeft + dp(4);
                        float maxX = Math.max(minX, rw - safeRight - pw - dp(4));
                        float minY = safeTop + dp(4);
                        float maxY = Math.max(minY, rh - safeBottom - ph - dp(4));
                        float nx = Math.max(minX, Math.min(maxX, perfStartX + (ev.getRawX() - perfDragRawX)));
                        float ny = Math.max(minY, Math.min(maxY, perfStartY + (ev.getRawY() - perfDragRawY)));
                        v.setX(nx);
                        v.setY(ny);
                        return true;
                    case MotionEvent.ACTION_UP:
                    case MotionEvent.ACTION_CANCEL:
                        perfCustomX = v.getX() / rw;
                        perfCustomY = v.getY() / rh;
                        getSharedPreferences("ui", MODE_PRIVATE).edit()
                                .putFloat("perf_x", perfCustomX)
                                .putFloat("perf_y", perfCustomY)
                                .apply();
                        Log.i(TAG, String.format(Locale.US, "PERF_POS x=%.3f y=%.3f", perfCustomX, perfCustomY));
                        return true;
                }
                return false;
            });
        }
    }

    private void syncPerfMonitor() {
        if (surface != null) surface.removeCallbacks(perfPoll);
        if (perfMonitor == null) return;
        if (perfMonitorVisible && inGame() && loaded && resumed && mode == 0) {
            lastPerfWallMs = SystemClock.elapsedRealtime();
            lastPerfCpuMs = android.os.Process.getElapsedCpuTime();
            lastPerfTotalPresents = (int)(Probe.presentCounts() & 0xffffffffL);
            perfMonitor.setVisibility(View.VISIBLE);
            perfMonitor.post(this::positionPerfMonitor);
            surface.postDelayed(perfPoll, 500);
        } else {
            perfMonitor.setVisibility(View.GONE);
        }
    }

    private void buildPerfMonitor() {
        perfMonitor = new TextView(this);
        perfMonitor.setTextColor(BONE);
        perfMonitor.setTextSize(10);
        perfMonitor.setTypeface(Typeface.MONOSPACE);
        perfMonitor.setPadding(dp(8), dp(3), dp(8), dp(3));
        perfMonitor.setBackground(panelDrawable(0xb0000000, 0xff463235, 5));
        perfMonitor.setFocusable(false);
        perfMonitor.setText("FPS --  CPU --  GPU --  --°C");
        perfMonitor.setVisibility(View.GONE);
        perfMonitor.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> positionPerfMonitor());
        root.addView(perfMonitor, new FrameLayout.LayoutParams(-2, -2, Gravity.TOP | Gravity.START));
        updatePerfTouchMode();
    }

    private void syncHud() {
        updateBack(inGame());
        if (pad.connected()) { releaseSticks(); stopGesture(); }
        boolean available = touchAvailable();
        hud.setVisibility(available ? View.VISIBLE : View.GONE);
        hud.positionKeys();
        hud.invalidate();
        syncContextPoll();
        syncPerfMonitor();
    }

    // In-game Evil Within 1 styled right-edge swipe-left popup menu
    private void buildDrawer() {
        drawerScrim = new FrameLayout(this);
        drawerScrim.setBackgroundColor(0xb8050304);
        drawerScrim.setVisibility(View.GONE);
        drawerScrim.setOnClickListener(v -> setDrawerOpen(false));

        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(18), dp(14), dp(18), dp(14));
        box.setBackground(panelDrawable(CARD_BG, CARD_STROKE, 10));
        box.setClickable(true);

        drawerTitle = label(box, "", BONE, 16, false);
        drawerHint = label(box, "", AMBER, 10, false);
        View sep = new View(this);
        sep.setBackgroundColor(CARD_STROKE);
        LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(-1, dp(1));
        slp.setMargins(0, dp(6), 0, dp(8));
        box.addView(sep, slp);

        drawerToggleBtn = styledButton("", true);
        drawerToggleBtn.setOnClickListener(v -> {
            toggleControls();
            refreshDrawerTexts();
        });
        box.addView(drawerToggleBtn, btnLp(0, 0, 0, dp(5)));

        drawerFixedStickBtn = styledButton("", false);
        drawerFixedStickBtn.setOnClickListener(v -> {
            fixedStick = !fixedStick;
            getSharedPreferences("ui", MODE_PRIVATE).edit().putBoolean("fixed_stick", fixedStick).apply();
            releaseSticks();
            refreshDrawerTexts();
            Log.i(TAG, "FIXED_STICK enabled=" + fixedStick);
        });
        box.addView(drawerFixedStickBtn, btnLp(0, 0, 0, dp(5)));

        drawerEditHudBtn = styledButton("", false);
        drawerEditHudBtn.setOnClickListener(v -> startHudEdit());
        box.addView(drawerEditHudBtn, btnLp(0, 0, 0, dp(5)));

        drawerFpsBtn = styledButton("", false);
        drawerFpsBtn.setOnClickListener(v -> {
            targetFps = (targetFps == 60) ? 30 : 60;
            applyRuntimeConfig();
        });
        box.addView(drawerFpsBtn, btnLp(0, 0, 0, dp(5)));

        drawerFgBtn = styledButton("", false);
        drawerFgBtn.setOnClickListener(v -> {
            fgTarget = (fgTarget == 0) ? 30 : (fgTarget == 30) ? 45 : (fgTarget == 45) ? 60 : 0;
            applyRuntimeConfig();
        });
        box.addView(drawerFgBtn, btnLp(0, 0, 0, dp(5)));

        drawerAspectBtn = styledButton("", false);
        drawerAspectBtn.setOnClickListener(v -> {
            aspectOrig = !aspectOrig;
            applyRuntimeConfig();
        });
        box.addView(drawerAspectBtn, btnLp(0, 0, 0, dp(5)));

        LinearLayout perfRow = new LinearLayout(this);
        perfRow.setOrientation(LinearLayout.HORIZONTAL);
        drawerPerfBtn = styledButton("", false);
        drawerPerfBtn.setOnClickListener(v -> {
            perfMonitorVisible = !perfMonitorVisible;
            getSharedPreferences("ui", MODE_PRIVATE).edit().putBoolean("perf_monitor", perfMonitorVisible).apply();
            syncPerfMonitor();
            refreshDrawerTexts();
            Log.i(TAG, "PERF_MONITOR visible=" + perfMonitorVisible);
        });
        drawerPerfLockBtn = styledButton("", false);
        drawerPerfLockBtn.setOnClickListener(v -> {
            perfLocked = !perfLocked;
            getSharedPreferences("ui", MODE_PRIVATE).edit().putBoolean("perf_locked", perfLocked).apply();
            updatePerfTouchMode();
            refreshDrawerTexts();
            Log.i(TAG, "PERF_LOCK locked=" + perfLocked);
        });
        LinearLayout.LayoutParams p1 = new LinearLayout.LayoutParams(0, -2, 1f);
        p1.setMargins(0, 0, dp(3), 0);
        LinearLayout.LayoutParams p2 = new LinearLayout.LayoutParams(0, -2, 1f);
        p2.setMargins(dp(3), 0, 0, 0);
        perfRow.addView(drawerPerfBtn, p1);
        perfRow.addView(drawerPerfLockBtn, p2);
        box.addView(perfRow, btnLp(0, 0, 0, dp(5)));

        drawerLangBtn = styledButton("", false);
        drawerLangBtn.setOnClickListener(v -> {
            setLanguage(!english);
            refreshDrawerTexts();
        });
        box.addView(drawerLangBtn, btnLp(0, 0, 0, dp(5)));

        drawerEscBtn = styledButton("", false);
        drawerEscBtn.setOnClickListener(v -> {
            setDrawerOpen(false);
            if (loaded && running) {
                key(27, TOUCH, true);
                surface.postDelayed(() -> key(27, TOUCH, false), 155);
            }
        });
        box.addView(drawerEscBtn, btnLp(0, 0, 0, dp(5)));

        drawerCloseBtn = styledButton("", false);
        drawerCloseBtn.setOnClickListener(v -> setDrawerOpen(false));
        box.addView(drawerCloseBtn, btnLp(0, 0, 0, 0));

        drawerScroll = new ScrollView(this);
        drawerScroll.addView(box);
        FrameLayout.LayoutParams blp = new FrameLayout.LayoutParams(dp(306), -2, Gravity.RIGHT | Gravity.CENTER_VERTICAL);
        blp.rightMargin = Math.max(dp(20), safeRight + dp(14));
        drawerScrim.addView(drawerScroll, blp);
        root.addView(drawerScrim, new FrameLayout.LayoutParams(-1, -1));
        refreshDrawerTexts();
    }

    private void buildEditorBar() {
        editorBar = new LinearLayout(this);
        editorBar.setOrientation(LinearLayout.HORIZONTAL);
        editorBar.setGravity(Gravity.CENTER_VERTICAL);
        editorBar.setPadding(dp(10), dp(6), dp(10), dp(6));
        editorBar.setBackground(panelDrawable(0xee161012, CRIMSON, 8));
        editorBar.setVisibility(View.GONE);

        editorInfo = new TextView(this);
        editorInfo.setTextColor(AMBER);
        editorInfo.setTextSize(11);
        editorInfo.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        editorInfo.setPadding(dp(4), 0, dp(8), 0);
        editorBar.addView(editorInfo);

        editorMinusBtn = compactBtn("−", false);
        editorMinusBtn.setOnClickListener(v -> hud.adjustSelectedScale(-0.08f));
        editorPlusBtn = compactBtn("+", false);
        editorPlusBtn.setOnClickListener(v -> hud.adjustSelectedScale(0.08f));
        editorResetBtn = compactBtn("", false);
        editorResetBtn.setOnClickListener(v -> {
            hud.resetCustomLayout();
            refreshEditorTexts();
        });
        editorCancelBtn = compactBtn("", false);
        editorCancelBtn.setOnClickListener(v -> finishHudEdit(false));
        editorSaveBtn = compactBtn("", true);
        editorSaveBtn.setOnClickListener(v -> finishHudEdit(true));

        for (Button b : new Button[]{editorMinusBtn, editorPlusBtn, editorResetBtn, editorCancelBtn, editorSaveBtn}) {
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-2, -2);
            lp.setMargins(dp(4), 0, 0, 0);
            editorBar.addView(b, lp);
        }
        FrameLayout.LayoutParams elp = new FrameLayout.LayoutParams(-2, -2, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        elp.topMargin = dp(10);
        root.addView(editorBar, elp);
        refreshEditorTexts();
    }

    private Button compactBtn(String text, boolean primary) {
        Button b = styledButton(text, primary);
        b.setTextSize(11);
        b.setMinimumHeight(dp(28));
        b.setMinHeight(dp(28));
        b.setMinimumWidth(dp(34));
        b.setMinWidth(dp(34));
        b.setPadding(dp(9), dp(2), dp(9), dp(2));
        return b;
    }

    private void refreshEditorTexts() {
        if (editorBar == null) return;
        String sel = hud != null ? hud.selectedName() : "";
        editorInfo.setText(t("拖动按键布局 · " + sel, "Drag controls · " + sel));
        editorResetBtn.setText(t("重置默认", "Reset"));
        editorCancelBtn.setText(t("取消", "Cancel"));
        editorSaveBtn.setText(t("保存", "Save"));
    }

    private void startHudEdit() {
        setDrawerOpen(false);
        if (!sticks) {
            sticks = true;
            syncHud();
        }
        releaseInputs();
        editingHud = true;
        hud.beginEdit();
        refreshEditorTexts();
        editorBar.setVisibility(View.VISIBLE);
        hud.invalidate();
        Log.i(TAG, "HUD_EDIT_START");
    }

    private void finishHudEdit(boolean save) {
        if (!editingHud) return;
        editingHud = false;
        editorBar.setVisibility(View.GONE);
        if (save) {
            hud.saveCustomLayout();
            android.widget.Toast.makeText(this,
                    t("自定义按键布局已保存", "Custom control layout saved"),
                    android.widget.Toast.LENGTH_SHORT).show();
            Log.i(TAG, "HUD_EDIT_SAVE");
        } else {
            hud.loadCustomLayout();
            hud.positionKeys();
            Log.i(TAG, "HUD_EDIT_CANCEL");
        }
        hud.invalidate();
        applyImmersiveMode();
    }

    private void refreshDrawerTexts() {
        if (drawerTitle == null) return;
        drawerTitle.setText(t("恶灵附身 · 触控菜单", "THE EVIL WITHIN · OVERLAY"));
        drawerHint.setText(t("从屏幕右边缘向左滑动随时呼出此面板", "Swipe left from the right edge anytime to open"));
        drawerToggleBtn.setText(sticks
                ? t("虚拟按键：已开启（点击隐藏）", "Virtual Controls: ON (Tap to Hide)")
                : t("虚拟按键：已隐藏（点击开启）", "Virtual Controls: OFF (Tap to Show)"));
        drawerToggleBtn.setBackground(panelDrawable(sticks ? CRIMSON : IRON_FILL, sticks ? CRIMSON_BRIGHT : IRON_STROKE, 6));
        drawerFixedStickBtn.setText(fixedStick
                ? t("固定摇杆：已开启  ⇄  跟随", "Fixed Stick: ON  ⇄  Float")
                : t("固定摇杆：已关闭（跟随）  ⇄  固定", "Fixed Stick: OFF (Float)  ⇄  Fixed"));
        drawerEditHudBtn.setText(t("自定义虚拟按键布局", "Customize Virtual Controls"));
        drawerFpsBtn.setText(t("帧率上限：" + targetFps + " 帧  ⇄  切换", "Frame Rate: " + targetFps + " FPS  ⇄  Switch"));
        drawerFgBtn.setText(t("帧生成（实验型）", "Frame Gen (Experimental)") + (fgTarget == 0
                ? t("：关闭  ⇄  30 / 45 / 60", ": OFF ⇄ 30/45/60")
                : t("：" + fgTarget + " 帧  ⇄  切换", ": " + fgTarget + " FPS  ⇄")));
        drawerFgBtn.setBackground(panelDrawable(fgTarget > 0 ? 0xff4c181d : IRON_FILL, fgTarget > 0 ? CRIMSON_BRIGHT : IRON_STROKE, 6));
        drawerAspectBtn.setText(aspectOrig
                ? t("画面比例：原版 (2.5:1)  ⇄  16:9", "Aspect: Original (2.5:1)  ⇄  16:9")
                : t("画面比例：16:9 (过场原版)  ⇄  原版", "Aspect: 16:9 (Cutscene Orig)  ⇄  Orig"));
        drawerPerfBtn.setText(perfMonitorVisible
                ? t("监测面板：开启", "Monitor: ON")
                : t("监测面板：关闭", "Monitor: OFF"));
        drawerPerfLockBtn.setText(perfLocked
                ? t("面板位置：固定", "Pos: Locked")
                : t("面板位置：可拖动", "Pos: Drag"));
        drawerPerfLockBtn.setBackground(panelDrawable(perfLocked ? 0xff4c181d : IRON_FILL,
                perfLocked ? CRIMSON_BRIGHT : IRON_STROKE, 6));
        drawerLangBtn.setText(t("界面语言：中文  ⇄  English", "Language: English  ⇄  中文"));
        drawerEscBtn.setText(t("暂停 / 返回菜单 (ESC)", "Pause / Back (ESC)"));
        drawerCloseBtn.setText(t("继续游戏", "Resume Game"));
    }

    private void setDrawerOpen(boolean open) {
        if (drawerOpen == open) return;
        drawerOpen = open;
        if (open) {
            if (editingHud) finishHudEdit(false);
            releaseInputs();
            refreshDrawerTexts();
            drawerScrim.setVisibility(View.VISIBLE);
            Log.i(TAG, "DRAWER_OPEN sticks=" + sticks);
        } else {
            drawerScrim.setVisibility(View.GONE);
            applyImmersiveMode();
            Log.i(TAG, "DRAWER_CLOSE sticks=" + sticks);
        }
    }

    // Evil Within 1 dark-iron & blood-crimson styled Touch HUD with customizable layout
    private final class TouchHud extends View {
        private final Paint ink = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Typeface medium = Typeface.create("sans-serif-medium", Typeface.NORMAL);
        private float stickCustomX = -1f, stickCustomY = -1f, stickScaleMul = 1.0f;
        private float stickX, stickY, stickRadius;
        private int editSelected = -1; // -1 = none, -2 = stick, >=0 = buttons[i]
        private int editPointer = -1;
        private float editOffX, editOffY;

        private final class ButtonKey implements Runnable {
            final String id, zh, en, hint;
            final boolean left, weaponOnly, dragLook;
            final int vk;
            final float inset, top, scale;
            float customX = -1f, customY = -1f, scaleMul = 1.0f;
            float x, y, radius;
            int pointer = -1, lastDragX, lastDragY;
            long start;
            ButtonKey(String id, String zhText, String enText, String legend, int code, float dx, float dy, float size) {
                this(id, zhText, enText, legend, code, dx, dy, size, false, false, false);
            }
            ButtonKey(String id, String zhText, String enText, String legend, int code, float dx, float dy, float size, boolean left) {
                this(id, zhText, enText, legend, code, dx, dy, size, left, false, false);
            }
            ButtonKey(String id, String zhText, String enText, String legend, int code, float dx, float dy, float size,
                      boolean left, boolean weaponOnly, boolean dragLook) {
                this.id = id;
                this.left = left;
                this.weaponOnly = weaponOnly;
                this.dragLook = dragLook;
                zh = zhText; en = enText; hint = legend; vk = code; inset = dx; top = dy; scale = size;
            }
            String label() { return english ? en : zh; }
            boolean isVisible() {
                if (editingHud) return true;
                if (this == skip) return hudSkipVisible;
                if (weaponOnly) return hasWeapon;
                return true;
            }
            void press(int id, int px, int py) {
                removeCallbacks(this);
                pointer = id;
                lastDragX = px;
                lastDragY = py;
                start = android.os.SystemClock.uptimeMillis();
                // Click-to-toggle Aim (RMB) instead of hold-to-aim!
                if (this == aim) {
                    setAimToggled(!aimToggled);
                    invalidate();
                    return;
                }
                // Cancel toggled aim if opening bag, pausing, or sprinting.
                if (aimToggled && (this == bag || vk == 27 || vk == 0xa0)) setAimToggled(false);
                // Virtual confirm button (SPACE / Interact) confirms intro CG, warning & title!
                if (this == interact && (currentUiContext == Probe.UI_INTRO_MOVIE ||
                        currentUiContext == Probe.UI_OPENING_READY ||
                        currentUiContext == Probe.UI_TITLE_PRESS_START)) {
                    Probe.menuTap(0.5f, 0.5f);
                } else {
                    key(vk, TOUCH, true);
                }
                invalidate();
            }
            void release() {
                pointer = -1;
                if (this == aim) {
                    // Aim is click-to-toggle: do not release RMB on finger lift.
                    invalidate();
                    return;
                }
                if (this == skip || this == fire) run();
                else postDelayed(this, Math.max(0L, start + 155 - android.os.SystemClock.uptimeMillis()));
                invalidate();
            }
            public void run() {
                if (this == aim && aimToggled) return;
                key(vk, TOUCH, false);
            }
        }
        // Keep literal constructor signature strings verified by offline suite.
        private final ButtonKey skip = new ButtonKey("skip", "长按跳过", "HOLD SKIP", "RMB", 269, 0, .895f, .072f);
        private final ButtonKey interact = new ButtonKey("interact", "互动", "ACTION", "SPACE", 32, .158f, .695f, .086f);
        private final ButtonKey fire = new ButtonKey("fire", "开火", "FIRE", "LMB", 268, .158f, .435f, .084f, false, true, true);
        private final ButtonKey aim = new ButtonKey("aim", "瞄准", "AIM", "RMB", 269, .335f, .335f, .076f, false, true, true);
        private final ButtonKey bag = new ButtonKey("bag", "背包", "BAG", "V", 86, .126f, .315f, .066f, true, true, false);
        private final ButtonKey[] buttons = {
            interact,
            fire,
            aim,
            bag,
            new ButtonKey("sneak", "潜行", "SNEAK", "CTRL", 0xa2, .308f, .830f, .076f),
            new ButtonKey("sprint", "冲刺", "SPRINT", "SHIFT", 0xa0, .322f, .572f, .072f),
            new ButtonKey("pause", "暂停", "PAUSE", "ESC", 27, .126f, .118f, .066f),
            new ButtonKey("tab", "切换", "TAB", "TAB", 9, .126f, .118f, .066f, true),
            skip
        };
        private float dx, dy;
        TouchHud() {
            super(MainActivity.this);
            ink.setTextAlign(Paint.Align.CENTER);
            setVisibility(GONE);
            loadCustomLayout();
            setOnTouchListener(MainActivity.this::touch);
        }
        void loadCustomLayout() {
            SharedPreferences sp = getSharedPreferences("hud_layout", MODE_PRIVATE);
            stickCustomX = sp.getFloat("stick_x", -1f);
            stickCustomY = sp.getFloat("stick_y", -1f);
            stickScaleMul = clampScale(sp.getFloat("stick_s", 1.0f));
            for (ButtonKey b : buttons) {
                b.customX = sp.getFloat("btn_" + b.id + "_x", -1f);
                b.customY = sp.getFloat("btn_" + b.id + "_y", -1f);
                b.scaleMul = clampScale(sp.getFloat("btn_" + b.id + "_s", 1.0f));
            }
        }
        void saveCustomLayout() {
            SharedPreferences.Editor ed = getSharedPreferences("hud_layout", MODE_PRIVATE).edit();
            ed.putFloat("stick_x", stickCustomX);
            ed.putFloat("stick_y", stickCustomY);
            ed.putFloat("stick_s", stickScaleMul);
            for (ButtonKey b : buttons) {
                ed.putFloat("btn_" + b.id + "_x", b.customX);
                ed.putFloat("btn_" + b.id + "_y", b.customY);
                ed.putFloat("btn_" + b.id + "_s", b.scaleMul);
            }
            ed.apply();
        }
        void resetCustomLayout() {
            stickCustomX = stickCustomY = -1f;
            stickScaleMul = 1.0f;
            for (ButtonKey b : buttons) {
                b.customX = b.customY = -1f;
                b.scaleMul = 1.0f;
            }
            positionKeys();
        }
        void beginEdit() {
            editSelected = 0;
            editPointer = -1;
            positionKeys();
        }
        String selectedName() {
            if (editSelected == -2) return t("摇杆 (" + Math.round(stickScaleMul * 100) + "%)", "Stick (" + Math.round(stickScaleMul * 100) + "%)");
            if (editSelected >= 0 && editSelected < buttons.length) {
                ButtonKey b = buttons[editSelected];
                return b.label() + " (" + Math.round(b.scaleMul * 100) + "%)";
            }
            return t("点击选中", "Tap any key");
        }
        private float clampScale(float s) { return Math.max(0.70f, Math.min(1.45f, s)); }
        void adjustSelectedScale(float delta) {
            if (editSelected == -2) stickScaleMul = clampScale(stickScaleMul + delta);
            else if (editSelected >= 0 && editSelected < buttons.length)
                buttons[editSelected].scaleMul = clampScale(buttons[editSelected].scaleMul + delta);
            positionKeys();
            refreshEditorTexts();
        }
        boolean handleEditTouch(MotionEvent e) {
            int w = getWidth(), h = getHeight();
            if (w <= 0 || h <= 0) return true;
            int action = e.getActionMasked(), idx = e.getActionIndex(), pid = e.getPointerId(idx);
            float x = e.getX(idx), y = e.getY(idx);
            if (action == MotionEvent.ACTION_DOWN) {
                int hitIdx = -1;
                for (int i = 0; i < buttons.length; i++) {
                    ButtonKey b = buttons[i];
                    float ax = x - b.x, ay = y - b.y;
                    if (ax * ax + ay * ay <= b.radius * b.radius * 1.25f) { hitIdx = i; break; }
                }
                if (hitIdx >= 0) {
                    editSelected = hitIdx;
                    editPointer = pid;
                    editOffX = x - buttons[hitIdx].x;
                    editOffY = y - buttons[hitIdx].y;
                } else {
                    float sx = x - stickX, sy = y - stickY;
                    if (sx * sx + sy * sy <= stickRadius * stickRadius * 1.25f) {
                        editSelected = -2;
                        editPointer = pid;
                        editOffX = x - stickX;
                        editOffY = y - stickY;
                    }
                }
                refreshEditorTexts();
                invalidate();
            } else if (action == MotionEvent.ACTION_MOVE && editPointer >= 0) {
                int pi = e.findPointerIndex(editPointer);
                if (pi >= 0) {
                    float nx = e.getX(pi) - editOffX, ny = e.getY(pi) - editOffY;
                    if (editSelected == -2) {
                        float r = stickRadius;
                        stickX = Math.max(r, Math.min(w - r, nx));
                        stickY = Math.max(r, Math.min(h - r, ny));
                        stickCustomX = stickX / w;
                        stickCustomY = stickY / h;
                    } else if (editSelected >= 0 && editSelected < buttons.length) {
                        ButtonKey b = buttons[editSelected];
                        float r = b.radius;
                        b.x = Math.max(r, Math.min(w - r, nx));
                        b.y = Math.max(r, Math.min(h - r, ny));
                        b.customX = b.x / w;
                        b.customY = b.y / h;
                    }
                    invalidate();
                }
            } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL ||
                    (action == MotionEvent.ACTION_POINTER_UP && pid == editPointer)) {
                editPointer = -1;
            }
            return true;
        }
        @Override protected void onSizeChanged(int w, int h, int ow, int oh) {
            positionKeys();
        }
        int safeHeight() { return Math.max(0, getHeight() - safeTop - safeBottom); }
        void positionKeys() {
            int w = getWidth(), h = safeHeight();
            if (w <= 0 || h <= 0) return;
            stickRadius = .129f * h * stickScaleMul;
            if (stickCustomX >= 0f && stickCustomY >= 0f) {
                stickX = Math.max(stickRadius, Math.min(w - stickRadius, stickCustomX * w));
                stickY = Math.max(stickRadius, Math.min(getHeight() - stickRadius, stickCustomY * getHeight()));
            } else {
                stickX = safeLeft + .204f * h;
                stickY = safeTop + .708f * h;
            }
            for (ButtonKey b : buttons) {
                b.radius = b.scale * h * b.scaleMul;
                if (b.customX >= 0f && b.customY >= 0f) {
                    b.x = Math.max(b.radius, Math.min(w - b.radius, b.customX * w));
                    b.y = Math.max(b.radius, Math.min(getHeight() - b.radius, b.customY * getHeight()));
                    continue;
                }
                b.x = b.left ? safeLeft + b.inset * h : w - safeRight - b.inset * h;
                b.y = safeTop + b.top * h;
                if (b == skip) {
                    // Bottom-right below Action (SPACE): clear of Crouch, SKIP prompt text, and centered subtitles!
                    int top = Math.max(safeTop, surface.getTop());
                    int bottom = Math.min(getHeight() - safeBottom, surface.getBottom());
                    int height = Math.max(1, bottom - top);
                    b.radius = .066f * height * b.scaleMul;
                    b.x = w - safeRight - .158f * h;
                    b.y = bottom - .088f * height;
                }
                if (b.vk == 9 || b.vk == 27 || b == bag) {
                    float edge = b.inset * h;
                    for (Rect hole : cutoutBounds) {
                        if (hole.bottom <= b.y - b.radius || hole.top >= b.y + b.radius) continue;
                        if (hole.left < edge + b.radius || hole.right > w - edge - b.radius)
                            edge = Math.max(edge, Math.min(hole.right, w - hole.left) + b.radius + dp(2));
                    }
                    b.x = b.left ? edge : w - edge;
                }
            }

            if (getVisibility() != VISIBLE || !touchAvailable() || h == 0 || w == 0) {
                setSystemGestureExclusionRects(java.util.Collections.emptyList());
            } else {
                int height = Math.min(h, (int)(200 * getResources().getDisplayMetrics().density));
                int yl = safeTop + Math.min(h - height, Math.max(0, Math.round(.66f * h) - height / 2));
                int yr = safeTop + Math.max(0, (h - height) / 2);
                setSystemGestureExclusionRects(java.util.Arrays.asList(
                        new Rect(0, yl, Math.min(w / 2, safeLeft + dp(36)), yl + height),
                        new Rect(Math.max(w / 2, w - safeRight - dp(48)), yr, w, yr + height)));
            }
            invalidate();
        }
        ButtonKey hit(float x, float y, boolean menuOnly) {
            if (!sticks) return null;
            for (ButtonKey b : buttons) {
                if (!b.isVisible()) continue;
                if (menuOnly && b != interact && b.vk != 9 && b.vk != 27) continue;
                float a = x - b.x, d = y - b.y;
                if (a * a + d * d <= b.radius * b.radius * 1.16f) return b;
            }
            return null;
        }
        boolean hasButton() {
            for (ButtonKey b : buttons) if (b.pointer >= 0) return true;
            return false;
        }
        void clear() {
            for (ButtonKey b : buttons) {
                removeCallbacks(b);
                b.pointer = -1;
                b.run();
            }
            stick(0, 0);
        }
        void stick(int x, int y) {
            dx = x; dy = y;
            invalidate();
        }
        private void horrorRing(Canvas c, float x, float y, float r, boolean active, int fill, boolean ticks, boolean selected) {
            ink.setStyle(Paint.Style.FILL);
            ink.setColor(0x66000000);
            c.drawCircle(x, y + r * .05f, r * 1.04f, ink);
            ink.setColor(active ? 0xc87a1418 : fill);
            c.drawCircle(x, y, r, ink);
            ink.setStyle(Paint.Style.STROKE);
            float sw = Math.max(1.5f, getHeight() * .0026f);
            ink.setStrokeWidth(selected ? sw * 1.8f : sw);
            ink.setColor(selected ? 0xffffd54f : (active ? CRIMSON_BRIGHT : 0x999d8b85));
            c.drawCircle(x, y, r, ink);
            ink.setStrokeWidth(Math.max(1f, sw * .55f));
            ink.setColor(active ? 0xbbff9e80 : 0x42cfa36e);
            c.drawCircle(x, y, r * .86f, ink);
            if (ticks) {
                ink.setColor(active ? 0xdde57373 : 0x88b59b84);
                float t0 = r * .88f, t1 = r * 1.04f;
                c.drawLine(x - t1, y, x - t0, y, ink);
                c.drawLine(x + t0, y, x + t1, y, ink);
                c.drawLine(x, y - t1, x, y - t0, ink);
                c.drawLine(x, y + t0, x, y + t1, ink);
            }
            ink.setStyle(Paint.Style.FILL);
        }
        private void drawButton(Canvas c, ButtonKey b, boolean mutedInMenu, boolean selected) {
            boolean active = b.pointer >= 0 || (b == aim && aimToggled);
            int fill = b == skip ? 0xa63a1114 : (b == fire ? 0xa63a1216 : (mutedInMenu ? 0x46150f11 : 0x9e150e10));
            horrorRing(c, b.x, b.y, b.radius, active, fill, b == interact || b == fire || b == aim || b == skip, selected);
            ink.setColor(mutedInMenu ? 0x77f0e8e0 : 0xf2f0e8e0);
            ink.setTypeface(medium);
            ink.setTextSize(b.radius * (b == skip ? .36f : (english ? .38f : .475f)));
            c.drawText(b.label(), b.x, b.y - .015f * b.radius, ink);
            ink.setColor(active ? 0xffffd599 : (mutedInMenu ? 0x66cfa36e : 0xd8cfa36e));
            ink.setTypeface(Typeface.MONOSPACE);
            ink.setTextSize(.285f * b.radius);
            c.drawText(b.hint, b.x, b.y + .49f * b.radius, ink);
        }
        @Override protected void onDraw(Canvas c) {
            if (!sticks) return;
            boolean faded = !editingHud && cinematicOrLoading(currentUiContext);
            boolean inMenu = !editingHud && (pointerMenu(currentUiContext) || opening(currentUiContext));
            int layer = faded ? c.saveLayerAlpha(0, 0, getWidth(), getHeight(), 56) : -1;

            float r = stickRadius;
            float x = (moveId < 0 || editingHud) ? stickX : originX;
            float y = (moveId < 0 || editingHud) ? stickY : originY;
            int stickFill = inMenu ? 0x36140d0f : 0x5c140d0f;
            horrorRing(c, x, y, r, walking != 0, stickFill, true, editingHud && editSelected == -2);
            ink.setColor(walking != 0 ? 0xddff8a80 : (inMenu ? 0x55b89e86 : 0x99cfa36e));
            for (int i = -1; i <= 1; i += 2) {
                c.drawCircle(x + i * r * .76f, y, r * .038f, ink);
                c.drawCircle(x, y + i * r * .76f, r * .038f, ink);
            }
            float ratio = Math.min(1f, r * .60f / Math.max(1f, (float)Math.hypot(dx, dy)));
            horrorRing(c, x + dx * ratio, y + dy * ratio, .395f * r, walking != 0,
                    inMenu ? 0x4824181a : 0x8026191b, false, false);

            for (int i = 0; i < buttons.length; i++) {
                ButtonKey b = buttons[i];
                if (b == skip && !editingHud) continue;
                if (!b.isVisible()) continue;
                boolean mutedInMenu = !faded && inMenu && b != interact && b.vk != 9 && b.vk != 27;
                drawButton(c, b, mutedInMenu, editingHud && editSelected == i);
            }
            if (layer >= 0) c.restoreToCount(layer);
            // Keep cutscene hold-to-skip button crisp at bottom-right even while regular HUD controls are faded.
            if (!editingHud && hudSkipVisible) drawButton(c, skip, false, false);
        }
    }

    // Default ON per user request; swipe left from right edge opens the toggle drawer!
    private boolean sticks = true;
    private int moveId = -1, lookId = -1, walking, originX, originY, aimMoveX, aimMoveY, aimX, aimY;
    private void walk(int mask) {
        for (int i = 0; i < 4; i++) {
            int bit = 1 << i;
            if (((mask ^ walking) & bit) != 0)
                key("WASD".charAt(i), TOUCH, (mask & bit) != 0);
        }
        walking = mask;
    }
    private void releaseSticks() {
        moveId = lookId = -1;
        walk(0);
        hud.clear();
    }
    private void toggleControls() {
        setAimToggled(false);
        stopGesture();
        releaseSticks();
        sticks = !sticks;
        syncHud();
        android.widget.Toast.makeText(this, sticks
                ? t("虚拟按键已开启 · 右缘左滑打开设置弹窗", "Virtual controls ON · Swipe left from right edge for menu")
                : t("虚拟按键已隐藏 · 右缘左滑可随时恢复", "Virtual controls OFF · Swipe left from right edge to restore"),
                android.widget.Toast.LENGTH_SHORT).show();
        Log.i(TAG, "touch controls " + (sticks ? "WASD + mouse" : "menu"));
    }
    private void playTouch(View v, MotionEvent e) {
        int i = e.getActionIndex(), id = e.getPointerId(i);
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN:
                int x = Math.round(e.getX(i)), y = Math.round(e.getY(i));
                TouchHud.ButtonKey b = hud.hit(x, y, false);
                if (b != null) {
                    if (b.pointer < 0) b.press(id, x, y);
                } else if (x < v.getWidth() / 2) {
                    if (moveId < 0) {
                        if (fixedStick) {
                            float sx = hud.stickX, sy = hud.stickY, sr = hud.stickRadius;
                            if (Math.hypot(x - sx, y - sy) <= sr * 1.85f) {
                                moveId = id;
                                originX = Math.round(sx);
                                originY = Math.round(sy);
                                aimMoveX = originX;
                                aimMoveY = originY;
                                int dx = x - aimMoveX, dy = y - aimMoveY;
                                hud.stick(dx, dy);
                                int dead = dp(16);
                                walk((dy < -dead ? 1 : dy > dead ? 4 : 0) | (dx < -dead ? 2 : dx > dead ? 8 : 0));
                            }
                        } else {
                            moveId = id;
                            int h = hud.safeHeight(), r = Math.round(.14f * h);
                            originX = Math.max(safeLeft + r, Math.min(x, v.getWidth() / 2 - r));
                            originY = Math.max(safeTop + Math.round(.35f * h), Math.min(y, safeTop + h - r));
                            aimMoveX = x; aimMoveY = y;
                            hud.stick(0, 0);
                        }
                    }
                } else if (lookId < 0) { lookId = id; aimX = x; aimY = y; }
                break;
            case MotionEvent.ACTION_MOVE:
                int m = e.findPointerIndex(moveId), l = e.findPointerIndex(lookId);
                if (m >= 0) {
                    int dx = Math.round(e.getX(m)) - aimMoveX, dy = Math.round(e.getY(m)) - aimMoveY;
                    hud.stick(dx, dy);
                    int dead = dp(16);
                    walk((dy < -dead ? 1 : dy > dead ? 4 : 0) | (dx < -dead ? 2 : dx > dead ? 8 : 0));
                }
                if (l >= 0) {
                    int nx = Math.round(e.getX(l)), ny = Math.round(e.getY(l));
                    if (nx != aimX || ny != aimY) Probe.motion(nx - aimX, ny - aimY);
                    aimX = nx;
                    aimY = ny;
                }
                for (TouchHud.ButtonKey btn : hud.buttons) {
                    if (!btn.dragLook || btn.pointer < 0) continue;
                    int bi = e.findPointerIndex(btn.pointer);
                    if (bi >= 0) {
                        int nx = Math.round(e.getX(bi)), ny = Math.round(e.getY(bi));
                        if (nx != btn.lastDragX || ny != btn.lastDragY)
                            Probe.motion(nx - btn.lastDragX, ny - btn.lastDragY);
                        btn.lastDragX = nx;
                        btn.lastDragY = ny;
                    }
                }
                break;
            case MotionEvent.ACTION_POINTER_UP:
            case MotionEvent.ACTION_UP:
                for (TouchHud.ButtonKey button : hud.buttons)
                    if (button.pointer == id) button.release();
                if (id == moveId) { moveId = -1; walk(0); hud.stick(0, 0); }
                if (id == lookId) lookId = -1;
                break;
            case MotionEvent.ACTION_CANCEL:
                releaseSticks();
                break;
        }
    }

    private boolean touch(View v, MotionEvent e) {
        if (mode != 0 || !running || !loaded || drawerOpen) return false;
        if (editingHud) return hud.handleEditTouch(e);
        int x = Math.round(e.getX()), y = Math.round(e.getY());
        // A physical mouse keeps its relative DirectInput path.
        if (e.isFromSource(InputDevice.SOURCE_TOUCHSCREEN)) {
            if (!touchAvailable() || !hasWindowFocus()) return true;
            int rawContext = Probe.inputContext();
            updateContext(rawContext);
            int context = rawContext & Probe.UI_MODE_MASK;
            int index = e.getActionIndex(), action = e.getActionMasked();
            float rx = v.getLeft() + e.getX(index), ry = v.getTop() + e.getY(index);

            // 1. Right-edge swipe-left opens the Evil Within right-side overlay popup.
            if (action == MotionEvent.ACTION_DOWN && e.getPointerCount() == 1 &&
                    rx >= root.getWidth() - Math.max(safeRight + dp(96), dp(96)) &&
                    hud.hit(rx, ry, false) == null) {
                edgeId = e.getPointerId(0);
                edgeDownX = rx;
                edgeDownY = ry;
            } else if (edgeId >= 0) {
                int ei = e.findPointerIndex(edgeId);
                if (action == MotionEvent.ACTION_CANCEL || action == MotionEvent.ACTION_UP ||
                        (action == MotionEvent.ACTION_POINTER_UP && e.getPointerId(index) == edgeId) || ei < 0) {
                    edgeId = -1;
                } else if (action == MotionEvent.ACTION_MOVE) {
                    float ex = v.getLeft() + e.getX(ei) - edgeDownX;
                    float ey = v.getTop() + e.getY(ei) - edgeDownY;
                    if (ex <= -dp(60) && Math.abs(ex) > Math.abs(ey) * 1.6f) {
                        edgeId = -1;
                        touchId = -1;
                        releaseInputs();
                        setDrawerOpen(true);
                        return true;
                    }
                    if (Math.abs(ey) > dp(48) && ex > -dp(24)) edgeId = -1;
                }
            }

            if (skipPointer >= 0) {
                if (action == MotionEvent.ACTION_CANCEL || action == MotionEvent.ACTION_UP ||
                        (action == MotionEvent.ACTION_POINTER_UP && e.getPointerId(index) == skipPointer))
                    releaseSkipGesture();
                return true;
            }

            // 2. Intro CG / Warning / Title: both virtual confirm button AND tapping anywhere on screen work!
            if (opening(context)) {
                if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
                    TouchHud.ButtonKey b = hud.hit(rx, ry, true);
                    if (b != null && b.pointer < 0) {
                        b.press(e.getPointerId(index), Math.round(rx), Math.round(ry));
                        return true;
                    }
                } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP ||
                        action == MotionEvent.ACTION_CANCEL) {
                    boolean handledBtn = false;
                    for (TouchHud.ButtonKey b : hud.buttons) {
                        if (b.pointer == e.getPointerId(index) || action == MotionEvent.ACTION_CANCEL) {
                            if (b.pointer >= 0) { b.release(); handledBtn = true; }
                        }
                    }
                    if (handledBtn) return true;
                }
            } else if (pointerMenu(context)) {
                // 3. Main Menu / Options / Dialogs: keep direct touch-to-click intact EVEN with sticks ON!
                if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
                    TouchHud.ButtonKey b = hud.hit(rx, ry, true);
                    if (b != null && b.pointer < 0) {
                        b.press(e.getPointerId(index), Math.round(rx), Math.round(ry));
                        return true;
                    }
                } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP ||
                        action == MotionEvent.ACTION_CANCEL) {
                    boolean handledBtn = false;
                    for (TouchHud.ButtonKey b : hud.buttons) {
                        if (b.pointer == e.getPointerId(index) || action == MotionEvent.ACTION_CANCEL) {
                            if (b.pointer >= 0) { b.release(); handledBtn = true; }
                        }
                    }
                    if (handledBtn) return true;
                }
            } else if (sticks) {
                if (context == Probe.UI_SKIPPABLE_CUTSCENE && action == MotionEvent.ACTION_DOWN &&
                        e.getPointerCount() == 1 && hud.hit(rx, ry, false) == null) {
                    skipPointer = e.getPointerId(0);
                    key(269, TOUCH, true);
                    return true;
                }
                playTouch(v, e);
                return true;
            }

            float px = v.getLeft() + e.getX() - surface.getLeft();
            float py = v.getTop() + e.getY() - surface.getTop();
            int width = surface.getWidth(), height = surface.getHeight();
            if (action == MotionEvent.ACTION_CANCEL || e.getPointerCount() != 1 ||
                    !(px >= 0 && px < width && py >= 0 && py < height)) {
                touchId = -1;
                return true;
            }
            if (action == MotionEvent.ACTION_DOWN) {
                touchId = -1;
                if (context == Probe.UI_SKIPPABLE_CUTSCENE) {
                    skipPointer = e.getPointerId(0);
                    key(269, TOUCH, true);
                    return true;
                }
                if (context != Probe.UI_INTRO_MOVIE && context != Probe.UI_OPENING_READY &&
                        context != Probe.UI_TITLE_PRESS_START &&
                        context != Probe.UI_POINTER_MENU && context != Probe.UI_POINTER_DIALOG) return true;
                tapMode = context;
                touchId = e.getPointerId(0);
                downX = px; downY = py;
            } else if (Math.hypot(px - downX, py - downY) >= dp(24)) {
                touchId = -1;
            } else if (action == MotionEvent.ACTION_UP && touchId == e.getPointerId(0)) {
                touchId = -1;
                if (e.getEventTime() - e.getDownTime() < 550)
                    Probe.menuTap(px / width, py / height);
            }
            return true;
        }
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN: key(256 + 12, MOUSE, true); break;
            case MotionEvent.ACTION_MOVE: Probe.motion(x - lastX, y - lastY); break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL: key(256 + 12, MOUSE, false); break;
            default: return true;
        }
        lastX = x;
        lastY = y;
        return true;
    }

    private int mode;
    private boolean selected;
    private int renderWidth, renderHeight;

    private void applyDriverEnv() {
        SharedPreferences dp = getSharedPreferences("driver", MODE_PRIVATE);
        String drvPath = dp.getString("path", "");
        String drvDir = dp.getString("dir", "");
        try {
            if (drvPath != null && !drvPath.isEmpty() && new File(drvPath).isFile()) {
                android.system.Os.setenv("TEW1_VK_DRIVER_PATH", drvPath, true);
                android.system.Os.setenv("TEW1_VK_DRIVER_DIR", drvDir != null ? drvDir : "", true);
                String apkLib = getApplicationInfo().sourceDir + "!/lib/arm64-v8a";
                android.system.Os.setenv("TEW1_VK_APK_LIB_DIR", apkLib, true);
                Log.i(TAG, "DRIVER_ENV active path=" + drvPath);
            } else {
                android.system.Os.unsetenv("TEW1_VK_DRIVER_PATH");
                android.system.Os.unsetenv("TEW1_VK_DRIVER_DIR");
                android.system.Os.unsetenv("TEW1_VK_APK_LIB_DIR");
            }
        } catch (android.system.ErrnoException ignored) {}
    }

    private void choose(String name, boolean remember) {
        if (selected || isFinishing() || isDestroyed() || importing) return;
        selected = true;
        if (remember) getSharedPreferences("display", MODE_PRIVATE).edit().putString("tier", name).apply();
        applyRuntimeConfig();
        applyDriverEnv();
        if (launcherBody != null) launcherBody.setVisibility(View.GONE);
        if (mode == 1) { renderWidth = 640; renderHeight = 360; }
        else if ("540p".equals(name)) { renderWidth = 960; renderHeight = 540; }
        else if (!"native".equals(name)) { renderWidth = 1280; renderHeight = 720; }
        if (renderWidth != 0) surface.getHolder().setFixedSize(renderWidth, renderHeight);
        surface.setVisibility(View.VISIBLE);
        surface.getHolder().addCallback(this);
    }

    private void setLanguage(boolean en) {
        english = en;
        getSharedPreferences("ui", MODE_PRIVATE).edit().putString("lang", en ? "en" : "zh").apply();
        refreshLauncherTexts();
        refreshDrawerTexts();
        refreshEditorTexts();
        if (hud != null) hud.invalidate();
    }

    private GradientDrawable panelDrawable(int fill, int stroke, int radiusDp) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setStroke(dp(1), stroke);
        d.setCornerRadius(dp(radiusDp));
        return d;
    }

    private Button styledButton(String text, boolean primary) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setTextSize(12);
        b.setTextColor(BONE);
        b.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        b.setBackground(panelDrawable(primary ? CRIMSON : IRON_FILL, primary ? CRIMSON_BRIGHT : IRON_STROKE, 6));
        b.setPadding(dp(8), dp(3), dp(8), dp(3));
        b.setMinimumHeight(dp(31));
        b.setMinHeight(dp(31));
        return b;
    }

    private LinearLayout.LayoutParams btnLp(int l, int t, int r, int b) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, -2);
        lp.setMargins(l, t, r, b);
        return lp;
    }

    private String detectSocLabel() {
        String soc = Build.VERSION.SDK_INT >= 31 ? Build.SOC_MODEL : Build.HARDWARE;
        String mfg = Build.VERSION.SDK_INT >= 31 ? Build.SOC_MANUFACTURER : "";
        String combined = ((mfg == null ? "" : mfg) + " " + (soc == null ? "" : soc) + " " + Build.HARDWARE).toUpperCase(Locale.US);
        String chip = (soc != null && !soc.isEmpty()) ? soc : Build.HARDWARE;
        if (combined.contains("QTI") || combined.contains("QUALCOMM") || combined.contains("SM") || combined.contains("SNAPDRAGON") || combined.contains("QCOM"))
            return chip + t(" · 骁龙/Adreno", " · Snapdragon");
        if (combined.contains("MEDIATEK") || combined.contains("MT") || combined.contains("DIMENSITY"))
            return chip + t(" · 天玑/Mali", " · Dimensity");
        return chip;
    }

    private void refreshGameStatus() {
        if (importStatus != null && !importing) {
            importStatus.setTextColor(AMBER);
            importStatus.setText(imports.summary());
        }
        if (importDirBtn != null) importDirBtn.setEnabled(!importing);
        if (importFileBtn != null) importFileBtn.setEnabled(!importing);
        SharedPreferences dp = getSharedPreferences("driver", MODE_PRIVATE);
        String drvPath = dp.getString("path", "");
        String drvName = dp.getString("name", "");
        boolean customDrv = drvPath != null && !drvPath.isEmpty() && new File(drvPath).isFile();
        if (driverStatus != null && !importing) {
            if (customDrv) {
                driverStatus.setTextColor(0xff9be7a8);
                driverStatus.setText(t("✓ 开源驱动：", "✓ Custom Driver: ") + drvName + "  (" + detectSocLabel() + ")");
            } else {
                driverStatus.setTextColor(ASH);
                driverStatus.setText(t("Vulkan 驱动：系统默认  (", "Vulkan Driver: System Default  (") + detectSocLabel() + ")");
            }
        }
        if (resetDriverBtn != null) {
            resetDriverBtn.setEnabled(customDrv && !importing);
            resetDriverBtn.setAlpha(customDrv && !importing ? 1.0f : 0.45f);
        }
        if (startBtn != null) {
            startBtn.setEnabled(!importing);
            startBtn.setText(imports.hasLibrary() ? t("开始游戏", "START GAME") :
                    t("导入本地运行库  ·  ARM64", "IMPORT LOCAL RUNTIME  ·  ARM64"));
            startBtn.setAlpha(importing ? 0.5f : 1.0f);
        }
    }

    private void refreshResButtons() {
        for (int i = 0; i < tiers.length; i++) {
            if (resButtons[i] == null) continue;
            boolean active = tiers[i].equals(selectedTier);
            String label = tiers[i].equals("native") ? t("原生分辨率", "Native") :
                    tiers[i].equals("720p") ? "1280 × 720" : "960 × 540";
            resButtons[i].setText(label);
            resButtons[i].setTextColor(active ? BONE : ASH);
            resButtons[i].setBackground(panelDrawable(active ? CRIMSON : IRON_FILL,
                    active ? CRIMSON_BRIGHT : IRON_STROKE, 6));
        }
        if (fps30Btn != null && fps60Btn != null) {
            boolean is60 = targetFps == 60;
            fps30Btn.setText(t("30 帧", "30 FPS"));
            fps60Btn.setText(t("60 帧", "60 FPS"));
            fps30Btn.setTextColor(!is60 ? BONE : ASH);
            fps60Btn.setTextColor(is60 ? BONE : ASH);
            fps30Btn.setBackground(panelDrawable(!is60 ? CRIMSON : IRON_FILL, !is60 ? CRIMSON_BRIGHT : IRON_STROKE, 6));
            fps60Btn.setBackground(panelDrawable(is60 ? CRIMSON : IRON_FILL, is60 ? CRIMSON_BRIGHT : IRON_STROKE, 6));
        }
        if (aspect169Btn != null && aspectOrigBtn != null) {
            aspect169Btn.setText(t("16:9 满屏", "16:9 Full"));
            aspectOrigBtn.setText(t("原版比例", "Original"));
            aspect169Btn.setTextColor(!aspectOrig ? BONE : ASH);
            aspectOrigBtn.setTextColor(aspectOrig ? BONE : ASH);
            aspect169Btn.setBackground(panelDrawable(!aspectOrig ? CRIMSON : IRON_FILL, !aspectOrig ? CRIMSON_BRIGHT : IRON_STROKE, 6));
            aspectOrigBtn.setBackground(panelDrawable(aspectOrig ? CRIMSON : IRON_FILL, aspectOrig ? CRIMSON_BRIGHT : IRON_STROKE, 6));
        }
    }

    private void refreshLauncherTexts() {
        if (tagLabel == null) return;
        String version;
        try {
            version = getPackageManager().getPackageInfo(getPackageName(), 0).versionName;
        } catch (Exception e) {
            version = "0.1.0-dev.16";
        }
        tagLabel.setText("THE EVIL WITHIN  ·  " + version + "  ·  © yiyuan0729");
        if (!started) {
            heading.setText(mode == 0 ? t("恶灵附身", "THE EVIL WITHIN")
                    : t("DXVK 桥接诊断", "DXVK Bridge Probe"));
        }
        subLabel.setText(imports.standalone()
                ? t("独立启动器 · 请自备 GOG 游戏目录和本地运行库",
                    "Standalone launcher · Requires GOG files and a local runtime")
                : mode == 0
                ? t("静态重编译 · R_STATIC_LOCKED · 游戏中右缘左滑呼出控制弹窗",
                    "Static Recomp · R_STATIC_LOCKED · Swipe left from right edge in-game for overlay")
                : "D3D11 · BC1 / BC3 · Standalone Probe");
        if (langZhBtn != null && langEnBtn != null) {
            langZhBtn.setBackground(panelDrawable(!english ? CRIMSON : IRON_FILL,
                    !english ? CRIMSON_BRIGHT : IRON_STROKE, 6));
            langZhBtn.setTextColor(!english ? BONE : ASH);
            langEnBtn.setBackground(panelDrawable(english ? CRIMSON : IRON_FILL,
                    english ? CRIMSON_BRIGHT : IRON_STROKE, 6));
            langEnBtn.setTextColor(english ? BONE : ASH);
        }
        if (importDirBtn != null) importDirBtn.setText(t("导入游戏 · 40G / 59G", "Import · 40G / 59G"));
        if (importFileBtn != null) importFileBtn.setText(t("补充与检查", "Add or verify"));
        if (importDriverBtn != null) importDriverBtn.setText(t("导入开源驱动", "Import Driver"));
        if (resetDriverBtn != null) resetDriverBtn.setText(t("系统驱动", "Sys Driver"));
        if (exportLogBtn != null) exportLogBtn.setText(t("导出运行日志", "Export Logs"));
        if (startBtn != null) startBtn.setText(t("开始游戏", "START GAME"));
        refreshResButtons();
        refreshGameStatus();
    }

    void launchImportTree(int request) {
        if (importing) return;
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        try { startActivityForResult(intent, request); }
        catch (Exception ex) { toast(t("系统文件选择器不可用", "System file picker unavailable")); }
    }

    void launchImportFiles() {
        if (importing) return;
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        intent.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        try { startActivityForResult(intent, REQ_IMPORT_FILES); }
        catch (Exception ex) { toast(t("系统文件选择器不可用", "System file picker unavailable")); }
    }

    private void launchImportDriver() {
        if (importing) return;
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        try { startActivityForResult(intent, REQ_IMPORT_DRIVER); }
        catch (Exception ex) { toast(t("系统文件选择器不可用", "System file picker unavailable")); }
    }

    private void launchExportLog() {
        if (importing) return;
        Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("text/plain");
        String stamp = new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new Date());
        intent.putExtra(Intent.EXTRA_TITLE, "tew1_runtime_log_" + stamp + ".txt");
        try { startActivityForResult(intent, REQ_EXPORT_LOG); }
        catch (Exception ex) { toast(t("无法打开导出目录选择器", "Cannot open export picker")); }
    }

    private void toast(String msg) {
        android.widget.Toast.makeText(this, msg, android.widget.Toast.LENGTH_LONG).show();
    }

    private static String safeName(String raw) {
        if (raw == null || raw.isEmpty() || raw.contains("/") || raw.contains("\\") ||
                ".".equals(raw) || "..".equals(raw)) return null;
        return raw;
    }

    private void copyStreamToFile(Uri src, File dst) throws IOException {
        File parent = dst.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs())
            throw new IOException("mkdir failed: " + parent);
        File tmp = new File(parent, dst.getName() + ".part");
        try (InputStream in = getContentResolver().openInputStream(src);
             FileOutputStream out = new FileOutputStream(tmp)) {
            if (in == null) throw new IOException("Cannot open input stream");
            byte[] buf = new byte[131072];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
        }
        if (dst.exists() && !dst.delete()) throw new IOException("Replace failed: " + dst.getName());
        if (!tmp.renameTo(dst)) throw new IOException("Rename failed: " + dst.getName());
    }

    private static boolean isArm64Elf(File f) {
        if (!f.isFile() || f.length() < 24) return false;
        byte[] h = new byte[24];
        try (FileInputStream in = new FileInputStream(f)) {
            if (in.read(h) < 20) return false;
        } catch (IOException e) { return false; }
        int machine = (h[18] & 0xff) | ((h[19] & 0xff) << 8);
        return h[0] == 0x7f && h[1] == 'E' && h[2] == 'L' && h[3] == 'F' && h[4] == 2 && machine == 183;
    }

    private static void deleteRecursive(File f) {
        if (f == null || !f.exists()) return;
        File[] kids = f.listFiles();
        if (kids != null) for (File k : kids) deleteRecursive(k);
        f.delete();
    }

    private void importDriverFromUri(Uri uri) {
        String displayName = queryDisplayName(uri);
        if (displayName == null) displayName = "driver.zip";
        final String srcName = displayName;
        importing = true;
        refreshGameStatus();
        new Thread(() -> {
            try {
                File driversRoot = new File(getFilesDir(), "drivers");
                if (!driversRoot.isDirectory() && !driversRoot.mkdirs()) throw new IOException("mkdir drivers failed");
                File targetDir = new File(driversRoot, "custom_" + System.currentTimeMillis());
                if (!targetDir.mkdirs()) throw new IOException("mkdir driver dir failed");

                String metaName = srcName;
                String metaLib = null;
                File mainSo = null;

                if (srcName.toLowerCase(Locale.US).endsWith(".so")) {
                    File dst = new File(targetDir, srcName);
                    copyStreamToFile(uri, dst);
                    if (!isArm64Elf(dst)) throw new IOException(t("所选 .so 不是 ARM64 Vulkan 驱动", "Selected .so is not an ARM64 ELF"));
                    mainSo = dst;
                } else {
                    try (InputStream raw = getContentResolver().openInputStream(uri);
                         ZipInputStream zis = new ZipInputStream(raw)) {
                        if (raw == null) throw new IOException("Cannot open driver package");
                        ZipEntry ze;
                        byte[] buf = new byte[65536];
                        while ((ze = zis.getNextEntry()) != null) {
                            if (ze.isDirectory()) continue;
                            String base = new File(ze.getName()).getName();
                            String clean = safeName(base);
                            if (clean == null) continue;
                            File out = new File(targetDir, clean);
                            try (FileOutputStream fos = new FileOutputStream(out)) {
                                int n;
                                while ((n = zis.read(buf)) > 0) fos.write(buf, 0, n);
                            }
                            if ("meta.json".equalsIgnoreCase(clean)) {
                                byte[] jb = new byte[(int)Math.min(out.length(), 65536)];
                                try (FileInputStream fin = new FileInputStream(out)) { fin.read(jb); }
                                JSONObject obj = new JSONObject(new String(jb, StandardCharsets.UTF_8));
                                String n1 = obj.optString("name", "");
                                String ver = obj.optString("driverVersion", "");
                                if (!n1.isEmpty()) metaName = ver.isEmpty() ? n1 : (n1 + " " + ver);
                                String lib = safeName(obj.optString("libraryName", ""));
                                if (lib != null) metaLib = lib;
                            }
                        }
                    }
                    if (metaLib != null) {
                        File cand = new File(targetDir, metaLib);
                        if (isArm64Elf(cand)) mainSo = cand;
                    }
                    if (mainSo == null) {
                        File[] sos = targetDir.listFiles((d, n) -> n.toLowerCase(Locale.US).endsWith(".so"));
                        if (sos != null) {
                            for (File s : sos) {
                                String l = s.getName().toLowerCase(Locale.US);
                                if ((l.contains("vulkan") || l.contains("turnip") || l.contains("freedreno") || l.contains("mali") || l.contains("panfrost")) && isArm64Elf(s)) {
                                    mainSo = s; break;
                                }
                            }
                            if (mainSo == null) for (File s : sos) if (isArm64Elf(s)) { mainSo = s; break; }
                        }
                    }
                    if (mainSo == null) {
                        deleteRecursive(targetDir);
                        throw new IOException(t("压缩包内未找到有效的 ARM64 Vulkan .so 驱动", "No valid ARM64 Vulkan .so found in zip"));
                    }
                }

                // Clean previous custom driver folders
                File[] existing = driversRoot.listFiles();
                if (existing != null) {
                    for (File old : existing)
                        if (old.isDirectory() && !old.equals(targetDir)) deleteRecursive(old);
                }

                final String finalName = metaName;
                final String finalPath = mainSo.getAbsolutePath();
                final String finalDir = targetDir.getAbsolutePath();
                getSharedPreferences("driver", MODE_PRIVATE).edit()
                        .putString("path", finalPath)
                        .putString("dir", finalDir)
                        .putString("name", finalName)
                        .apply();
                Log.i(TAG, "DRIVER_IMPORTED name=" + finalName + " path=" + finalPath);
                runOnUiThread(() -> {
                    importing = false;
                    refreshGameStatus();
                    toast(t("已导入并启用开源驱动：" + finalName, "Imported & enabled driver: " + finalName));
                });
            } catch (Exception ex) {
                Log.e(TAG, "DRIVER_IMPORT_FAILED", ex);
                runOnUiThread(() -> {
                    importing = false;
                    refreshGameStatus();
                    toast(t("驱动导入失败：" + ex.getMessage(), "Driver import failed: " + ex.getMessage()));
                });
            }
        }, "TEW1-DriverImport").start();
    }

    private void exportLogsToUri(Uri uri) {
        importing = true;
        refreshGameStatus();
        new Thread(() -> {
            try (OutputStream out = getContentResolver().openOutputStream(uri)) {
                if (out == null) throw new IOException("Cannot open export target");
                StringBuilder sb = new StringBuilder();
                sb.append("=== The Evil Within Android Recomp Runtime Log ===\n");
                sb.append("Time: ").append(new Date()).append("\n");
                sb.append("Device: ").append(Build.MANUFACTURER).append(" ").append(Build.MODEL)
                        .append(" (SDK ").append(Build.VERSION.SDK_INT).append(", ").append(detectSocLabel()).append(")\n");
                sb.append("Config: tier=").append(selectedTier)
                        .append(" fps=").append(targetFps)
                        .append(" aspect=").append(aspectOrig ? "orig(2.5:1)" : "16:9(cutscene-orig)")
                        .append("\n");
                SharedPreferences dp = getSharedPreferences("driver", MODE_PRIVATE);
                sb.append("Driver: ").append(dp.getString("name", "System Default"))
                        .append(" [").append(dp.getString("path", "system")).append("]\n\n");
                out.write(sb.toString().getBytes(StandardCharsets.UTF_8));

                out.write("=== Recent TEW1_G3_R Logcat ===\n".getBytes(StandardCharsets.UTF_8));
                try {
                    Process proc = new ProcessBuilder("logcat", "-d", "-t", "800", "-s", "TEW1_G3_R:V").start();
                    try (BufferedReader br = new BufferedReader(new InputStreamReader(proc.getInputStream(), StandardCharsets.UTF_8))) {
                        String line;
                        while ((line = br.readLine()) != null) {
                            out.write(line.getBytes(StandardCharsets.UTF_8));
                            out.write('\n');
                        }
                    }
                    proc.destroy();
                } catch (Exception lcErr) {
                    out.write(("logcat unavailable: " + lcErr + "\n").getBytes(StandardCharsets.UTF_8));
                }

                File ext = getExternalFilesDir(null);
                File latest = null;
                if (ext != null) {
                    File[] logs = ext.listFiles((d, n) -> n.startsWith("entry-") && n.endsWith(".txt"));
                    if (logs != null) {
                        for (File f : logs)
                            if (latest == null || f.lastModified() > latest.lastModified()) latest = f;
                    }
                }
                if (latest != null && latest.isFile()) {
                    out.write(("\n=== Latest Native Trace: " + latest.getName() + " ===\n").getBytes(StandardCharsets.UTF_8));
                    long len = latest.length();
                    long maxKeep = 512L * 1024L;
                    try (FileInputStream fin = new FileInputStream(latest)) {
                        if (len > maxKeep) {
                            fin.skip(len - maxKeep);
                            out.write("[... truncated earlier lines ...]\n".getBytes(StandardCharsets.UTF_8));
                        }
                        byte[] buf = new byte[32768];
                        int n;
                        while ((n = fin.read(buf)) > 0) out.write(buf, 0, n);
                    }
                }
                out.flush();
                Log.i(TAG, "LOG_EXPORTED uri=" + uri);
                runOnUiThread(() -> {
                    importing = false;
                    refreshGameStatus();
                    toast(t("运行日志已成功导出", "Runtime log exported successfully"));
                });
            } catch (Exception ex) {
                Log.e(TAG, "LOG_EXPORT_FAILED", ex);
                runOnUiThread(() -> {
                    importing = false;
                    refreshGameStatus();
                    toast(t("导出日志失败：" + ex.getMessage(), "Log export failed: " + ex.getMessage()));
                });
            }
        }, "TEW1-LogExport").start();
    }

    String queryDisplayName(Uri uri) {
        try (Cursor cur = getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (cur != null && cur.moveToFirst()) return safeName(cur.getString(0));
        } catch (Exception ignored) {}
        return null;
    }

    @Override protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (res != RESULT_OK || data == null) return;
        if (req == REQ_IMPORT_DRIVER && data.getData() != null) {
            importDriverFromUri(data.getData());
            return;
        }
        if (req == REQ_EXPORT_LOG && data.getData() != null) {
            exportLogsToUri(data.getData());
            return;
        }
        if (!importing && (req == REQ_IMPORT_TREE || req == REQ_IMPORT_FILES ||
                req == ImportScreen.FULL || req == ImportScreen.ADD_FOLDER ||
                (req == ImportScreen.RUNTIME && imports.standalone()))) {
            imports.handle(req, data);
        }
    }

    private void presets(LinearLayout card) {
        SharedPreferences disp = getSharedPreferences("display", MODE_PRIVATE);
        selectedTier = disp.getString("tier", "720p");
        targetFps = disp.getInt("target_fps", 30);
        fgTarget = disp.getInt("fg_target", 0);
        aspectOrig = "orig".equals(disp.getString("aspect_mode", "16:9"));
        if (getIntent().hasExtra("target_fps")) targetFps = getIntent().getIntExtra("target_fps", targetFps);
        if (getIntent().hasExtra("fg_target")) fgTarget = getIntent().getIntExtra("fg_target", fgTarget);
        if (getIntent().hasExtra("aspect_mode")) aspectOrig = "orig".equals(getIntent().getStringExtra("aspect_mode"));

        String requested = getIntent().getStringExtra("resolution");
        if (mode == 1 || "720p".equals(requested) || "540p".equals(requested) || "native".equals(requested)) {
            choose(requested, false);
            return;
        }

        launcherBody = new LinearLayout(this);
        launcherBody.setOrientation(LinearLayout.VERTICAL);

        // Row 1: Resolution buttons
        LinearLayout resRow = new LinearLayout(this);
        resRow.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < tiers.length; i++) {
            final String tier = tiers[i];
            Button b = styledButton("", false);
            b.setOnClickListener(v -> {
                selectedTier = tier;
                getSharedPreferences("display", MODE_PRIVATE).edit().putString("tier", tier).apply();
                refreshResButtons();
            });
            resButtons[i] = b;
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1f);
            lp.setMargins(i == 0 ? 0 : dp(5), 0, 0, dp(5));
            resRow.addView(b, lp);
        }
        launcherBody.addView(resRow);

        // Row 2: 30/60 FPS + 16:9/Original Aspect Ratio side-by-side
        LinearLayout optRow = new LinearLayout(this);
        optRow.setOrientation(LinearLayout.HORIZONTAL);
        fps30Btn = styledButton("", false);
        fps30Btn.setOnClickListener(v -> { targetFps = 30; applyRuntimeConfig(); });
        fps60Btn = styledButton("", false);
        fps60Btn.setOnClickListener(v -> { targetFps = 60; applyRuntimeConfig(); });
        aspect169Btn = styledButton("", false);
        aspect169Btn.setOnClickListener(v -> { aspectOrig = false; applyRuntimeConfig(); });
        aspectOrigBtn = styledButton("", false);
        aspectOrigBtn.setOnClickListener(v -> { aspectOrig = true; applyRuntimeConfig(); });
        Button[] opts = {fps30Btn, fps60Btn, aspect169Btn, aspectOrigBtn};
        for (int i = 0; i < opts.length; i++) {
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1f);
            lp.setMargins(i == 0 ? 0 : (i == 2 ? dp(10) : dp(4)), 0, 0, dp(5));
            optRow.addView(opts[i], lp);
        }
        launcherBody.addView(optRow);

        // Row 3: Game Files, Custom Vulkan Driver & Log Export box
        LinearLayout importBox = new LinearLayout(this);
        importBox.setOrientation(LinearLayout.VERTICAL);
        importBox.setPadding(dp(10), dp(6), dp(10), dp(6));
        importBox.setBackground(panelDrawable(0xff100b0c, 0xff3b2326, 6));
        importStatus = label(importBox, "", AMBER, 11, false);
        driverStatus = label(importBox, "", ASH, 10, false);

        LinearLayout impRow1 = new LinearLayout(this);
        impRow1.setOrientation(LinearLayout.HORIZONTAL);
        importDirBtn = styledButton("", false);
        importDirBtn.setOnClickListener(v -> imports.select());
        importFileBtn = styledButton("", false);
        importFileBtn.setOnClickListener(v -> imports.extras());
        LinearLayout.LayoutParams r1a = new LinearLayout.LayoutParams(0, -2, 1f);
        r1a.setMargins(0, dp(4), dp(5), 0);
        LinearLayout.LayoutParams r1b = new LinearLayout.LayoutParams(0, -2, 1f);
        r1b.setMargins(0, dp(4), 0, 0);
        impRow1.addView(importDirBtn, r1a);
        impRow1.addView(importFileBtn, r1b);
        importBox.addView(impRow1);

        LinearLayout impRow2 = new LinearLayout(this);
        impRow2.setOrientation(LinearLayout.HORIZONTAL);
        importDriverBtn = styledButton("", false);
        importDriverBtn.setOnClickListener(v -> launchImportDriver());
        resetDriverBtn = styledButton("", false);
        resetDriverBtn.setOnClickListener(v -> {
            getSharedPreferences("driver", MODE_PRIVATE).edit().clear().apply();
            refreshGameStatus();
            toast(t("已切换回系统默认 Vulkan 驱动", "Switched back to system Vulkan driver"));
        });
        exportLogBtn = styledButton("", false);
        exportLogBtn.setOnClickListener(v -> launchExportLog());
        LinearLayout.LayoutParams r2a = new LinearLayout.LayoutParams(0, -2, 1.15f);
        r2a.setMargins(0, dp(4), dp(5), 0);
        LinearLayout.LayoutParams r2b = new LinearLayout.LayoutParams(0, -2, 0.85f);
        r2b.setMargins(0, dp(4), dp(5), 0);
        LinearLayout.LayoutParams r2c = new LinearLayout.LayoutParams(0, -2, 1f);
        r2c.setMargins(0, dp(4), 0, 0);
        impRow2.addView(importDriverBtn, r2a);
        impRow2.addView(resetDriverBtn, r2b);
        impRow2.addView(exportLogBtn, r2c);
        importBox.addView(impRow2);

        LinearLayout.LayoutParams boxLp = new LinearLayout.LayoutParams(-1, -2);
        boxLp.setMargins(0, 0, 0, dp(6));
        launcherBody.addView(importBox, boxLp);

        // Primary Start CTA
        startBtn = styledButton("", true);
        startBtn.setTextSize(14);
        startBtn.setMinimumHeight(dp(38));
        startBtn.setMinHeight(dp(38));
        startBtn.setOnClickListener(v -> imports.start(() -> choose(selectedTier, true)));
        launcherBody.addView(startBtn, btnLp(0, 0, 0, dp(1)));

        card.addView(launcherBody);
        refreshLauncherTexts();
    }

    private int dp(int v) { return Math.round(v * getResources().getDisplayMetrics().density); }
    private TextView label(LinearLayout parent, String text, int color, int size, boolean mono) {
        TextView t = new TextView(this);
        t.setText(text);
        t.setTextSize(size);
        t.setTextColor(color);
        t.setTypeface(mono ? Typeface.MONOSPACE : Typeface.create("sans-serif-medium", Typeface.NORMAL));
        t.setLineSpacing(dp(1), 1);
        t.setPadding(0, dp(1), 0, dp(1));
        parent.addView(t);
        return t;
    }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        imports = new ImportScreen(this);
        if (imports.standalone()) setIntent(new Intent(Intent.ACTION_MAIN));
        SharedPreferences uiPrefs = getSharedPreferences("ui", MODE_PRIVATE);
        english = "en".equals(uiPrefs.getString("lang", "zh"));
        fixedStick = uiPrefs.getBoolean("fixed_stick", true);
        perfMonitorVisible = uiPrefs.getBoolean("perf_monitor", true);
        perfLocked = uiPrefs.getBoolean("perf_locked", false);
        perfCustomX = uiPrefs.getFloat("perf_x", -1f);
        perfCustomY = uiPrefs.getFloat("perf_y", -1f);

        Window window = getWindow();
        window.setBackgroundDrawable(new ColorDrawable(BG_DARK));
        WindowManager.LayoutParams lp = window.getAttributes();
        lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        window.setAttributes(lp);
        if (Build.VERSION.SDK_INT >= 30) window.setDecorFitsSystemWindows(false);

        // The guest executes some command lists more than once. DXVK 1.9's
        // default discards the recorded chunks on their first execution.
        File config = new File(getCacheDir(), "tew1-dxvk.conf");
        try (FileOutputStream stream = new FileOutputStream(config)) {
            String options = "d3d11.dcSingleUseMode = False\n";
            boolean test = getIntent().getBooleanExtra("bridge_test", false);
            if (!test) options += "dxvk.enableStateCache = True\ndxvk.numCompilerThreads = 2\n";
            android.system.Os.setenv("TEW1_CACHE_ROOT", getCacheDir().getAbsolutePath(), true);
            android.system.Os.setenv("DXVK_STATE_CACHE", "0", true);
            android.system.Os.setenv("TEW1_VERBOSE_API", getIntent().getBooleanExtra("verbose_api", false) ? "1" : "0", true);
            android.system.Os.setenv("TEW1_PROFILE", getIntent().getBooleanExtra("profile", false) ? "1" : "0", true);
            android.system.Os.setenv("TEW1_FRAMES", getIntent().getBooleanExtra("measure_frames", false) ? "1" : "0", true);
            android.system.Os.setenv("TEW1_CENTER_HISTORY", getIntent().getBooleanExtra("center_history", false) ? "1" : "0", true);
            android.system.Os.setenv("TEW1_CUT_AUDIT", getIntent().getBooleanExtra("cut_audit", false) ? "1" : "0", true);
            boolean privateTest = getIntent().getBooleanExtra("dev8_test", false);
            String slot = getIntent().getStringExtra("test_save");
            String registry = privateTest && "yard".equals(slot) ? getIntent().getStringExtra("registry_mode") : null;
            android.system.Os.setenv("TEW1_REGISTRY",
                "sc".equals(registry) || "expedited".equals(registry) ? registry : "default", true);
            boolean captureLoading = privateTest && ("yard".equals(slot) || "room".equals(slot))
                && getIntent().getBooleanExtra("capture_loading", false);
            android.system.Os.setenv("TEW1_CAPTURE_LOADING", captureLoading ? "1" : "0", true);
            if ("V2352A".equals(android.os.Build.MODEL))
                options += "d3d11.floatControls = False\n";
            stream.write(options.getBytes(StandardCharsets.UTF_8));
            android.system.Os.setenv("DXVK_CONFIG_FILE", config.getAbsolutePath(), true);
            if (getIntent().getBooleanExtra("bridge_test", false)) {
                File diagnostic = new File(getCacheDir(), "post-probe");
                if (!diagnostic.isDirectory() && !diagnostic.mkdir())
                    throw new IOException("Shader diagnostics directory");
                android.system.Os.setenv("DXVK_SHADER_DUMP_PATH", diagnostic.getAbsolutePath(), true);
            } else {
                android.system.Os.unsetenv("DXVK_SHADER_DUMP_PATH");
            }
            android.system.Os.setenv("TEW1_WAIT_CHAPTER",
                    getIntent().getBooleanExtra("wait_chapter_assets", false) ? "1" : "0", true);
        } catch (IOException | android.system.ErrnoException ex) {
            throw new IllegalStateException("Cannot configure DXVK command list replay", ex);
        }

        mode = getIntent().getBooleanExtra("bridge_test", false) ? 1 : 0;
        debugPreviewWeapon = getIntent().getBooleanExtra("preview_weapon_hud", false);
        Probe.frameLimit = mode == 0 ? Math.max(0, getIntent().getIntExtra("frame_limit", 0)) : 0;
        root = new FrameLayout(this);
        root.setBackgroundColor(BG_DARK);
        surface = new SurfaceView(this) {
            @Override protected void onMeasure(int ws, int hs) {
                if (renderWidth == 0) { super.onMeasure(ws, hs); return; }
                int w = MeasureSpec.getSize(ws), h = MeasureSpec.getSize(hs);
                double scale = Math.min((double) w / renderWidth, (double) h / renderHeight);
                setMeasuredDimension((int)Math.round(renderWidth * scale), (int)Math.round(renderHeight * scale));
            }
        };
        surface.setVisibility(View.GONE);
        surface.setOnTouchListener(this::touch);
        SurfaceHolder holder = surface.getHolder();
        holder.setFormat(android.graphics.PixelFormat.RGBA_8888);
        root.addView(surface, new FrameLayout.LayoutParams(-1, -1, Gravity.CENTER));
        hud = new TouchHud();
        surface.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> hud.positionKeys());
        root.addView(hud, new FrameLayout.LayoutParams(-1, -1));
        buildPerfMonitor();
        buildEditorBar();
        buildDrawer();

        // Evil Within 1 dark horror launcher card (symmetrically centered)
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(18), dp(8), dp(18), dp(8));
        card.setBackground(panelDrawable(CARD_BG, CARD_STROKE, 10));

        View topBar = new View(this);
        topBar.setBackgroundColor(CRIMSON);
        LinearLayout.LayoutParams barLp = new LinearLayout.LayoutParams(-1, dp(3));
        barLp.setMargins(0, 0, 0, dp(4));
        card.addView(topBar, barLp);

        LinearLayout headerRow = new LinearLayout(this);
        headerRow.setOrientation(LinearLayout.HORIZONTAL);
        headerRow.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout titleCol = new LinearLayout(this);
        titleCol.setOrientation(LinearLayout.VERTICAL);
        tagLabel = label(titleCol, "", AMBER, 10, true);
        heading = label(titleCol, "", BONE, 18, false);
        headerRow.addView(titleCol, new LinearLayout.LayoutParams(0, -2, 1f));

        if (mode == 0) {
            LinearLayout langWrap = new LinearLayout(this);
            langWrap.setOrientation(LinearLayout.HORIZONTAL);
            langZhBtn = compactBtn("中文", !english);
            langZhBtn.setOnClickListener(v -> setLanguage(false));
            langEnBtn = compactBtn("EN", english);
            langEnBtn.setOnClickListener(v -> setLanguage(true));
            LinearLayout.LayoutParams zlp = new LinearLayout.LayoutParams(-2, -2);
            zlp.setMargins(0, 0, dp(4), 0);
            langWrap.addView(langZhBtn, zlp);
            langWrap.addView(langEnBtn, new LinearLayout.LayoutParams(-2, -2));
            headerRow.addView(langWrap, new LinearLayout.LayoutParams(-2, -2));
        }
        card.addView(headerRow);

        subLabel = label(card, "", ASH, 10, false);
        View line = new View(this);
        line.setBackgroundColor(CARD_STROKE);
        LinearLayout.LayoutParams divider = new LinearLayout.LayoutParams(-1, dp(1));
        divider.setMargins(0, dp(3), 0, dp(5));
        card.addView(line, divider);

        detail = label(card, "", BONE, 11, false);
        detail.setVisibility(View.GONE);
        location = label(card, "", ASH, 10, false);
        location.setVisibility(View.GONE);
        panel = new ScrollView(this);
        panel.addView(card);
        final int width = getResources().getDisplayMetrics().widthPixels;
        FrameLayout.LayoutParams fp = new FrameLayout.LayoutParams(
              Math.min(dp(mode == 0 ? 640 : 410), width - dp(48)), -2, Gravity.CENTER);
        root.addView(panel, fp);
        root.addOnLayoutChangeListener((view, l, t, r, b, ol, ot, or, ob) -> {
            if (r - l != or - ol || b - t != ob - ot) layoutOverlays();
        });
        root.setOnApplyWindowInsetsListener((view, insets) -> {
            updateCutout(insets);
            return insets;
        });
        setContentView(root);
        applyImmersiveMode();
        presets(card);
        refreshLauncherTexts();
    }

    @Override protected void onNewIntent(android.content.Intent intent) {
        super.onNewIntent(intent);
        Log.i(TAG, "TASK_REUSED running=" + running + " slot=" +
                getIntent().getStringExtra("test_save"));
    }
    @Override protected void onStart() {
        super.onStart();
        if (mode == 0) pad.listen(this, this::syncHud);
    }
    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        applyImmersiveMode();
        if (loaded && running) Probe.setPaused(false);
        syncHud();
        if (!started) refreshGameStatus();
    }
    @Override protected void onPause() {
        resumed = false;
        setDrawerOpen(false);
        if (editingHud) finishHudEdit(false);
        releaseInputs();
        pad.reset();
        if (loaded && running) Probe.setPaused(true);
        syncHud();
        super.onPause();
    }
    @Override protected void onStop() {
        if (mode == 0) pad.stop();
        super.onStop();
    }
    @Override protected void onDestroy() {
        updateBack(false);
        surface.removeCallbacks(contextPoll);
        surface.removeCallbacks(perfPoll);
        if (loaded && isFinishing()) Probe.retire();
        imports.destroy();
        super.onDestroy();
    }
    @Override public void surfaceCreated(SurfaceHolder holder) {}

    private void snapshot(File root) {
        if (mode != 1 || isFinishing() || isDestroyed()) return;
        try {
            final int[] code = { -1 };
            final Bitmap[] image = { null };
            final CountDownLatch copied = new CountDownLatch(1);
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed() || surface.getWidth() <= 0 || surface.getHeight() <= 0) {
                    copied.countDown();
                    return;
                }
                Bitmap frame = Bitmap.createBitmap(surface.getWidth(), surface.getHeight(), Bitmap.Config.ARGB_8888);
                image[0] = frame;
                try {
                    PixelCopy.request(surface, frame, result -> {
                        code[0] = result;
                        copied.countDown();
                    }, new Handler(Looper.getMainLooper()));
                } catch (IllegalArgumentException invalid) {
                    frame.recycle();
                    image[0] = null;
                    copied.countDown();
                }
            });
            if (!copied.await(2, TimeUnit.SECONDS) || code[0] != PixelCopy.SUCCESS) {
                Log.w(TAG, "SURFACE_COPY failed rc=" + code[0]);
                return;
            }
            Bitmap frame = image[0];
            int width = frame.getWidth(), height = frame.getHeight();
            File png = new File(root, "surface-" + android.os.Process.myPid() + "-" + mode + ".png");
            try (FileOutputStream out = new FileOutputStream(png)) {
                if (!frame.compress(Bitmap.CompressFormat.PNG, 100, out))
                    throw new IOException("PNG encoding failed");
            } finally {
                frame.recycle();
            }
            Log.i(TAG, "SURFACE_COPY mode=" + mode + " size=" + width + "x" + height);
        } catch (Exception failure) {
            Log.w(TAG, "SURFACE_COPY failed", failure);
        }
    }

    private void migrateUserProfileSubtitles(File savesRoot, String folder) {
        if (!ProfileSubtitles.allowed(folder)) return;
        SharedPreferences prefs = getSharedPreferences("migrations", MODE_PRIVATE);
        String key = "subtitles_v1_" + folder;
        try {
            String message = ProfileSubtitles.migrate(savesRoot, folder, new ProfileSubtitles.Marker() {
                public boolean done() { return prefs.getBoolean(key, false); }
                public void mark() throws IOException {
                    if (!prefs.edit().putBoolean(key, true).commit()) throw new IOException("Migration marker");
                }
            });
            Log.i(TAG, message + " folder=" + folder);
        } catch (IOException | SecurityException error) {
            Log.w(TAG, "PROFILE_SUBTITLE_SKIPPED folder=" + folder, error);
        }
    }

    private String saveFolder() throws IOException {
        if (!getIntent().hasExtra("test_save")) return "user";
        String slot = getIntent().getStringExtra("test_save");
        if ("fresh".equals(slot)) return "p6-dev13-fresh";
        if ("user_copy".equals(slot)) {
            if (!new File(getFilesDir(), "p6-dev13-user-copy/" + ProfileSubtitles.PATH).isFile())
                throw new IOException("Missing isolated user_copy profile.bin");
            return "p6-dev13-user-copy";
        }
        if (!"yard".equals(slot) && !"room".equals(slot)) throw new IOException("Unknown test save");
        String folder = (getIntent().getBooleanExtra("dev8_test", false) ? "p6-dev8-" : "p6-dev7-") + slot;
        if (!new File(getFilesDir(), folder + "/Documents/My Games/TangoGameworks/" +
                "The Evil Within/base/savegame/QUICKSAVE/inventory.zwei").isFile())
            throw new IOException("Missing isolated test save");
        return folder;
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        Log.i(TAG, "SURFACE_CHANGED size=" + width + "x" + height);
        final Surface current = holder.getSurface();
        if (isFinishing() || isDestroyed() || width <= 0 || height <= 0 || !current.isValid()) return;
        if (renderWidth != 0 && (width != renderWidth || height != renderHeight)) return;
        if (started && !running) return;
        final float hz = getWindowManager().getDefaultDisplay().getRefreshRate();
        if (!loaded) {
            try {
                imports.loadLibrary();
                loaded = true;
            } catch (LinkageError error) {
                show(t("加载失败", "Load Failed"), error.toString(), "", false);
                return;
            }
        }
        Probe.pointerTarget = surface;
        surface.setKeepScreenOn(true);
        Probe.setPaused(!resumed);
        Probe.attachSurface(current, hz);
        if (started) {
            syncHud();
            return;
        }
        started = running = true;
        detail.setVisibility(View.VISIBLE);
        detail.setText(t("正在核对 GOG 游戏文件 SHA-256...", "Verifying GOG EvilWithin.exe SHA-256..."));
        final File root = getExternalFilesDir(null);
        Log.i(TAG, "ACTIVITY pid=" + android.os.Process.myPid() + " mode=" + mode +
                   " surface=" + width + "x" + height + " hz=" + hz +
                   " fps=" + targetFps + " aspect=" + (aspectOrig ? "orig" : "16:9"));
        new Thread(null, () -> {
            try {
                if (root == null) throw new IOException(t("应用目录不可用", "App directory unavailable"));
                File game = new File(root, "game");
                if (!game.isDirectory() && !game.mkdirs()) throw new IOException(t("无法创建 game 目录", "Cannot create game dir"));
                if (!new File(game, "EvilWithin.exe").isFile()) {
                    show(t("等待导入 GOG 游戏文件", "Waiting for GOG Game Files"),
                         t("请返回启动器点「导入游戏」，选择含 EvilWithin.exe、base 和 virtualtextures 的目录。",
                           "Use Import Folder in the launcher or place EvilWithin.exe in the directory below."),
                         game.getAbsolutePath(), false);
                    return;
                }
                String folder = saveFolder();
                File saves = new File(getFilesDir().getCanonicalFile(), folder);
                if (!saves.getCanonicalFile().equals(saves)) throw new IOException("Unexpected save root");
                Log.i(TAG, "SAVE_ROOT " + folder);
                if (mode == 0) runOnUiThread(() -> {
                    if (isFinishing() || isDestroyed()) return;
                    panel.setVisibility(View.GONE);
                    syncHud();
                    surface.postDelayed(() -> {
                        pad.ready();
                        if (loaded && running) {
                            Probe.setConfig(targetFps, aspectOrig ? 1 : 0);
                            Probe.setFrameGen(fgTarget);
                        }
                    }, 500);
                });
                String result = Probe.run(root, saves, null, hz, mode, true,
                        () -> { if (mode == 0) migrateUserProfileSubtitles(saves, folder); });
                Log.i(TAG, "ACTIVITY_RESULT " + result);
                if (result.matches("(?s).* presents=[1-9][0-9]* .*")) snapshot(root);
                boolean ok = result.contains(" status=0 ");
                String title = mode == 1 ? (ok ? t("独立绘制通过", "Probe Passed") : t("独立绘制已停止", "Probe Stopped")) :
                               (ok ? t("游戏已退出", "Game Exited") : result.contains("Couldn't open vmtr page file")
                                   ? t("缺少虚拟纹理文件", "Missing Virtual Texture Files")
                                   : t("运行已停止", "Session Stopped"));
                String path = t("日志  ", "Log  ") + root + "/entry-" + android.os.Process.myPid() + "-" + mode + ".txt";
                show(title, result, path, ok);
            } catch (Throwable failure) {
                Log.e(TAG, "ACTIVITY_ERROR", failure);
                show(t("启动检查失败", "Startup Check Failed"), failure.toString(),
                     t("请核对文件版本与设备日志。", "Check game files and device log."), false);
            }
        }, "TEW1-Diagnostic", 16L << 20).start();
    }

    private void show(String title, String result, String path, boolean ok) {
        runOnUiThread(() -> {
            setDrawerOpen(false);
            if (editingHud) finishHudEdit(false);
            releaseInputs();
            if (running && loaded) Probe.detachSurface();
            running = false;
            syncHud();
            surface.setKeepScreenOn(false);
            if (!result.matches("(?s).* presents=[1-9][0-9]* .*"))
                panel.setVisibility(View.VISIBLE);
            heading.setText(title);
            heading.setTextColor(ok ? AMBER : CRIMSON_BRIGHT);
            detail.setVisibility(View.VISIBLE);
            detail.setText(result);
            location.setText(path);
            location.setVisibility(path == null || path.isEmpty() ? View.GONE : View.VISIBLE);
        });
    }
    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        Log.i(TAG, "SURFACE_DESTROYED");
        setDrawerOpen(false);
        if (editingHud) finishHudEdit(false);
        releaseInputs();
        if (Probe.pointerTarget == surface) Probe.pointerTarget = null;
        surface.setKeepScreenOn(false);
        if (running && loaded) Probe.detachSurface();
        syncHud();
    }
}
