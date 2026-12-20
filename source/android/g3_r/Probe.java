package com.tew1.recomp.tew1;

import android.view.Surface;
import android.view.View;
import android.view.PointerIcon;
import android.graphics.PixelFormat;
import android.media.Image;
import android.media.ImageReader;
import android.hardware.HardwareBuffer;
import java.nio.ByteBuffer;
import java.io.DataInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.security.MessageDigest;

public final class Probe {
    static volatile View pointerTarget;
    static volatile int frameLimit;

    private static boolean setPointer(int type) {
        final View v = pointerTarget;
        if (v == null) return false;
        return v.post(() -> {
            if (pointerTarget == v)
                v.setPointerIcon(PointerIcon.getSystemIcon(v.getContext(), type));
        });
    }
    static final String SHA = "727d19780cc40071575d42829c3ab5d96bc61fe7be90cadd635f0168ded077bb";
    static final int SIZE = 38104064;
    static native void retire();
    static native void setPaused(boolean paused);
    static native void detachSurface();
    static native void attachSurface(Surface surface, float hz);
    // TewUiMode in runtime/win64/input.c. Never read guest pointers from Java.
    static final int UI_UNKNOWN = 0, UI_OPENING_WAIT = 1, UI_OPENING_READY = 2,
            UI_TITLE_PRESS_START = 3, UI_POINTER_MENU = 4, UI_POINTER_DIALOG = 5,
            UI_SKIPPABLE_CUTSCENE = 6, UI_GAMEPLAY = 7, UI_INTRO_MOVIE = 8;
    static final int UI_MODE_MASK = 0xFF, UI_FLAG_HAS_WEAPON = 0x100;
    static native int inputContext();
    static native void setConfig(int targetFps, int aspectMode);
    static native void setFrameGen(int targetFps);
    static native long presentCounts();
    static native void menuTap(float u, float v);
    static native void cancelMenuTap();
    static native void key(int vk, boolean down);
    static native void pad(boolean connected, int buttons, int left, int right);
    static native void capture(boolean finish);
    static native void plainYield(boolean plain);
    static native void motion(int dx, int dy);
    static native String nativeRun(byte[] bytes, String digest, String game, String saves,
                                   String trace, Surface surface, float hz, int mode, boolean hasView, int limit);

    static String run(File dir, File saves, Surface surface, float hz, int mode) throws Exception {
        return run(dir, saves, surface, hz, mode, false, null);
    }

    private static final java.util.concurrent.atomic.AtomicBoolean active =
            new java.util.concurrent.atomic.AtomicBoolean();

    static String run(File dir, File saves, Surface surface, float hz, int mode, boolean activity, Runnable beforeLaunch) throws Exception {
        // Reserve the session before touching the save directory or invoking
        // the migration callback. The native Busy check alone is too late.
        if (!active.compareAndSet(false, true)) return "Busy";
        try {
            return runExclusive(dir, saves, surface, hz, mode, activity, beforeLaunch);
        } finally {
            active.set(false);
        }
    }
    private static String runExclusive(File dir, File saves, Surface surface, float hz, int mode, boolean activity, Runnable beforeLaunch) throws Exception {
        File game = new File(dir, "game");
        File input = new File(game, "EvilWithin.exe");
        if (!input.isFile() || input.length() != SIZE)
            throw new IOException("Missing or wrong-size game/EvilWithin.exe");
        if (!saves.isDirectory() && !saves.mkdirs()) throw new IOException("Private directory unavailable");
        byte[] bytes = new byte[SIZE];
        try (DataInputStream stream = new DataInputStream(new FileInputStream(input))) {
            stream.readFully(bytes);
            if (stream.read() != -1) throw new IOException("Input changed during read");
        }
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        StringBuilder hex = new StringBuilder();
        for (byte b : md.digest(bytes)) hex.append(Integer.toHexString((b & 255) | 256).substring(1));
        if (!SHA.contentEquals(hex)) throw new SecurityException("Wrong GOG SHA-256 " + hex);
        if (beforeLaunch != null) beforeLaunch.run();
        // Pass exactly the immutable snapshot hashed above. Native code never
        // reloads the image from the external directory after verification.
        File trace = new File(dir, "entry-" + android.os.Process.myPid() + "-" + mode + ".txt");
        return nativeRun(bytes, hex.toString(), game.getAbsolutePath(), saves.getAbsolutePath(),
                         trace.getAbsolutePath(), surface, hz, mode, activity, frameLimit);
    }

    // app_process64 diagnostic, explicitly separate from Activity evidence.
    public static void main(String[] args) throws Exception {
        File root = new File(args[0]);
        System.load(new File(root, "libtew1_game.so").getAbsolutePath());
        int mode = Integer.parseInt(args[1]);
        if (args.length == 2) {
            System.out.println(run(root, new File(root, "saves"), null, 0f, mode));
            return;
        }
        // A real Android BufferQueue, isolated from the foreground display.
        // A reader supports checking the image presented by Vulkan in addition
        // to the D3D staging texture. This is not an installed Activity.
        // The guest discards display modes below 480 lines. Leave the
        // independent BCn fixture at its original WARP reference resolution.
        int w = mode == 0 ? 1280 : 640, h = mode == 0 ? 720 : 360;
        try (ImageReader reader = ImageReader.newInstance(w, h, PixelFormat.RGBA_8888, 4,
                       HardwareBuffer.USAGE_GPU_COLOR_OUTPUT | HardwareBuffer.USAGE_CPU_READ_OFTEN)) {
            System.out.println("SHELL_SURFACE ImageReader " + w + "x" + h);
            System.out.println(run(root, new File(root, "saves"), reader.getSurface(), 60f, mode));
            if (mode == 1) readPresent(reader);
        }
    }

    private static void readPresent(ImageReader reader) throws Exception {
        for (int attempt = 0; attempt < 100; ++attempt) {
            try (Image frame = reader.acquireLatestImage()) {
                if (frame == null) { Thread.sleep(10); continue; }
                Image.Plane plane = frame.getPlanes()[0];
                ByteBuffer rgba = plane.getBuffer();
                int width = frame.getWidth(), height = frame.getHeight();
                if (width != 640 || height != 360 || plane.getPixelStride() != 4)
                    throw new IOException("Unexpected presentation format");
                int bad = 0;
                for (int y=0; y<height; ++y) for (int x=0; x<width; ++x) {
                    int center = x < 320 ? 160 : 480;
                    boolean inside = y >= 45 && y < 315 && 9*Math.abs(2*x+1-2*center) < 4*(2*y+1-90);
                    int expected = inside ? (x < 320 ? 0x00ff00 : 0xff00ff) : 0x0c1840;
                    int i = y * plane.getRowStride() + 4*x;
                    int rgb = ((rgba.get(i)&255)<<16) | ((rgba.get(i+1)&255)<<8) | (rgba.get(i+2)&255);
                    if (rgb != expected) ++bad;
                }
                System.out.println("SHELL_PRESENT pixels=" + (width*height) + " rgb_mismatches=" + bad);
                return;
            }
        }
        throw new IOException("No image presented to BufferQueue");
    }
    private Probe() {}
}
