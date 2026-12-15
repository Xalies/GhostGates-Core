package com.xalies.ghostgates;

import java.io.IOException;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InterfaceAddress;
import java.net.NetworkInterface;
import java.net.SocketTimeoutException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * A track from GhostGates PC's editor: gates in metres from the simulator's Home Point.
 * Text format (GhostGates PC's export): "# name: My track", then "N north east up heading_deg size_m [ring] [#RRGGBB]" per gate
 * (a ring gate has the word "ring" after its size; #RRGGBB is the gate's colour; gate 1 is the start/finish).
 * "# route: point" is kept with it: an add-on (the full version) flies such a track once from gate 1 to the last gate;
 * without one it is a loop like any other.
 * A "# gps: lat lon" line (degrees) makes it a GPS track: the goggles put the gates at their real places
 * instead of round the drone. A goggles course file (lat lon in radians) is also accepted, as a GPS track
 * with its first gate as the Home Point. Lines an add-on owns are kept as they are; in Core they are left out.
 */
final class Track {
    static final int PORT = 47321;          // GhostGates PC answers "GHOSTGATES-TRACK?" here (electron/track-share.js)
    static final int MAX_TITLE = 40;        // as on the PC (course-library.ts)
    static final int MAX_GATES = 32;        // the goggles' MAXG
    private static final double EARTH_R = 6371000.0;
    private static final float GATE_SIZE = 4f;
    /** a gate's colour at the end of its line */
    private static final java.util.regex.Pattern COLOUR = java.util.regex.Pattern.compile("#([0-9a-fA-F]{6})$");
    private static final java.util.regex.Pattern RACE_GROUP = java.util.regex.Pattern.compile("# race: (?:solo|[0-3] [a-z0-9-]{1,32})");

    final String name;
    final List<float[]> gates;              // {north, east, up, heading_deg, size, ring 1/0, colour 0xRRGGBB or -1}
    /** a GPS track's Home Point {lat, lon} in degrees ("# gps:" line), or null: placed where the drone is */
    final double[] gps;
    /** where the Home Point of any other track is on the PC's map ("# map:" line), or null: kept only for the PC */
    final double[] map;
    /** "# route: point": kept, and flown from gate 1 to the last gate where an add-on does that (see flownOnce) */
    final boolean point;
    /** The editor's Race menu grouping travels with the file even if a course has been renamed. */
    private final String raceGroup;
    /** lines an add-on owns (Addons.COURSE_LINES), as they were */
    final List<String> extra;

    private Track(String name, List<float[]> gates, double[] gps, double[] map, boolean point, List<String> extra, String raceGroup) {
        this.point = point;
        this.raceGroup = raceGroup;
        this.extra = Collections.unmodifiableList(extra);
        this.name = name;
        this.gates = Collections.unmodifiableList(gates);
        this.gps = gps;
        this.map = map;
    }

    static Track parse(String text, String fallbackName) throws IOException {
        String name = null;
        String raceGroup = null;
        List<float[]> gates = new ArrayList<>();
        Boolean ned = null;
        double lat0 = 0, lon0 = 0;
        double[] gps = null, map = null;
        boolean point = false;
        List<String> extra = new ArrayList<>();
        int lineNo = 0;
        lines:
        for (String raw : text.split("\n")) {
            lineNo++;
            String trimmed = raw.trim();
            for (String start : Addons.COURSE_LINES)
                if (trimmed.startsWith(start)) { extra.add(trimmed); continue lines; }
            if (trimmed.startsWith("# name:")) { name = trimmed.substring(7).trim(); continue; }
            if (RACE_GROUP.matcher(trimmed).matches()) { raceGroup = trimmed; continue; }
            if (trimmed.equals("# route: point")) { point = true; continue; }
            if (trimmed.startsWith("# gps:")) {
                String[] p = trimmed.substring(6).trim().split("\\s+");
                try {
                    double lat = Double.parseDouble(p[0]), lon = Double.parseDouble(p[1]);
                    if (Math.abs(lat) <= 85 && Math.abs(lon) <= 180) gps = new double[] {lat, lon};
                } catch (NumberFormatException | ArrayIndexOutOfBoundsException e) {
                    throw new IOException("Line " + lineNo + " has a GPS position that is not two numbers.");
                }
                continue;
            }
            if (trimmed.startsWith("# map:")) {
                String[] p = trimmed.substring(6).trim().split("\\s+");
                try {
                    double lat = Double.parseDouble(p[0]), lon = Double.parseDouble(p[1]);
                    if (Math.abs(lat) <= 85 && Math.abs(lon) <= 180) map = new double[] {lat, lon};
                } catch (NumberFormatException | ArrayIndexOutOfBoundsException ignored) { /* only a backdrop */ }
                continue;
            }
            int hash = trimmed.indexOf('#');
            String line = (hash >= 0 ? trimmed.substring(0, hash) : trimmed).trim();
            if (line.isEmpty()) continue;
            java.util.regex.Matcher colour = COLOUR.matcher(trimmed);
            int rgb = colour.find() ? Integer.parseInt(colour.group(1), 16) : -1;
            String[] f = line.split("\\s+");
            // a ring gate has the word "ring" after its size
            boolean ring = f.length > 1 && f[f.length - 1].equalsIgnoreCase("ring");
            if (ring) f = Arrays.copyOf(f, f.length - 1);
            boolean isNed = f[0].equals("N");
            int first = isNed ? 1 : 0, count = f.length - first;
            if (count < 4 || count > 5) throw new IOException("Line " + lineNo + " is not a gate.");
            if (ned != null && ned != isNed) throw new IOException("The file mixes two coordinate formats.");
            ned = isNed;
            double[] v = new double[count];
            try {
                for (int i = 0; i < count; i++) v[i] = Double.parseDouble(f[first + i]);
            } catch (NumberFormatException e) {
                throw new IOException("Line " + lineNo + " has a value that is not a number.");
            }
            double north = v[0], east = v[1];
            float size = count == 5 ? (float) v[4] : GATE_SIZE;
            if (!isNed) {
                if (Math.abs(north) > Math.PI / 2 || Math.abs(east) > Math.PI)
                    throw new IOException("Line " + lineNo + ": expected latitude and longitude in radians.");
                if (gates.isEmpty()) { lat0 = north; lon0 = east; }
                double dLon = ((east - lon0 + 3 * Math.PI) % (2 * Math.PI)) - Math.PI;
                east = dLon * EARTH_R * Math.cos(lat0);
                north = (north - lat0) * EARTH_R;
            }
            if (size <= 1 || size >= 30) size = GATE_SIZE;
            if (gates.size() == MAX_GATES) throw new IOException("A track can have up to " + MAX_GATES + " gates.");
            gates.add(new float[] {(float) north, (float) east, (float) v[2], (float) v[3], size, ring ? 1 : 0, rgb});
        }
        if (gates.isEmpty()) throw new IOException("The track has no gates.");
        if (name == null || name.isEmpty()) name = fallbackName;
        name = title(name);
        // a goggles course is already at real places: keep it there
        if (ned == Boolean.FALSE && gps == null) gps = new double[] {Math.toDegrees(lat0), Math.toDegrees(lon0)};
        return new Track(name, gates, gps, gps == null ? map : null, point, extra, raceGroup);
    }

    /** a title as the PC writes it, so that both know the course by the same one */
    static String title(String name) {
        String t = name.replaceAll("[\r\n]", " ").trim();
        return t.length() > MAX_TITLE ? t.substring(0, MAX_TITLE).trim() : t;
    }

    /** the file the goggles' "place" command reads (they skip the "# map:" line) */
    String gogglesText() { return text(true); }

    /** the same course to fly: name, gates and GPS place */
    boolean sameAs(Track other) { return text(false).equals(other.text(false)); }

    private String text(boolean withMetadata) {
        StringBuilder out = new StringBuilder("# name: ").append(name).append('\n');
        if (withMetadata && raceGroup != null) out.append(raceGroup).append('\n');
        if (point) out.append("# route: point\n");
        if (withMetadata && map != null) out.append(String.format(Locale.US, "# map: %.7f %.7f\n", map[0], map[1]));
        if (gps != null) out.append(String.format(Locale.US, "# gps: %.7f %.7f\n", gps[0], gps[1]));
        for (String l : extra) out.append(l).append('\n');
        for (float[] g : gates)
            out.append(String.format(Locale.US, "N %.2f %.2f %.1f %.1f %.1f%s%s\n", g[0], g[1], g[2], g[3], g[4], g[5] != 0 ? " ring" : "",
                    g[6] >= 0 ? String.format(Locale.US, " #%06X", (int) g[6]) : ""));
        return out.toString();
    }

    /** flown once from gate 1 to the last (an add-on's route), not round and round */
    boolean flownOnce() { return point && Addons.route != null; }

    /** gate to gate in order, and back to gate 1 when it is a loop (3 or more gates, not flown once), as the goggles time a lap */
    float lapMetres() {
        int n = gates.size();
        float total = 0;
        for (int i = 0; i < n; i++) {
            if (i == n - 1 && (n < 3 || flownOnce())) break;
            float[] a = gates.get(i), b = gates.get((i + 1) % n);
            total += (float) Math.sqrt(sq(a[0] - b[0]) + sq(a[1] - b[1]) + sq(a[2] - b[2]));
        }
        return total;
    }

    String summary() { return name + " · " + detail(); }

    /** "8 gates (2 rings) · lap 240 m · GPS"; one flown once says so (see Addons.Route) */
    String detail() {
        int n = gates.size();
        int rings = 0;
        for (float[] g : gates) if (g[5] != 0) rings++;
        String size = (n == 1 ? "1 gate" : n + " gates") + (rings == 0 ? "" : rings == n ? " (rings)" : " (" + rings + (rings == 1 ? " ring)" : " rings)"));
        String text = n >= 2 ? String.format(Locale.US, "%s · %s %.0f m", size, flownOnce() ? Addons.route.length() : n >= 3 ? "lap" : "length", lapMetres())
                : size;
        return gps != null ? text + " · GPS" : text;
    }

    private static float sq(float x) { return x * x; }

    // ---------------------------------------------------------------- fetching from GhostGates PC

    /**
     * Ask GhostGates PC for its courses: broadcast on the Wi-Fi (and to {@code host}, when given), three tries.
     * A GhostGates PC with a course library answers "GHOSTGATES-TRACKS?" with all of them ("GHOSTGATES-TRACKS 1", then per course
     * a "@@ title" line, "# changed: ms" and its text; then "# sync: 2", and for each title deleted or renamed
     * there "# deleted: ms title", for each course without gates "# empty: ms title"); an older one answers only "GHOSTGATES-TRACK?" with the course in its editor.
     * Returns null if no PC answered. With {@code broadcast} off only {@code host} is asked.
     * Blocks: call off the UI thread.
     */
    static Reply fetchAll(String host, boolean broadcast, int timeoutMs) throws IOException {
        byte[] askAll = "GHOSTGATES-TRACKS?".getBytes(StandardCharsets.US_ASCII);
        byte[] askOne = "GHOSTGATES-TRACK?".getBytes(StandardCharsets.US_ASCII);
        Reply one = null;
        Set<InetAddress> targets = new LinkedHashSet<>();
        if (host != null && !host.trim().isEmpty()) targets.add(InetAddress.getByName(host.trim()));
        if (broadcast) targets.addAll(broadcastAddresses());
        try (DatagramSocket socket = new DatagramSocket()) {
            socket.setBroadcast(true);
            socket.setSoTimeout(timeoutMs);
            byte[] buf = new byte[65535];
            for (int attempt = 0; attempt < 3; attempt++) {
                for (InetAddress to : targets) {
                    try {
                        socket.send(new DatagramPacket(askAll, askAll.length, to, PORT));
                        socket.send(new DatagramPacket(askOne, askOne.length, to, PORT));
                    } catch (IOException ignored) { /* an interface that cannot broadcast */ }
                }
                long until = System.currentTimeMillis() + timeoutMs;
                while (System.currentTimeMillis() < until) {
                    DatagramPacket in = new DatagramPacket(buf, buf.length);
                    try { socket.receive(in); }
                    catch (SocketTimeoutException e) { break; }
                    String reply = new String(in.getData(), 0, in.getLength(), StandardCharsets.UTF_8).replace("\r", "");
                    String from = in.getAddress().getHostAddress();
                    if (reply.startsWith("GHOSTGATES-TRACKS 1\n")) {
                        Reply all = new Reply(from);
                        String body = reply.substring("GHOSTGATES-TRACKS 1\n".length());
                        java.util.regex.Matcher m = STATE.matcher(body);
                        while (m.find()) (m.group(1).equals("deleted") ? all.deleted : all.empty).put(m.group(3).trim(), Long.parseLong(m.group(2)));
                        all.sync = body.contains("\n# sync: 2\n") || body.startsWith("# sync: 2\n");
                        String[] parts = body.split("(?m)^@@ ", -1); // before the first "@@ " there is no course
                        for (int i = 1; i < parts.length; i++) {
                            int nl = parts[i].indexOf('\n');
                            if (nl > 0) all.courses.add(new Fetched(parts[i].substring(0, nl).trim(), parts[i].substring(nl + 1), 0));
                        }
                        return all; // the library (an empty one is an answer too)
                    }
                    if (one == null && reply.startsWith("GHOSTGATES-TRACK 1\n")) {
                        String rest = reply.substring("GHOSTGATES-TRACK 1\n".length());
                        int nl = rest.indexOf('\n');
                        if (nl < 0) continue;
                        one = new Reply(from);
                        one.courses.add(new Fetched(rest.substring(0, nl).trim(), rest.substring(nl + 1), 0));
                    }
                }
                if (one != null) return one; // an older GhostGates PC: its one course
            }
        }
        return one;
    }

    /** tell the PC what is newer here (CourseLibrary.Merged.send). Nothing comes back: ask again to see it arrived */
    static void send(String host, List<String> messages) throws IOException {
        InetAddress to = InetAddress.getByName(host);
        try (DatagramSocket socket = new DatagramSocket()) {
            for (String m : messages) {
                byte[] b = ("GHOSTGATES-SYNC 1\n" + m).getBytes(StandardCharsets.UTF_8);
                socket.send(new DatagramPacket(b, b.length, to, PORT));
            }
        }
    }

    private static final java.util.regex.Pattern STATE =
            java.util.regex.Pattern.compile("(?m)^# (deleted|empty): (\\d{1,18}) (.+)$");
    private static final java.util.regex.Pattern CHANGED = java.util.regex.Pattern.compile("(?m)^# changed: (\\d{1,18})$");

    /** a PC's answer: its courses, the titles that were deleted or renamed there and those without gates, with the
     *  time of each (ms). sync: it also takes changes from here */
    static final class Reply {
        final String from;
        final List<Fetched> courses = new ArrayList<>();
        final Map<String, Long> deleted = new LinkedHashMap<>(), empty = new LinkedHashMap<>();
        boolean sync;
        Reply(String from) { this.from = from; }
    }

    static final class Fetched {
        final String name, text;
        final long changed; // ms, 0 when the PC does not say
        Fetched(String name, String text, long changed) {
            this.name = name;
            this.text = text;
            java.util.regex.Matcher m = CHANGED.matcher(text);
            this.changed = m.find() ? Long.parseLong(m.group(1)) : changed;
        }
    }

    private static List<InetAddress> broadcastAddresses() {
        List<InetAddress> out = new ArrayList<>();
        try {
            for (NetworkInterface nif : Collections.list(NetworkInterface.getNetworkInterfaces())) {
                if (!nif.isUp() || nif.isLoopback()) continue;
                for (InterfaceAddress a : nif.getInterfaceAddresses()) if (a.getBroadcast() != null) out.add(a.getBroadcast());
            }
        } catch (IOException ignored) { }
        try { out.add(InetAddress.getByName("255.255.255.255")); } catch (IOException ignored) { }
        return out;
    }
}
