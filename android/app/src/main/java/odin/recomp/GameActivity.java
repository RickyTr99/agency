package odin.recomp;

import android.content.Context;
import android.os.Bundle;
import android.system.ErrnoException;
import android.system.Os;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.widget.FrameLayout;
import android.widget.TextView;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.UncheckedIOException;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;

/** Runs a recompiled game. The program folder (settings, saves, logs and the game's files) is the app's external folder. */
public final class GameActivity extends SDLActivity implements QuickMenu.Host {
    private static native boolean nativeGameRunning();
    private static native void nativeSetPaused(boolean paused);
    private static native String nativeSetting(String key);
    private static native void nativeSetSetting(String key, String value);
    private static native void nativeQuitGame();

    private static final int HINT_POLL_MS = 1000, HINT_MS = 6000;

    private QuickMenu menu;
    private boolean leftStickHeld, rightStickHeld;

    @Override protected String[] getLibraries() {
        return new String[] {"SDL3"};
    }

    /** The game's library is not in the APK: GameBuilder made it on this device. */
    @Override public void loadLibraries() {
        super.loadLibraries();
        System.load(getMainSharedObject());
    }

    @Override protected String getMainSharedObject() { return GameBuilder.library(this).getPath(); }

    @Override protected String[] getArguments() {
        return new String[] {"--gpu.xenos.native_shaders=" + Installer.shaders(this)};
    }

    static boolean installed(Context context) {
        File root = context.getExternalFilesDir(null);
        return new File(root, "game/Default.xex").exists() || new File(root, "game/default.xex").exists();
    }

    @Override protected void onCreate(Bundle state) {
        File root = getExternalFilesDir(null);
        try {
            unpack("", root);
            // Read by the engine before anything else (rex::platform::GetExecutablePath).
            Os.setenv("REX_ANDROID_DATA_DIR", root.getPath(), true);
            Os.setenv("HOME", getFilesDir().getPath(), true);
            Os.setenv("TMPDIR", getCacheDir().getPath(), true);
        } catch (IOException error) {
            throw new UncheckedIOException(error);
        } catch (ErrnoException error) {
            throw new IllegalStateException(error);
        }
        super.onCreate(state);
        hideSystemBars();
        if (mBrokenLibraries) return;
        menu = new QuickMenu(this, this);
        addContentView(menu, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        menu.postDelayed(this::showMenuHint, HINT_POLL_MS);
    }

    /** Nothing on screen says that the quick menu exists, so the game starts with a note about it. */
    private void showMenuHint() {
        if (isFinishing() || isDestroyed()) return;
        if (!nativeGameRunning()) {
            menu.postDelayed(this::showMenuHint, HINT_POLL_MS);
            return;
        }
        float dp = getResources().getDisplayMetrics().density;
        TextView hint = new TextView(this);
        hint.setText(R.string.menu_hint);
        hint.setTextColor(Panel.TEXT);
        hint.setTextSize(16);
        hint.setBackground(Panel.window(dp));
        hint.setPadding(Math.round(20 * dp), Math.round(9 * dp), Math.round(20 * dp), Math.round(9 * dp));
        FrameLayout.LayoutParams place = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        place.topMargin = Math.round((MainActivity.TOP + 8) * dp);
        addContentView(hint, place);
        hint.setAlpha(0f);
        hint.animate().alpha(1f).setDuration(250).withEndAction(() -> hint.animate().alpha(0f).setStartDelay(HINT_MS)
                .setDuration(250).withEndAction(() -> ((ViewGroup) hint.getParent()).removeView(hint)));
    }

    // ---- quick menu: Back or L3 + R3 while playing ----
    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        if (menu == null) return super.dispatchKeyEvent(event);
        int code = event.getKeyCode();
        boolean down = event.getAction() == KeyEvent.ACTION_DOWN, press = down && event.getRepeatCount() == 0;
        if (code == KeyEvent.KEYCODE_BACK && nativeGameRunning()) {
            // Android also reports the right mouse button and an unhandled B as Back.
            if (event.isFromSource(InputDevice.SOURCE_MOUSE)) return super.dispatchKeyEvent(event);
            if (press && (event.getFlags() & KeyEvent.FLAG_FALLBACK) == 0) {
                if (menu.isOpen()) menu.back();
                else menu.open(event.isFromSource(InputDevice.SOURCE_GAMEPAD));
            }
            return true;
        }
        if (code == KeyEvent.KEYCODE_BUTTON_THUMBL) leftStickHeld = down;
        if (code == KeyEvent.KEYCODE_BUTTON_THUMBR) rightStickHeld = down;
        if (menu.isOpen()) return menu.handleKey(event) || super.dispatchKeyEvent(event);
        if (press && leftStickHeld && rightStickHeld && nativeGameRunning()) {
            menu.open(true);
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
        return menu != null && menu.isOpen() && menu.handleMotion(event) || super.dispatchGenericMotionEvent(event);
    }

    @Override public String setting(String key) { return nativeSetting(key); }
    @Override public void setSetting(String key, String value) {
        nativeSetSetting(key, value);
        new PlayerSettings(this).set(key, value);
    }
    @Override public void menuOpened() { nativeSetPaused(true); }
    @Override public void menuClosed() { nativeSetPaused(false); }
    @Override public void quitGame() { nativeQuitGame(); }

    /** Copies the program's own files (APK assets under program/) next to the player's; theirs are never in the APK. */
    private void unpack(String path, File target) throws IOException {
        String asset = path.isEmpty() ? "program" : "program/" + path;
        String[] children = getAssets().list(asset);
        if (children == null || children.length == 0) {
            try (InputStream in = getAssets().open(asset)) {
                Files.copy(in, target.toPath(), StandardCopyOption.REPLACE_EXISTING);
            }
            return;
        }
        Files.createDirectories(target.toPath());
        for (String child : children) unpack(path.isEmpty() ? child : path + "/" + child, new File(target, child));
    }

    private void hideSystemBars() {
        getWindow().setDecorFitsSystemWindows(false);
        WindowInsetsController bars = getWindow().getInsetsController();
        if (bars == null) return;
        bars.hide(WindowInsets.Type.systemBars());
        bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
    }

    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (focused) hideSystemBars();
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        // The runtime keeps process-wide state: the next launch needs a new process.
        android.os.Process.killProcess(android.os.Process.myPid());
    }
}
