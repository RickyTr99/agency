package odin.recomp;

import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.Shader;
import android.graphics.drawable.Drawable;

/** The shape of the game's menus: a blue plate with one corner cut off, a thin light edge and, on windows, scan lines. */
final class Panel extends Drawable {
    static final int TEXT = 0xffffffff, QUIET = 0xffaebbe6, BLUE = 0xff3d7be6, LIGHT = 0xff9fc4ff, NIGHT = 0xff050922;
    static final int LEAVE = 0xffff8f86;

    static Panel window(float dp) { return new Panel(dp, 14, 0xf0142064, 0xf00a1140, 0xb39db0ea, true, false); }
    static Panel row(float dp) { return new Panel(dp, 9, 0xff0d1750, 0xff091038, 0x665f7bd0, false, false); }
    static Panel lit(float dp) { return new Panel(dp, 9, 0xff3a72d6, 0xff214a9c, 0x809fc4ff, false, false); }
    static Panel play(float dp) { return new Panel(dp, 14, 0xff3a72d6, 0xff214a9c, 0x809fc4ff, false, false); }

    private final float dp, cut;
    private final int top, bottom, edge;
    private final boolean lines, focused;
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path shape = new Path(), border = new Path(), gap = new Path();
    private int alpha = 255;

    private Panel(float dp, float cut, int top, int bottom, int edge, boolean lines, boolean focused) {
        this.dp = dp;
        this.cut = cut * dp;
        this.top = top;
        this.bottom = bottom;
        this.edge = edge;
        this.lines = lines;
        this.focused = focused;
        stroke.setStyle(Paint.Style.STROKE);
    }

    /** The same plate under the cursor: same outline to the pixel, a white ring that no other state has. */
    Panel focused(boolean chosen) {
        return new Panel(dp, cut / dp, chosen ? 0xff5c98fb : 0xff27459f, chosen ? 0xff2459bf : 0xff1b3279, TEXT, false, true);
    }

    private float edgeWidth() { return (focused ? 3 : 1.2f) * dp; }

    /** The outline moved inwards; the cut side moves as much as the straight ones. */
    private void outline(Path path, Rect b, float in) {
        float corner = Math.max(0, cut - 0.586f * in);
        path.reset();
        path.moveTo(b.left + in + corner, b.top + in);
        path.lineTo(b.right - in, b.top + in);
        path.lineTo(b.right - in, b.bottom - in);
        path.lineTo(b.left + in, b.bottom - in);
        path.lineTo(b.left + in, b.top + in + corner);
        path.close();
    }

    @Override protected void onBoundsChange(Rect b) {
        outline(shape, b, 0);
        outline(border, b, edgeWidth() / 2);
        outline(gap, b, edgeWidth() + 0.75f * dp);
        fill.setShader(new LinearGradient(0, b.top, 0, b.bottom, top, bottom, Shader.TileMode.CLAMP));
    }

    @Override public void draw(Canvas c) {
        if (alpha == 0) return;
        Rect b = getBounds();
        fill.setAlpha(alpha);
        c.drawPath(shape, fill);
        if (lines) {
            c.save();
            c.clipPath(shape);
            stroke.setColor(0xff000000);
            stroke.setAlpha(alpha * 46 / 255);
            stroke.setStrokeWidth(1.5f * dp);
            for (float y = b.top + 3 * dp; y < b.bottom; y += 4 * dp) c.drawLine(b.left, y, b.right, y, stroke);
            c.restore();
        }
        if (focused) {  // a dark line inside the ring, or it would melt into the lighter plates
            stroke.setColor(NIGHT);
            stroke.setStrokeWidth(1.5f * dp);
            c.drawPath(gap, stroke);
        }
        stroke.setColor(edge);
        stroke.setAlpha((edge >>> 24) * alpha / 255);
        stroke.setStrokeWidth(edgeWidth());
        c.drawPath(border, stroke);
    }

    @Override public void setAlpha(int value) {
        alpha = value;
        invalidateSelf();
    }

    @Override public void setColorFilter(ColorFilter filter) { fill.setColorFilter(filter); }
    @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
}
