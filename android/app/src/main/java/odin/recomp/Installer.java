package odin.recomp;

import android.app.Activity;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.ParcelFileDescriptor;

import java.io.File;
import java.io.IOException;

/** Copies the game and its extra pack out of the player's own files. The checks and the copying are the port's (android_installer.cpp). */
final class Installer {
    /** Called on the copying thread. Returns whether to go on. */
    interface Progress { boolean at(long done, long total); }

    interface Outcome { void is(int code); }

    // The codes of android_installer.cpp.
    static final int OK = 0, CANCELLED = 1, WRONG_FILE = 2, WRONG_VERSION = 3, DAMAGED = 4, NO_SPACE = 5, FAILED = 6;
    private static final String SHADERS = "user_data/native_shaders.bin";
    private static final String FOUR_PLAY =
            "user_data/0000000000000000/4D5307DC/00000002/E4DDBC100F97B6954B84E82ED807E79B5A4314C0";

    private static native int nativeInstallGame(String source, String gameDir, Progress progress);
    private static native int nativeBuildShaders(String gameDir, String output, Progress progress);
    private static native int nativeInstallPack(String source, String userDir, Progress progress);
    private static native int nativeRemovePack(String userDir, String gameDir);

    private Installer() {}

    static boolean packInstalled(Activity activity) { return new File(root(activity), FOUR_PLAY).isDirectory(); }

    /** Whether the graphics are ready for this version of the app: an update may convert them differently. */
    static boolean shadersReady(Activity activity) {
        try {
            return new File(path(activity, SHADERS)).lastModified()
                    > activity.getPackageManager().getPackageInfo(activity.getPackageName(), 0).lastUpdateTime;
        } catch (PackageManager.NameNotFoundException impossible) {
            return false;
        }
    }

    static void buildShaders(Activity activity, Progress progress, Outcome outcome) {
        run(activity, outcome, () -> nativeBuildShaders(path(activity, "game"), path(activity, SHADERS), progress));
    }

    /** Makes the game's library for this device (see GameBuilder). */
    static void buildGame(Activity activity, Progress progress, Outcome outcome) {
        run(activity, outcome, () -> {
            try {
                new GameBuilder(activity, progress).build(new File(path(activity, "game")));
                return OK;
            } catch (GameBuilder.Cancelled stopped) {
                return CANCELLED;
            } catch (GameBuilder.NoSpace error) {
                return NO_SPACE;
            } catch (GameBuilder.OtherEdition error) {
                return WRONG_VERSION;
            } catch (Exception error) {
                android.util.Log.e("Installer", "Cannot build the game", error);
                return FAILED;
            }
        });
    }

    static void install(Activity activity, Uri from, boolean pack, Progress progress, Outcome outcome) {
        run(activity, outcome, () -> {
            try (ParcelFileDescriptor file = activity.getContentResolver().openFileDescriptor(from, "r")) {
                if (file == null) return FAILED;
                String source = "/proc/self/fd/" + file.getFd();
                return pack ? nativeInstallPack(source, path(activity, "user_data"), progress)
                        : nativeInstallGame(source, path(activity, "game"), progress);
            } catch (IOException | SecurityException error) {
                android.util.Log.w("Installer", "Cannot open the chosen file", error);
                return FAILED;
            }
        });
    }

    static void removePack(Activity activity, Outcome outcome) {
        run(activity, outcome, () -> nativeRemovePack(path(activity, "user_data"), path(activity, "game")));
    }

    private static void run(Activity activity, Outcome outcome, java.util.function.IntSupplier work) {
        new Thread(() -> {
            System.loadLibrary("installer");
            int code = work.getAsInt();
            activity.runOnUiThread(() -> outcome.is(code));
        }, "Installer").start();
    }

    private static File root(Activity activity) { return activity.getExternalFilesDir(null); }
    static String shaders(Activity activity) { return path(activity, SHADERS); }
    private static String path(Activity activity, String name) { return new File(root(activity), name).getPath(); }
}
