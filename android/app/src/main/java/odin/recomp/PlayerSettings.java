package odin.recomp;

import android.content.Context;

import java.io.File;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;

/** The player's settings file (user_data/settings.toml), one "key = value" per line. Lines it does not know stay. */
final class PlayerSettings {
    private final File file;

    PlayerSettings(Context context) {
        file = new File(context.getExternalFilesDir(null), "user_data/settings.toml");
    }

    /** The value as written, quotes included, or {@code shipped} when the player never chose one. */
    String get(String key, String shipped) {
        for (String line : lines()) if (isLineOf(line, key)) return line.substring(line.indexOf('=') + 1).trim();
        return shipped;
    }

    void set(String key, String value) {
        List<String> lines = lines();
        lines.removeIf(line -> isLineOf(line, key));
        lines.add(key + " = " + value);
        write(lines);
    }

    private static boolean isLineOf(String line, String key) {
        return line.startsWith(key) && line.substring(key.length()).trim().startsWith("=");
    }

    private List<String> lines() {
        try {
            return file.exists() ? new ArrayList<>(Files.readAllLines(file.toPath())) : new ArrayList<>();
        } catch (IOException error) {
            throw new UncheckedIOException(error);
        }
    }

    private void write(List<String> lines) {
        File next = new File(file.getPath() + ".new");
        try {
            Files.createDirectories(file.getParentFile().toPath());
            Files.write(next.toPath(), lines);
            Files.move(next.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING);
        } catch (IOException error) {
            throw new UncheckedIOException(error);
        }
    }
}
