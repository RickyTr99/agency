package odin.recomp;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/** The achievements as the game last wrote them to user_data/achievements (ExportAchievements in the port). */
final class Achievements {
    static final class Entry {
        final String name, text;
        final int points;
        final boolean unlocked, secret;
        private final File icon;

        private Entry(File folder, String[] fields, Set<String> done) {
            unlocked = done.contains(fields[0]);
            icon = new File(folder, fields[1] + ".png");
            points = Integer.parseInt(fields[2]);
            name = fields[3];
            secret = !unlocked && fields[5].isEmpty();
            text = fields[unlocked ? 4 : 5];
        }

        Bitmap picture() { return BitmapFactory.decodeFile(icon.getPath()); }
    }

    private Achievements() {}

    /** Empty until the game has run once. */
    static List<Entry> load(Context context) {
        File folder = new File(context.getExternalFilesDir(null), "user_data/achievements");
        List<Entry> entries = new ArrayList<>();
        File list = new File(folder, "list.tsv"), state = new File(folder, "4D5307DC.toml");
        if (!list.isFile()) return entries;
        try {
            Set<String> done = new HashSet<>();
            if (state.isFile()) {
                for (String line : Files.readAllLines(state.toPath())) {
                    if (line.startsWith("[unlocked.")) done.add(line.substring(10, line.indexOf(']')));
                }
            }
            for (String line : Files.readAllLines(list.toPath())) {
                String[] fields = line.split("\t", -1);
                if (fields.length == 6) entries.add(new Entry(folder, fields, done));
            }
        } catch (IOException | RuntimeException error) {
            android.util.Log.w("Achievements", "Cannot read the list", error);
        }
        return entries;
    }
}
