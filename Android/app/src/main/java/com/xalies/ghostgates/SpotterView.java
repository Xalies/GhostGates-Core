package com.xalies.ghostgates;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.DashPathEffect;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.text.TextPaint;
import android.text.TextUtils;
import android.view.View;

import androidx.core.content.res.ResourcesCompat;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * Spotter map: a top-down view (north up) of what ghostgates shows in the goggles, drawn from
 * /data/local/tmp/ghostgates/status.txt (metres from the first GPS fix, never coordinates):
 *   T secs | M mode run laps | I 1 (instruments only) | D n e up hdg speed | G num n e up hdg isNext size | R n e up hdg size active |
 *   V route (another way to fly the gates, an add-on's) | C a b c | A lap... | B best | X score isBest topKmh | L laps lap best last n
 * run: 0 idle, 1 countdown, 2 going, 3 finished. Add-ons' modes have lines of their own, drawn by Addons.MAP.
 */
public class SpotterView extends View {
    private static final class Gate { int num; float n, e, h, hdg, half = 2; boolean next; }
    private static final class Ring { float n, e, h, hdg, half; boolean active; }

    // the goggles' colours, as in res/values/colors.xml: GREEN a standard gate, CYAN target, YELLOW best and countdown,
    // ORANGE accent, NEAR and RED a warning and its worse half, OUTLINE and GLASS a panel's
    static final int GREEN = 0xFF00FF40, CYAN = 0xFF20D0FF, YELLOW = 0xFFFFD020, ORANGE = 0xFFFF7A1A, NEAR = 0xFFFFB020,
            RED = 0xFFFF4040, GRID = 0xFF1B242C, MUTED = 0xFFB0B8C0, BACKGROUND = 0xFF0A0E12, OUTLINE = 0xBFFF7A1A, GLASS = 0xF00C1014;

    private final TextPaint p = new TextPaint(Paint.ANTI_ALIAS_FLAG);
    final DashPathEffect dash = new DashPathEffect(new float[] {14, 10}, 0);
    private volatile String status = "";
    private volatile String note = "Waiting for goggles";

    public SpotterView(Context c) {
        super(c);
        setBackgroundColor(BACKGROUND);
        setContentDescription("Flight map. " + note);
    }

    /** New status text from the goggles (or "" when ghostgates is not running). */
    public void setStatus(String s, String note) {
        String updated = s == null ? "" : s;
        if (status.equals(updated) && this.note.equals(note)) return;
        boolean hasData = !updated.trim().isEmpty();
        if (hasData != !status.trim().isEmpty() || !this.note.equals(note)) {
            post(() -> setContentDescription(hasData ? "Flight map with telemetry" : "Flight map. " + note));
        }
        status = updated;
        this.note = note;
        postInvalidate();
    }

    /** the goggles' font, for titles and numbers */
    static Typeface display(Context c) { return ResourcesCompat.getFont(c, R.font.gg_display); }

    /** a panel like the goggles': dark glass, two corners cut off, an outline */
    static void panel(Canvas cv, Paint p, float l, float t, float r, float b, float cut, int outline, float dp) {
        Path shape = new Path();
        CutDrawable.outline(shape, l, t, r, b, cut);
        p.setStyle(Paint.Style.FILL);
        p.setColor(GLASS);
        cv.drawPath(shape, p);
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(1.5f * dp);
        p.setColor(outline);
        cv.drawPath(shape, p);
        p.setStyle(Paint.Style.FILL);
    }

    private static String fmtTime(float s) { return MainActivity.fmtTime(s); }

    @Override protected void onDraw(Canvas cv) {
        super.onDraw(cv);
        final float w = getWidth(), h = getHeight(), dp = getResources().getDisplayMetrics().density;
        if (w <= 0 || h <= 0) return;
        final boolean live = !status.trim().isEmpty();
        float[] drone = null, c = null, x = null;
        String mode = "free";
        int run = 0, laps = 3;
        float best = -1;
        List<Gate> gates = new ArrayList<>();
        List<Ring> rings = new ArrayList<>();
        List<Float> hist = new ArrayList<>();
        boolean point = false, instrumentsOnly = false;
        for (Addons.MapPart part : Addons.MAP) part.reset();
        for (String line : status.split("\n")) {
            String[] f = line.trim().split("\\s+");
            try {
                boolean taken = false;
                for (Addons.MapPart part : Addons.MAP) if (!taken) taken = part.line(f);
                if (taken) continue;
                switch (f[0]) {
                    case "I": instrumentsOnly = "1".equals(f[1]); break;
                    case "M": mode = f[1]; run = Integer.parseInt(f[2]); laps = Integer.parseInt(f[3]); break;
                    case "D":
                        drone = new float[] {fl(f[1]), fl(f[2]), fl(f[3]), fl(f[4]), f.length > 5 ? fl(f[5]) : -1};
                        break;
                    case "G": {
                        Gate g = new Gate();
                        g.num = Integer.parseInt(f[1]);
                        g.n = fl(f[2]); g.e = fl(f[3]); g.h = fl(f[4]);
                        g.hdg = (float) Math.toRadians(fl(f[5]));
                        g.next = "1".equals(f[6]);
                        if (f.length > 7) g.half = fl(f[7]) / 2;
                        gates.add(g);
                        break;
                    }
                    case "R": {
                        Ring r = new Ring();
                        r.n = fl(f[1]); r.e = fl(f[2]); r.h = fl(f[3]);
                        r.hdg = (float) Math.toRadians(fl(f[4]));
                        r.half = fl(f[5]) / 2;
                        r.active = "1".equals(f[6]);
                        rings.add(r);
                        break;
                    }
                    case "V": point = Addons.route != null && "point".equals(f[1]); break;
                    case "C": c = new float[] {fl(f[1]), fl(f[2]), fl(f[3])}; break;
                    case "A": for (int i = 1; i < f.length; i++) hist.add(fl(f[i])); break;
                    case "B": best = fl(f[1]); break;
                    case "X": x = new float[] {fl(f[1]), fl(f[2]), fl(f[3])}; break;
                    default: break;
                }
            } catch (RuntimeException ignored) { }
        }
        boolean showCourse = mode.equals("free") || mode.equals("train") || mode.equals("race");

        // fit what matters in this mode, at least 40 m across, north up
        List<float[]> pts = new ArrayList<>();
        if (drone != null) pts.add(drone);
        if (showCourse) for (Gate g : gates) pts.add(new float[] {g.n, g.e});
        for (Ring r : rings) pts.add(new float[] {r.n, r.e});
        for (Addons.MapPart part : Addons.MAP) part.fit(pts);
        float minN = Float.MAX_VALUE, maxN = -Float.MAX_VALUE, minE = Float.MAX_VALUE, maxE = -Float.MAX_VALUE;
        for (float[] q : pts) { minN = Math.min(minN, q[0]); maxN = Math.max(maxN, q[0]); minE = Math.min(minE, q[1]); maxE = Math.max(maxE, q[1]); }
        if (pts.isEmpty()) { minN = minE = -20; maxN = maxE = 20; }
        final float top = live ? Math.min(66 * dp, h * 0.38f) : 0;
        float cn = (minN + maxN) / 2, ce = (minE + maxE) / 2;
        float inset = Math.min(23 * dp, Math.min(w, h - top) / 5);
        final float s = Math.min((w - 2 * inset) / Math.max(40, maxE - minE),
                (h - top - 2 * inset) / Math.max(40, maxN - minN));
        final float ox = w / 2, oy = top + (h - top) / 2;
        final float fcn = cn, fce = ce;
        java.util.function.BiFunction<Float, Float, float[]> xy = (n, e) -> new float[] {ox + (e - fce) * s, oy - (n - fcn) * s};

        // grid every 10 m
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(1);
        p.setColor(GRID);
        float gridStep = Math.max(10, (float) Math.ceil(9 * dp / (10 * s)) * 10);
        float g0n = (float) Math.ceil((cn - (h - oy) / s) / gridStep) * gridStep;
        float g0e = (float) Math.ceil((ce - ox / s) / gridStep) * gridStep;
        for (float gx = ox + (g0e - ce) * s; gx <= w; gx += gridStep * s) {
            cv.drawLine(gx, top, gx, h, p);
        }
        for (float gy = oy - (g0n - cn) * s; gy >= top; gy -= gridStep * s) {
            cv.drawLine(0, gy, w, gy, p);
        }

        if (!live) {
            p.setStyle(Paint.Style.FILL);
            p.setTypeface(display(getContext()));
            p.setTextSize(18 * dp);
            String caption = fit(note.toUpperCase(Locale.ROOT), w - 40 * dp);
            float half = p.measureText(caption) / 2;
            panel(cv, p, ox - half - 18 * dp, oy - 23 * dp, ox + half + 18 * dp, oy + 23 * dp, 10 * dp, OUTLINE, dp);
            p.setColor(Color.WHITE);
            cv.drawText(caption, ox - half, oy - (p.ascent() + p.descent()) / 2, p);
            return;
        }

        float[] target = null; // what the pilot is flying at: a dashed line from the drone
        int visibleLaps = Math.min(hist.size(), Math.max(0, (int) ((h - top - 48 * dp) / (20 * dp))));
        List<RectF> labelSpace = new ArrayList<>();
        if (visibleLaps > 0) {
            labelSpace.add(new RectF(w - 106 * dp, h - (36 + visibleLaps * 20) * dp, w, h));
        }
        if (drone != null) {
            float[] q = xy.apply(drone[0], drone[1]);
            labelSpace.add(new RectF(q[0] - 14 * dp, q[1] - 14 * dp, q[0] + 14 * dp, q[1] + 14 * dp));
        }
        p.setTextSize(11 * dp);
        p.setTypeface(Typeface.DEFAULT_BOLD);

        // gates: a bar across the flight direction, with a tick showing which way to fly
        if (showCourse) {
            for (Gate g : gates) {
                float[] q = xy.apply(g.n, g.e);
                bar(cv, q[0], q[1], g.hdg, g.half * s, g.next ? 5 * dp : 3 * dp, g.next ? ORANGE : GREEN, 1.5f * s);
                float radius = gateLabelGap(g, s, dp);
                labelSpace.add(new RectF(q[0] - radius, q[1] - radius, q[0] + radius, q[1] + radius));
                if (g.next && (run == 2 || !mode.equals("race"))) target = q;
            }
            p.setStyle(Paint.Style.FILL);
            for (Gate g : gates) if (g.next) drawGateLabel(cv, g, xy.apply(g.n, g.e), s, dp, top, labelSpace);
            for (Gate g : gates) if (!g.next) drawGateLabel(cv, g, xy.apply(g.n, g.e), s, dp, top, labelSpace);
        }
        // rings: like gates, in cyan; the next one dim
        for (Ring r : rings) {
            float[] q = xy.apply(r.n, r.e);
            bar(cv, q[0], q[1], r.hdg, r.half * s, r.active ? 7 * dp : 3 * dp, r.active ? CYAN : Color.rgb(20, 90, 120), 1.5f * s);
            if (r.active) target = q;
        }
        // what the add-ons' modes put on the map
        if (!Addons.MAP.isEmpty()) {
            Addons.MapDraw md = new Addons.MapDraw();
            md.cv = cv; md.p = p; md.xy = xy; md.s = s; md.dp = dp; md.top = top; md.labelSpace = labelSpace;
            md.drone = drone; md.run = run; md.view = this;
            for (Addons.MapPart part : Addons.MAP) target = part.draw(md, target);
        }
        // drone, with a dashed line to what it should fly at next
        if (drone != null) {
            float[] q = xy.apply(drone[0], drone[1]);
            if (target != null) {
                p.setStyle(Paint.Style.STROKE);
                p.setStrokeWidth(2 * dp);
                p.setColor(Color.argb(150, 255, 255, 255));
                p.setPathEffect(dash);
                cv.drawLine(q[0], q[1], target[0], target[1], p);
                p.setPathEffect(null);
            }
            float a = (float) Math.toRadians(drone[3]);
            float dx = (float) Math.sin(a), dy = (float) -Math.cos(a), L = 14 * dp, B = 7 * dp, Wd = 7 * dp;
            Path tri = new Path();
            tri.moveTo(q[0] + dx * L, q[1] + dy * L);
            tri.lineTo(q[0] - dx * B - dy * Wd, q[1] - dy * B + dx * Wd);
            tri.lineTo(q[0] - dx * B + dy * Wd, q[1] - dy * B - dx * Wd);
            tri.close();
            p.setStyle(Paint.Style.FILL);
            p.setColor(CYAN);
            cv.drawPath(tri, p);
        }

        // header: what the run is doing
        p.setStyle(Paint.Style.FILL);
        p.setColor(BACKGROUND);
        cv.drawRect(0, 0, w, top, p);
        String[] hs = instrumentsOnly ? new String[] {"FLIGHT INSTRUMENTS", "No course selected"}
                : header(mode, run, laps, c, best, gates.size(), point && gates.size() > 1);
        hs[0] = hs[0].toUpperCase(Locale.ROOT);
        int headCol = run == 1 ? YELLOW : Color.WHITE;
        if (mode.equals("rings") && run == 2 && c != null && c[0] < 5) headCol = RED;
        p.setTypeface(display(getContext()));
        p.setTextSize(Math.min(21 * dp, top * 0.35f));
        p.setColor(headCol);
        cv.drawText(fit(hs[0], w - 32 * dp), 16 * dp, top * 0.49f, p);
        float headerWidth = p.measureText(hs[0]);
        p.setTypeface(Typeface.DEFAULT);
        p.setTextSize(Math.min(13 * dp, top * 0.23f));
        if (drone != null) {
            String telemetry = Math.round(drone[2] * 3.28084f) + " ft";
            if (drone[4] >= 0) telemetry += " · " + Math.round(drone[4] * 3.6f) + " km/h";
            float width = p.measureText(telemetry);
            if (headerWidth + width + 52 * dp <= w) {
                p.setColor(CYAN);
                cv.drawText(telemetry, w - width - 16 * dp, top * 0.49f, p);
            }
        }
        p.setColor(MUTED);
        cv.drawText(fit(hs[1], w - 32 * dp), 16 * dp, top * 0.81f, p);
        float subWidth = p.measureText(hs[1]);
        String legend = String.format(Locale.US, "N ↑ · %.0f m grid", gridStep);
        p.setTextSize(Math.min(12 * dp, top * 0.2f));
        float legendWidth = p.measureText(legend);
        if (subWidth + legendWidth + 52 * dp <= w) {
            cv.drawText(legend, w - legendWidth - 16 * dp, top * 0.81f, p);
        }

        // lap list, bottom right
        if (visibleLaps > 0 && (mode.equals("train") || mode.equals("race"))) {
            p.setTypeface(display(getContext()));
            p.setTextSize(13 * dp);
            float y = h - 14 * dp - visibleLaps * 20 * dp;
            p.setColor(MUTED);
            cv.drawText(point ? "RUNS" : "LAPS", w - 100 * dp, y, p);
            for (int i = 0; i < visibleLaps; i++) {
                y += 20 * dp;
                float v = hist.get(i);
                boolean isBest = best > 0 && Math.abs(v - best) < 0.006f && !mode.equals("race");
                p.setColor(isBest ? YELLOW : i == 0 ? Color.WHITE : MUTED);
                cv.drawText(fmtTime(v), w - 100 * dp, y, p);
            }
        }

        // finished: a banner with the score
        if (x != null && run == 3) {
            float bw = Math.min(w - 40 * dp, 420 * dp), bh = 110 * dp, bx = (w - bw) / 2, by = top + 20 * dp;
            boolean pb = x[1] > 0.5f;
            panel(cv, p, bx, by, bx + bw, by + bh, 16 * dp, pb ? YELLOW : ORANGE, dp);
            p.setTypeface(display(getContext()));
            p.setTextAlign(Paint.Align.CENTER);
            p.setTextSize(15 * dp);
            p.setColor(MUTED);
            cv.drawText(MainActivity.modeLabel(mode).toUpperCase(Locale.US) + (pb ? "  ·  NEW BEST" : ""), w / 2, by + 32 * dp, p);
            p.setTextSize(36 * dp);
            p.setColor(pb ? YELLOW : ORANGE);
            cv.drawText(MainActivity.fmtScore(mode, x[0]), w / 2, by + 78 * dp, p);
            p.setTypeface(Typeface.DEFAULT);
            p.setTextSize(13 * dp);
            p.setColor(MUTED);
            cv.drawText("top " + Math.round(x[2]) + " km/h", w / 2, by + 100 * dp, p);
            p.setTextAlign(Paint.Align.LEFT);
        }
    }

    private String fit(String text, float width) {
        return TextUtils.ellipsize(text, p, Math.max(0, width), TextUtils.TruncateAt.END).toString();
    }

    private float gateLabelGap(Gate gate, float scale, float dp) {
        return Math.max(6 * dp, gate.half * scale + 2 * dp);
    }

    private void drawGateLabel(Canvas canvas, Gate gate, float[] point, float scale, float dp,
                               float top, List<RectF> occupied) {
        p.setColor(gate.next ? ORANGE : Color.WHITE);
        float gap = gateLabelGap(gate, scale, dp) + 3 * dp;
        String number = Integer.toString(gate.num);
        if (!drawMarkerLabel(canvas, number + " · " + Math.round(gate.h * 3.28084f) + " ft",
                point[0], point[1], gap, top, occupied)) {
            drawMarkerLabel(canvas, number, point[0], point[1], gap, top, occupied);
        }
    }

    boolean drawMarkerLabel(Canvas canvas, String text, float x, float y, float gap,
                                    float top, List<RectF> occupied) {
        float width = p.measureText(text);
        float ascent = p.ascent(), descent = p.descent();
        float padding = 2 * getResources().getDisplayMetrics().density;
        float[] leftEdges = {x + gap, x - gap - width, x - width / 2};
        float[] baselines = {y - gap, y + gap - ascent, y - (ascent + descent) / 2};
        for (float baseline : baselines) {
            for (float left : leftEdges) {
                RectF bounds = new RectF(left - padding, baseline + ascent - padding,
                        left + width + padding, baseline + descent + padding);
                if (bounds.left < 0 || bounds.right > getWidth() || bounds.top < top || bounds.bottom > getHeight()) continue;
                boolean collision = false;
                for (RectF other : occupied) {
                    if (RectF.intersects(bounds, other)) {
                        collision = true;
                        break;
                    }
                }
                if (!collision) {
                    canvas.drawText(text, left, baseline, p);
                    occupied.add(bounds);
                    return true;
                }
            }
        }
        return false;
    }

    private static float fl(String s) { return Float.parseFloat(s); }

    /** a bar of half length hl across heading hdg at (x, y), and a tick of length tick along it */
    private void bar(Canvas cv, float x, float y, float hdg, float hl, float width, int col, float tick) {
        float rn = (float) -Math.sin(hdg), re = (float) Math.cos(hdg);
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeCap(Paint.Cap.ROUND);
        p.setStrokeWidth(width);
        p.setColor(col);
        float hx = re * hl, hy = -rn * hl;
        cv.drawLine(x - hx, y - hy, x + hx, y + hy, p);
        cv.drawLine(x, y, x + (float) Math.sin(hdg) * tick, y - (float) Math.cos(hdg) * tick, p);
        p.setStrokeCap(Paint.Cap.BUTT);
    }

    /** {headline, detail} for the map's header */
    private static String[] header(String mode, int run, int laps, float[] c, float best, int ngates, boolean point) {
        String bestS = best > 0 ? MainActivity.fmtScore(mode, best) : "–";
        if (run == 1) return new String[] {MainActivity.modeLabel(mode).toUpperCase(Locale.US) + "  ·  GET READY", "countdown"};
        switch (mode) {
            case "race":
                if (point) return Addons.route.raceHeader(run, c, ngates, bestS);
                if (run == 2 && c != null)
                    return new String[] {"RACE  " + fmtTime(c[0]), "lap " + Math.min((int) c[1] + 1, (int) c[2]) + " of " + (int) c[2] + "  ·  record " + bestS};
                return new String[] {"RACE  ·  " + laps + (laps == 1 ? " lap" : " laps"), ngates + " gates  ·  record " + bestS};
            case "rings":
                if (run == 2 && c != null) return new String[] {"RINGS " + (int) c[1] + "  ·  " + fmtTime(c[0]) + " left", "best " + bestS};
                return new String[] {"RINGS", "best " + bestS};
            default: {
                Addons.Mode am = Addons.mode(mode);
                if (am != null) return am.header(run, laps, c, bestS);
                String lap = c != null ? fmtTime(c[0]) : "-:--.-";
                String label = mode.equals("train") ? "TRAINING  " : point ? Addons.route.lap() : "LAP ";
                return new String[] {label + lap, (c != null ? (int) c[1] + (point ? Addons.route.laps() : " laps  ·  ") : "") + "best " + bestS + "  ·  " + ngates + " gates"};
            }
        }
    }
}
