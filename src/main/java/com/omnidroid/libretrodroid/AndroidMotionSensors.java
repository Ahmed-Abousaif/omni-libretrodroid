package com.omnidroid.libretrodroid;

import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.Display;
import android.view.Surface;
import android.view.View;

import androidx.lifecycle.DefaultLifecycleObserver;
import androidx.lifecycle.Lifecycle;
import androidx.lifecycle.LifecycleOwner;

final class AndroidMotionSensors implements DefaultLifecycleObserver, SensorEventListener {
    private static AndroidMotionSensors current;
    private static int stickMode = LibretroDroid.MOTION_STICK_AUTO;

    private final View view;
    private final Lifecycle lifecycle;
    private final SensorManager manager;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Channel accelerometer;
    private final Channel gyroscope;
    private boolean resumed;
    // Accelerometer reading (screen axes) treated as "flat" after recenter(); null = true flat.
    private float[] center;
    private int centerRotation;

    private AndroidMotionSensors(View view, Lifecycle lifecycle, SensorManager manager) {
        this.view = view;
        this.lifecycle = lifecycle;
        this.manager = manager;
        accelerometer = new Channel(manager.getDefaultSensor(Sensor.TYPE_ACCELEROMETER));
        gyroscope = new Channel(manager.getDefaultSensor(Sensor.TYPE_GYROSCOPE));
    }

    // Binding and teardown are driven by the game view's main-thread lifecycle.
    static void bind(View view, Lifecycle lifecycle) {
        if (current != null) current.close();
        if (lifecycle.getCurrentState() == Lifecycle.State.DESTROYED) return;

        SensorManager manager = view.getContext().getSystemService(SensorManager.class);
        if (manager == null) return;

        AndroidMotionSensors sensors = new AndroidMotionSensors(view, lifecycle, manager);
        LibretroDroid.setMotionSensorProvider(sensors);
        current = sensors;
        lifecycle.addObserver(sensors);
        sensors.applyStickMode();
    }

    static void setStickMode(int mode) {
        stickMode = mode;
        if (current != null) current.applyStickMode();
    }

    static boolean isStickActive() {
        return current != null && current.usesStick();
    }

    static boolean recenterCurrent() {
        return current != null && current.recenter();
    }

    private boolean usesStick() {
        return stickMode == LibretroDroid.MOTION_STICK_ALWAYS
                || (stickMode == LibretroDroid.MOTION_STICK_AUTO && accelerometer.sensor == null);
    }

    private void applyStickMode() {
        LibretroDroid.setMotionStickFallback(current == this && usesStick());
    }

    /** Treats the current device pose as level, so games can be played while holding it at an angle. */
    synchronized boolean recenter() {
        if (accelerometer.registeredPeriod == 0) return false;
        float[] raw = accelerometer.raw;
        center = new float[] {raw[0], raw[1], raw[2]};
        centerRotation = currentRotation();
        updateValues(accelerometer);
        return true;
    }

    private int currentRotation() {
        Display display = view.getDisplay();
        return display != null ? display.getRotation() : Surface.ROTATION_0;
    }

    @Override
    public synchronized void onResume(LifecycleOwner owner) {
        resumed = true;
        updateRegistration(accelerometer);
        updateRegistration(gyroscope);
    }

    @Override
    public synchronized void onPause(LifecycleOwner owner) {
        resumed = false;
        updateRegistration(accelerometer);
        updateRegistration(gyroscope);
    }

    @Override
    public void onDestroy(LifecycleOwner owner) {
        close();
    }

    private void close() {
        lifecycle.removeObserver(this);
        if (current == this) {
            LibretroDroid.setMotionSensorProvider(null);
            LibretroDroid.setMotionStickFallback(false);
            current = null;
        }
        synchronized (this) {
            resumed = false;
            updateRegistration(accelerometer);
            updateRegistration(gyroscope);
        }
    }

    // Called by Libretro through JNI, potentially from the emulation thread.
    synchronized boolean setSensorState(boolean gyro, boolean enabled, int rate) {
        Channel channel = gyro ? gyroscope : accelerometer;
        if (channel.sensor == null) return false;

        int frequency = rate > 0 ? rate : 60;
        channel.requestedPeriod = enabled ? Math.max(1, 1_000_000 / frequency) : 0;
        if (updateRegistration(channel)) return true;

        channel.requestedPeriod = 0;
        return false;
    }

