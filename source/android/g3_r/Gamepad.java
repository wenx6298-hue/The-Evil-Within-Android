package com.tew1.recomp.tew1;

import android.content.Context;
import android.hardware.input.InputManager;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;

// One physical Android controller maps to XInput user 0. Virtual key events
// stay on the keyboard path, including adb shell input keyevent.
final class Gamepad implements InputManager.InputDeviceListener {
    private InputManager manager;
    private int id = -1, buttons, hat, left, right, triggers;
    private boolean loaded;

    boolean connected() { return id >= 0; }
    private Runnable changed;
    void listen(Context context, Runnable onChange) {
        changed = onChange;
        manager = context.getSystemService(InputManager.class);
        manager.registerInputDeviceListener(this, null);
        select();
    }
    void stop() {
        manager.unregisterInputDeviceListener(this);
        id = -1;
        reset();
    }
    void ready() { loaded = true; publish(); }
    void reset() { buttons = hat = left = right = triggers = 0; publish(); }
    private void select() {
        int next = -1;
        for (int candidate : manager.getInputDeviceIds()) {
            InputDevice d = manager.getInputDevice(candidate);
            if (d != null && !d.isVirtual() && d.supportsSource(InputDevice.SOURCE_GAMEPAD)) {
                next = candidate;
                break;
            }
        }
        if (id != next) { id = next; reset(); changed.run(); }
    }
    @Override public void onInputDeviceAdded(int device) { select(); }
    @Override public void onInputDeviceRemoved(int device) { select(); }
    @Override public void onInputDeviceChanged(int device) { select(); }

    private void publish() {
        if (loaded) Probe.pad(id >= 0, buttons | hat | triggers, left, right);
    }
    boolean key(KeyEvent event) {
        if (id < 0 || event.getDeviceId() != id || event.getAction() == KeyEvent.ACTION_MULTIPLE) return false;
        int bit;
        switch (event.getKeyCode()) {
            case KeyEvent.KEYCODE_DPAD_UP: bit = 1; break;
            case KeyEvent.KEYCODE_DPAD_DOWN: bit = 2; break;
            case KeyEvent.KEYCODE_DPAD_LEFT: bit = 4; break;
            case KeyEvent.KEYCODE_DPAD_RIGHT: bit = 8; break;
            case KeyEvent.KEYCODE_BUTTON_START: bit = 16; break;
            case KeyEvent.KEYCODE_BUTTON_SELECT: bit = 32; break;
            case KeyEvent.KEYCODE_BUTTON_THUMBL: bit = 64; break;
            case KeyEvent.KEYCODE_BUTTON_THUMBR: bit = 128; break;
            case KeyEvent.KEYCODE_BUTTON_L1: bit = 256; break;
            case KeyEvent.KEYCODE_BUTTON_R1: bit = 512; break;
            case KeyEvent.KEYCODE_BUTTON_A: bit = 0x1000; break;
            case KeyEvent.KEYCODE_BUTTON_B: bit = 0x2000; break;
            case KeyEvent.KEYCODE_BUTTON_X: bit = 0x4000; break;
            case KeyEvent.KEYCODE_BUTTON_Y: bit = 0x8000; break;
            default: return false;
        }
        if (event.getAction() == KeyEvent.ACTION_DOWN) buttons |= bit;
        else buttons &= ~bit;
        publish();
        return true;
    }
    private static int stick(float x, float y) {
        return (Math.round(Math.max(-1, Math.min(1, x))*32767) & 65535) |
               (Math.round(Math.max(-1, Math.min(1, -y))*32767) << 16);
    }
    private static int trigger(float value) { return Math.round(Math.max(0, Math.min(1, value))*255); }
    boolean motion(MotionEvent e) {
        if (id < 0 || id != e.getDeviceId() || !e.isFromSource(InputDevice.SOURCE_JOYSTICK)) return false;
        left = stick(e.getAxisValue(MotionEvent.AXIS_X), e.getAxisValue(MotionEvent.AXIS_Y));
        right = stick(e.getAxisValue(MotionEvent.AXIS_Z), e.getAxisValue(MotionEvent.AXIS_RZ));
        float x = e.getAxisValue(MotionEvent.AXIS_HAT_X), y = e.getAxisValue(MotionEvent.AXIS_HAT_Y);
        hat = (x < -.5f ? 4 : x > .5f ? 8 : 0) | (y < -.5f ? 1 : y > .5f ? 2 : 0);
        triggers = (trigger(e.getAxisValue(MotionEvent.AXIS_LTRIGGER)) << 16) |
                   (trigger(e.getAxisValue(MotionEvent.AXIS_RTRIGGER)) << 24);
        publish();
        return true;
    }
}
