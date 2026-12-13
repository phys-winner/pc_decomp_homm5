package org.homm5.port;

import android.app.Activity;
import android.app.GameManager;
import android.app.GameState;
import android.os.Build;

/** Firmware hints only: never changes player presets, render scale, or FPS limits. */
final class FirmwareGameState {
    static final int CONTENT = 1, GAMEPLAY = 2, UNINTERRUPTIBLE = 3;
    private int last = -1;

    void update(Activity activity, boolean loading, int mode) {
        if (Build.VERSION.SDK_INT < 33) return;
        int state = (loading ? 8 : 0) | mode;
        if (state == last) return;
        try {
            if (Api33.send(activity, loading, mode)) last = state;
        } catch (RuntimeException | LinkageError error) {
            // Optional platform/OEM service: keep the game running without a hint.
            android.util.Log.w("HeroesV", "GameState unavailable: " + error.getClass().getSimpleName());
            last = state;
        }
    }

    /** Keep API 33 class resolution off the Android 8-12 execution path. */
    private static final class Api33 {
        static boolean send(Activity activity, boolean loading, int mode) {
            GameManager manager = activity.getSystemService(GameManager.class);
            if (manager == null) return false;
            int platformMode = mode == CONTENT ? GameState.MODE_CONTENT
                : mode == UNINTERRUPTIBLE ? GameState.MODE_GAMEPLAY_UNINTERRUPTIBLE
                : GameState.MODE_GAMEPLAY_INTERRUPTIBLE;
            manager.setGameState(new GameState(loading, platformMode));
            return true;
        }
    }
}