    synchronized float getSensorInput(boolean gyro, int axis) {
        Channel channel = gyro ? gyroscope : accelerometer;
        return channel.values[axis];
    }

    private boolean updateRegistration(Channel channel) {
        int period = resumed ? channel.requestedPeriod : 0;
        if (period == channel.registeredPeriod) return true;

        if (channel.registeredPeriod != 0) {
            manager.unregisterListener(this, channel.sensor);
            channel.registeredPeriod = 0;
            channel.values[0] = channel.values[1] = channel.values[2] = 0f;
            channel.raw[0] = channel.raw[1] = channel.raw[2] = 0f;
        }
        if (period == 0) return true;

        channel.startedAt = SystemClock.elapsedRealtimeNanos();
        try {
            if (manager.registerListener(this, channel.sensor, period, handler)) {
                channel.registeredPeriod = period;
                return true;
            }
        } catch (RuntimeException e) {
            Log.w("LibretroDroid", "Could not register a motion sensor", e);
        }
        return false;
    }

    @Override
    public synchronized void onSensorChanged(SensorEvent event) {
        boolean gyro = event.sensor.getType() == Sensor.TYPE_GYROSCOPE;
        Channel channel = gyro ? gyroscope : accelerometer;
        if (channel.registeredPeriod == 0 || event.timestamp < channel.startedAt) return;

        int rotation = currentRotation();
        float unit = gyro ? 1f : SensorManager.STANDARD_GRAVITY;
        float x = event.values[0] / unit;
        float y = event.values[1] / unit;
        float[] raw = channel.raw;
        // Express device-fixed readings in screen coordinates (right, up, out of screen).
        switch (rotation) {
            case Surface.ROTATION_90:
                raw[0] = -y;
                raw[1] = x;
                break;
            case Surface.ROTATION_180:
                raw[0] = -x;
                raw[1] = -y;
                break;
            case Surface.ROTATION_270:
                raw[0] = y;
                raw[1] = -x;
                break;
            default:
                raw[0] = x;
                raw[1] = y;
                break;
        }
        raw[2] = event.values[2] / unit;
        // A center taken in another orientation no longer matches the screen axes.
        if (!gyro && center != null && rotation != centerRotation) center = null;
        updateValues(channel);
    }

    private void updateValues(Channel channel) {
        float[] raw = channel.raw;
        float[] out = channel.values;
        if (channel != accelerometer || center == null) {
            out[0] = raw[0];
            out[1] = raw[1];
            out[2] = raw[2];
            return;
        }
        // Rotate the reading by the rotation that takes the center pose to flat (0, 0, 1).
        float[] c = normalized(center);
        float cx = c[0], cy = c[1], cz = c[2];
        // Rodrigues rotation about axis k = c x z, by the angle between c and z.
        float kx = cy, ky = -cx; // (c x (0,0,1)) without normalising; |k| = sin(angle)
        float sin = (float) Math.sqrt(kx * kx + ky * ky);
        if (sin < 1e-6f) {
            if (cz >= 0f) {
                out[0] = raw[0];
                out[1] = raw[1];
                out[2] = raw[2];
            } else {
                out[0] = raw[0];
                out[1] = -raw[1];
                out[2] = -raw[2];
            }
            return;
        }
        kx /= sin;
        ky /= sin;
        float cos = cz;
        float vx = raw[0], vy = raw[1], vz = raw[2];
        float dot = kx * vx + ky * vy; // k has no z component
        // k x v
        float crx = ky * vz;
        float cry = -kx * vz;
        float crz = kx * vy - ky * vx;
        out[0] = vx * cos + crx * sin + kx * dot * (1f - cos);
        out[1] = vy * cos + cry * sin + ky * dot * (1f - cos);
        out[2] = vz * cos + crz * sin;
    }

    private static float[] normalized(float[] v) {
        float length = (float) Math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (length < 1e-6f) return new float[] {0f, 0f, 1f};
        return new float[] {v[0] / length, v[1] / length, v[2] / length};
    }

    @Override
    public void onAccuracyChanged(Sensor sensor, int accuracy) {}

    private static final class Channel {
        final Sensor sensor;
        final float[] values = new float[3];
        final float[] raw = new float[3];
        int requestedPeriod;
        int registeredPeriod;
        long startedAt;

        Channel(Sensor sensor) {
            this.sensor = sensor;
        }
    }
}
