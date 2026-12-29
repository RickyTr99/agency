package odin.recomp;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;

/**
 * Pictures of the game's own menus, read from the player's copy of the disc (XUIFrontEnd/Scene.xzp). They are Microsoft's:
 * the APK must never contain them, and every caller has to look right without them.
 */
final class GameArt {
    static final String CITY = "AgencyBuildingRotation.png", LOGO = "xui assets2\\logo.png";
    static final String AGENCY = "xui-assets-3\\Agency-logo.png";
    private static final int MAGIC = 0x5855495A;  // "XUIZ"
    private static final int HEADER = 22, MAX_INDEX = 1 << 20, MAX_PICTURE = 8 << 20;

    private GameArt() {}

    /** Null when the game is not installed or the file is not the one we know. */
    static Bitmap load(Context context, String name) {
        File file = new File(context.getExternalFilesDir(null), "game/XUIFrontEnd/Scene.xzp");
        if (!file.isFile()) return null;
        try (RandomAccessFile in = new RandomAccessFile(file, "r")) {
            // Big endian: magic, version, size, 0, index size, count; then size, offset, name length and UTF-16 name.
            if (in.readInt() != MAGIC) return null;
            in.seek(16);
            int indexSize = in.readInt(), count = in.readUnsignedShort();
            if (indexSize <= 0 || indexSize > MAX_INDEX) return null;
            byte[] bytes = new byte[indexSize];
            in.readFully(bytes);
            ByteBuffer index = ByteBuffer.wrap(bytes);
            for (int i = 0; i < count && index.remaining() >= 9; i++) {
                int size = index.getInt(), offset = index.getInt(), length = 2 * (index.get() & 0xff);
                if (length > index.remaining()) return null;
                String entry = new String(bytes, index.position(), length, StandardCharsets.UTF_16BE);
                index.position(index.position() + length);
                if (!entry.equals(name)) continue;
                if (size <= 0 || size > MAX_PICTURE || offset < 0) return null;
                byte[] picture = new byte[size];
                in.seek((long) HEADER + indexSize + offset);
                in.readFully(picture);
                return BitmapFactory.decodeByteArray(picture, 0, size);
            }
        } catch (IOException error) {
            android.util.Log.w("GameArt", "Cannot read " + name, error);
        }
        return null;
    }
}
