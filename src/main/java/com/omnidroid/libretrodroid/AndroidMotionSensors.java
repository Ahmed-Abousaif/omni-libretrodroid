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

    private final View view;
    private final Lifecycle lifecycle;
    private final SensorManager manager;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Channel accelerometer;
    private final Channel gyroscope;
    private boolean resumed;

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

        Display display = view.getDisplay();
        int rotation = display != null ? display.getRotation() : Surface.ROTATION_0;
        float unit = gyro ? 1f : SensorManager.STANDARD_GRAVITY;
        float x = event.values[0] / unit;
        float y = event.values[1] / unit;
        // Express device-fixed readings in screen coordinates (right, up, out of screen).
        switch (rotation) {
            case Surface.ROTATION_90:
                channel.values[0] = -y;
                channel.values[1] = x;
                break;
            case Surface.ROTATION_180:
                channel.values[0] = -x;
                channel.values[1] = -y;
                break;
            case Surface.ROTATION_270:
                channel.values[0] = y;
                channel.values[1] = -x;
                break;
            default:
                channel.values[0] = x;
                channel.values[1] = y;
                break;
        }
        channel.values[2] = event.values[2] / unit;
    }

    @Override
    public void onAccuracyChanged(Sensor sensor, int accuracy) {}

    private static final class Channel {
        final Sensor sensor;
        final float[] values = new float[3];
        int requestedPeriod;
        int registeredPeriod;
        long startedAt;

        Channel(Sensor sensor) {
            this.sensor = sensor;
        }
    }
}
