package com.xalies.ghostgates;

import android.content.res.Resources;
import android.content.res.TypedArray;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.Outline;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.drawable.Drawable;
import android.util.AttributeSet;

import org.xmlpull.v1.XmlPullParser;

/** A panel with the top left and bottom right corners cut off, for drawable files (cutFill, cutLine, cutSize). */
public final class CutDrawable extends Drawable {
    private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path path = new Path();
    private int fill, line;
    private float size, width;

    /** the outline of such a shape, with the corners cut by `cut` */
    static void outline(Path out, float l, float t, float r, float b, float cut) {
        out.rewind();
        out.moveTo(l + cut, t);
        out.lineTo(r, t);
        out.lineTo(r, b - cut);
        out.lineTo(r - cut, b);
        out.lineTo(l, b);
        out.lineTo(l, t + cut);
        out.close();
    }

    @Override public void inflate(Resources res, XmlPullParser parser, AttributeSet attrs, Resources.Theme theme) {
        TypedArray a = theme != null ? theme.obtainStyledAttributes(attrs, R.styleable.CutDrawable, 0, 0) : res.obtainAttributes(attrs, R.styleable.CutDrawable);
        fill = a.getColor(R.styleable.CutDrawable_cutFill, 0);
        line = a.getColor(R.styleable.CutDrawable_cutLine, 0);
        size = a.getDimension(R.styleable.CutDrawable_cutSize, 0);
        width = 1.5f * res.getDisplayMetrics().density;
        a.recycle();
    }

    @Override protected void onBoundsChange(Rect b) {
        float in = line == 0 ? 0 : width / 2;
        outline(path, b.left + in, b.top + in, b.right - in, b.bottom - in, size);
    }

    @Override public void draw(Canvas canvas) {
        p.setStyle(Paint.Style.FILL);
        p.setColor(fill);
        canvas.drawPath(path, p);
        if (line == 0) return;
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(width);
        p.setColor(line);
        canvas.drawPath(path, p);
    }

    @Override public void getOutline(Outline outline) { outline.setConvexPath(path); }
    @Override public void setAlpha(int alpha) { }
    @Override public void setColorFilter(ColorFilter filter) { p.setColorFilter(filter); }
    @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
}
