// The game's activity: NativeActivity (src/main_android.cpp runs the game) with the screen to itself, and the intent's
// extras for the C++ to read (option).
package com.kaddington.midvrecomp;

import android.app.NativeActivity;
import android.content.Intent;
import android.os.Bundle;
import android.util.Log;
import android.view.View;
import android.view.WindowManager;

public class MidvActivity extends NativeActivity {
    private WheelMotor motor;
    private volatile boolean rumble;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        motor = new WheelMotor(this);
        motor.minIntervalMs = 100;      // (at the usual 300 a jolt that grows is often over before its full strength is sent)
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON | WindowManager.LayoutParams.FLAG_FULLSCREEN);
        hideSystemBars();
    }

    /** Started again while it runs (the launcher's icon): the new intent's settings count (main_android.cpp, LaunchSettings) */
    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
    }

    @Override
    public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (focused)
            hideSystemBars();
    }

    private void hideSystemBars() {
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE
            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
    }

    /** The cabinet's wheel motor is this game's only while it is in front (the extra rumble=off, or 0: not at all; how strong: input/wheel_shake.h) */
    @Override
    protected void onResume() {
        super.onResume();
        String wanted = option("rumble");
        rumble = !"off".equals(wanted) && !"0".equals(wanted) && motor.open();
        Log.i("MidvActivity", "wheel feedback " + (rumble ? "on" : "off") + ", asked for " + wanted);
    }

    @Override
    protected void onPause() {
        rumble = false;
        motor.close();
        super.onPause();
    }

    /** 0 to 1, once a frame from the game (input/wheel_relay_android.h) */
    public void shake(float strength) {
        if (rumble)
            motor.setForce(strength);
    }

    /** An extra of the intent that started the game, as a string (main_android.cpp's intent_option), or null */
    public String option(String name) {
        Object value = getIntent() != null && getIntent().getExtras() != null ? getIntent().getExtras().get(name) : null;
        return value != null ? value.toString() : null;
    }
}
