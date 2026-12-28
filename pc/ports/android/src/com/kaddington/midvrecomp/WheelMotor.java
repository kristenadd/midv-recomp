package com.kaddington.midvrecomp;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.IBinder;
import android.os.Parcel;
import android.os.SystemClock;
import android.util.Log;

/**
 * The cabinet's wheel motor, for any app: copy this one file into a port and change the package.
 *
 *   motor = new WheelMotor(this);      // onCreate
 *   motor.open();                      // onResume
 *   motor.setForce(force);             // every frame, from any thread: -1..1, or
 *   motor.setLevel(level);             // 0 (off) to 4 (strongest)
 *   motor.close();                     // onPause: turns the motor off, then unbinds
 *
 * It asks the cabinet's own service, com.fjtech.ComAssistant, to send A602EF00 to A602EF04,
 * as the stock Ridge Racer app does. The motor has five strengths and no direction. Off the
 * cabinet the service doesn't exist and every call does nothing. See this folder's README.md.
 */
public final class WheelMotor {
    private static final String TAG = "WheelMotor";
    private static final String SERVICE = "com.fjtech.ComAssistant";
    private static final String DESCRIPTOR = "com.fjtech.ComAssistant.ISendCommand";
    private static final int SEND_COMMAND = IBinder.FIRST_CALL_TRANSACTION;   // int sendCommand(String hex)
    public static final int MAX_LEVEL = 4;

    /** Above each of these the level is 1, 2, 3, 4: the stock app's thresholds for two of its three ROM ids. */
    private static final float[] THRESHOLD = {0.25f, 0.42f, 0.5f, 0.7f};
    private static final int TICK_MS = 10;
    /** With no setForce or setLevel for this long the motor goes off, so a stalled game can't leave it running. */
    private static final int WATCHDOG_MS = 500;
    private static final int RESEND_MS = 300;

    private final Context context;
    private HandlerThread thread;
    private Handler handler;
    private IBinder binder;                 // the motor thread's
    private boolean bound;
    private int sent, resends;              // the motor thread's
    private long sentAt;                    // the motor thread's
    private volatile int wanted;
    private volatile long wantedAt;

    /** The shortest time between two changes of level. The stock app uses 300. Off is always sent at once. */
    public volatile int minIntervalMs = 300;
    /** For a test screen: what happened last. */
    public volatile boolean connected;
    public volatile int commands, lastLevel, lastResult = -1;
    public volatile String error;

    public WheelMotor(Context context) { this.context = context.getApplicationContext(); }

    /** @return false when there's no such service: not this cabinet. */
    public synchronized boolean open() {
        if (bound) return true;
        thread = new HandlerThread("wheel motor");
        thread.start();
        handler = new Handler(thread.getLooper());
        Intent i = new Intent(SERVICE + ".E3HWService").setPackage(SERVICE);
        try {
            bound = context.bindService(i, connection, Context.BIND_AUTO_CREATE);
            if (!bound) error = "no wheel motor service";
        } catch (SecurityException e) { error = e.toString(); }
        if (!bound) {
            try { context.unbindService(connection); } catch (IllegalArgumentException ignored) { }
            thread.quitSafely();
            return false;
        }
        handler.post(tick);
        return true;
    }

    /** Turns the motor off and lets go of the service. Waits for the off command, at most half a second. */
    public synchronized void close() {
        if (!bound) return;
        bound = false;
        wanted = 0;
        handler.removeCallbacks(tick);
        handler.post(new Runnable() { @Override public void run() { send(0); binder = null; } });
        thread.quitSafely();
        try { thread.join(500); } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
        context.unbindService(connection);
        connected = false;
    }

    /** -1..1. Only the size counts, as in the stock app: the motor can't be told which way to pull. */
    public void setForce(float force) { setLevel(levelOf(force)); }

    public void setLevel(int level) {
        wanted = Math.max(0, Math.min(MAX_LEVEL, level));
        wantedAt = SystemClock.uptimeMillis();
    }

    public static int levelOf(float force) {
        float f = Math.abs(force);
        int level = 0;
        while (level < THRESHOLD.length && f > THRESHOLD[level]) level++;
        return level;
    }

    private final Runnable tick = new Runnable() {
        @Override public void run() {
            long now = SystemClock.uptimeMillis();
            int level = now - wantedAt > WATCHDOG_MS ? 0 : wanted;
            if (level != sent) {
                if (level == 0 || now - sentAt >= minIntervalMs) { send(level); resends = 0; }
            } else if (resends == 0 && now - sentAt >= RESEND_MS) {
                send(level);      // once more, as the stock app does, in case the first was lost
                resends = 1;
            }
            handler.postDelayed(this, TICK_MS);
        }
    };

    private void send(int level) {
        if (binder == null) return;
        Parcel data = Parcel.obtain(), reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(DESCRIPTOR);
            data.writeString("A602EF0" + level);      // nothing but these five: other A6 commands are not for games
            binder.transact(SEND_COMMAND, data, reply, 0);
            reply.readException();
            lastResult = reply.readInt();             // 2: written to the port. It says nothing about the motor.
            if (level != sent) Log.i(TAG, "level " + level);
            sent = lastLevel = level;
            sentAt = SystemClock.uptimeMillis();
            commands++;
        } catch (Exception e) {
            Log.w(TAG, "send", e);
            error = e.toString();
        } finally { data.recycle(); reply.recycle(); }
    }

    private final ServiceConnection connection = new ServiceConnection() {
        @Override public void onServiceConnected(ComponentName name, final IBinder service) {
            connected = true;
            error = null;
            handler.post(new Runnable() { @Override public void run() { binder = service; sentAt = 0; resends = 0; } });
        }
        @Override public void onServiceDisconnected(ComponentName name) {
            connected = false;      // Android reconnects by itself when the service is back
            handler.post(new Runnable() { @Override public void run() { binder = null; sent = 0; } });
        }
    };
}
