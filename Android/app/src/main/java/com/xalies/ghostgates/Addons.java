package com.xalies.ghostgates;

import android.graphics.Canvas;
import android.graphics.RectF;
import android.text.TextPaint;

import java.util.ArrayList;
import java.util.List;
import java.util.function.BiFunction;

/**
 * Add-ons supply mode status, results, map markers and alternative routes. They live
 * in src/addons/ (the full version) and are found by name when the app starts; GhostGates Core has none, and then every
 * list here is empty and {@link #route} is null.
 */
final class Addons {
    private Addons() { }

    /** How to show a goggles mode on the flight map and in records and results. */
    abstract static class Mode {
        final String id, label;
        Mode(String id, String label) { this.id = id; this.label = label; }
        /** Labels in the order used in status and results files. */
        String[] optLabels() { return new String[0]; }
        String fmtScore(float v) { return MainActivity.fmtTime(v); }
        /** the records line's label for choice opt */
        String record(int opt) { return "Best"; }
        /** after the mode's name in the results */
        String detail(int opt) {
            String[] l = optLabels();
            return opt >= 0 && opt < l.length ? " · " + l[opt] : "";
        }
        /** {headline, detail} for the flight map's header; laps is the status file's number (the choice + 1) */
        String[] header(int run, int laps, float[] c, String bestS) { return new String[] {label.toUpperCase(java.util.Locale.US), "best " + bestS}; }
    }

    /** What an add-on draws on the flight map from its own status lines. */
    abstract static class MapPart {
        void reset() { }
        /** 1 status line, split; true if it was this part's */
        boolean line(String[] f) { return false; }
        /** the points the map should fit */
        void fit(List<float[]> pts) { }
        /** draw; returns what the pilot flies at now (the dashed line from the drone), given what was found so far */
        float[] draw(MapDraw m, float[] target) { return target; }
    }

    /** What a map part draws with. */
    static final class MapDraw {
        Canvas cv;
        TextPaint p;
        BiFunction<Float, Float, float[]> xy; // metres north, east -> screen
        float s, dp, top;                     // pixels per metre, density, the header's height
        List<RectF> labelSpace;
        float[] drone;                        // n e up hdg speed, or null
        int run;
        SpotterView view;
        boolean label(String text, float x, float y, float gap) { return view.drawMarkerLabel(cv, text, x, y, gap, top, labelSpace); }
    }

    /** Another way to fly the course (the status file's V line says it is in use); null in Core: every course is a loop. */
    interface Route {
        String record(String mode);               /* the records line's label, or null for the usual */
        String[] raceHeader(int run, float[] c, int ngates, String bestS);
        String lap();                             /* "RUN " where a loop says "LAP " */
        String laps();                            /* " runs  ·  " where a loop says " laps  ·  " */
        String length();                          /* a track's length in its summary, where a loop says "lap" */
    }

    static final List<Mode> MODES = new ArrayList<>();
    static final List<MapPart> MAP = new ArrayList<>();
    /** how the course-file lines an add-on owns start ("# feature "): kept with a course and sent on to the goggles;
     *  in Core there are none, and such lines are left out */
    static final List<String> COURSE_LINES = new ArrayList<>();
    static Route route;

    static Mode mode(String id) {
        for (Mode m : MODES) if (m.id.equals(id)) return m;
        return null;
    }

    static {
        try {
            Class.forName("com.xalies.ghostgates.AddonList").getDeclaredMethod("register").invoke(null);
        } catch (ReflectiveOperationException | RuntimeException ignored) {
            // GhostGates Core: no add-ons
        }
    }
}
