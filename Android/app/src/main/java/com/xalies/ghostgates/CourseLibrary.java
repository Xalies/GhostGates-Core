package com.xalies.ghostgates;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Properties;
import java.util.Set;

/**
 * The app's courses: one file per course in files/courses/, in the goggles' track format (Track.gogglesText:
 * a "# name:" title line, an optional "# gps:" line, then the gates). They are copied to the
 * goggles (Goggles.syncCourses), where the GhostGates menu lists them by title. Titles are unique, ignoring case:
 * a course with the title of one already here replaces it.
 *
 * Sync with the PC (merge): each course has the time of its last change, and a deleted one leaves its title and
 * time (sync.properties: "at:title" and "deleted:title"); on both sides the newest wins. What a sync writes over or
 * deletes is kept for Undo sync. The PC's half is PC/src/course-library.ts. No Android in here, so it runs on a PC.
 */
final class CourseLibrary {
    static final class Entry {
        final File file;
        final Track track;
        Entry(File file, Track track) { this.file = file; this.track = track; }
    }

    private static final int KEEP_REPLACED = 20, KEEP_DELETED = 200, MESSAGE = 8000;
    /** for a course from before changes were timed: older than the PC's untimed ones (2), so there the PC's counts */
    private static final long UNTIMED = 1, PC_UNTIMED = 2;
    private final File dir, replaced, times; // replaced/<time>/: the courses one sync wrote over or deleted
    private final Properties stamps = new Properties();

    CourseLibrary(File filesDir) {
        dir = new File(filesDir, "courses");
        replaced = new File(filesDir, "replaced");
        times = new File(filesDir, "sync.properties");
        try (java.io.Reader in = Files.newBufferedReader(times.toPath(), StandardCharsets.UTF_8)) {
            stamps.load(in);
        } catch (IOException | IllegalArgumentException ignored) { /* none yet: every course counts as untimed */ }
    }

    private static String key(String title) { return title.toLowerCase(Locale.ROOT); }

    private synchronized long stamp(String kind, String title, long otherwise) {
        try { return Long.parseLong(stamps.getProperty(kind + key(title), "")); } catch (NumberFormatException e) { return otherwise; }
    }

    /** when the course of this title was last changed, and when one was deleted (0: never) */
    long changedAt(String title) { return stamp("at:", title, UNTIMED); }
    long deletedAt(String title) { return stamp("deleted:", title, 0); }

    /** this title was changed, or deleted, at that time */
    private synchronized void mark(String title, long at, boolean deleted) throws IOException {
        stamps.remove((deleted ? "at:" : "deleted:") + key(title));
        stamps.setProperty((deleted ? "deleted:" : "at:") + key(title), String.valueOf(at));
        List<String> gone = deletedTitles();
        gone.sort(java.util.Comparator.comparingLong(this::deletedAt));
        for (int i = 0; i < gone.size() - KEEP_DELETED; i++) stamps.remove("deleted:" + gone.get(i));
        File next = new File(times.getPath() + ".new");
        try (java.io.Writer out = Files.newBufferedWriter(next.toPath(), StandardCharsets.UTF_8)) { stamps.store(out, null); }
        Files.move(next.toPath(), times.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
    }

    private synchronized List<String> deletedTitles() {
        List<String> out = new ArrayList<>();
        for (String k : stamps.stringPropertyNames()) if (k.startsWith("deleted:")) out.add(k.substring(8));
        return out;
    }

    /** the time for a change made here: now, and in any case after what it changes (clocks differ a little) */
    private long after(String title) {
        return Math.max(System.currentTimeMillis(), Math.max(changedAt(title), deletedAt(title)) + 1);
    }

    File dir() { return dir; }

    /** every readable course, by title; a file that does not parse is skipped (and reported to {@code bad}) */
    List<Entry> list(List<String> bad) {
        List<Entry> out = new ArrayList<>();
        File[] files = dir.listFiles((d, n) -> n.toLowerCase(Locale.ROOT).endsWith(".txt"));
        if (files == null) return out;
        for (File f : files) {
            try {
                String fallback = f.getName().substring(0, f.getName().length() - 4);
                out.add(new Entry(f, Track.parse(new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8), fallback)));
            } catch (IOException e) {
                if (bad != null) bad.add(f.getName() + ": " + e.getMessage());
            }
        }
        out.sort((a, b) -> a.track.name.compareToIgnoreCase(b.track.name));
        return out;
    }

    Entry find(String fileName) {
        if (fileName == null) return null;
        for (Entry e : list(null)) if (e.file.getName().equals(fileName)) return e;
        return null;
    }

    Entry titled(String title) {
        for (Entry e : list(null)) if (e.track.name.equalsIgnoreCase(title)) return e;
        return null;
    }

    /** keep a course that was opened here: replaces the one with the same title, else a new file named after it */
    File add(Track t) throws IOException { return add(t, after(t.name)); }

    private File add(Track t, long changed) throws IOException {
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot make " + dir);
        Entry same = titled(t.name);
        File target = same == null ? null : same.file;
        if (target == null) {
            String slug = t.name.toLowerCase(Locale.ROOT).replaceAll("[^a-z0-9]+", "-").replaceAll("^-|-$", "");
            if (slug.isEmpty()) slug = "course";
            if (slug.length() > 40) slug = slug.substring(0, 40);
            target = new File(dir, slug + ".txt");
            for (int i = 2; target.exists(); i++) target = new File(dir, slug + "-" + i + ".txt");
        }
        Files.write(target.toPath(), t.gogglesText().getBytes(StandardCharsets.UTF_8));
        mark(t.name, changed, false);
        return target;
    }

    /** what one sync changed here, and what the PC has to hear: messages for Track.send, about these titles */
    static final class Merged {
        final List<Track> changed = new ArrayList<>();
        final List<Entry> deleted = new ArrayList<>();
        final List<String> bad = new ArrayList<>(), send = new ArrayList<>(), sent = new ArrayList<>();
        boolean any() { return !changed.isEmpty() || !deleted.isEmpty(); }
    }

    /** Take over what is newer on the PC and find what is newer here. {@code batch}: the time of this sync, for Undo. */
    Merged merge(Track.Reply pc, long batch) throws IOException {
        Merged out = new Merged();
        for (Map.Entry<String, Long> gone : pc.deleted.entrySet()) {
            Entry old = titled(gone.getKey());
            if (old == null || gone.getValue() <= changedAt(old.track.name)) continue;
            keepReplaced(old, batch);
            if (!old.file.delete()) throw new IOException("cannot delete " + old.file.getName());
            mark(old.track.name, gone.getValue(), true);
            out.deleted.add(old);
        }
        Set<String> there = new HashSet<>();     // titles the PC has, as new as here or newer
        Set<String> seen = new HashSet<>();      // and those it has a course with gates for at all
        for (Track.Fetched one : pc.courses) {
            Track t;
            try {
                t = Track.parse(one.text, one.name);
            } catch (IOException e) {
                out.bad.add(one.name + ": " + e.getMessage());
                there.add(key(Track.title(one.name)));
                continue;
            }
            if (!seen.add(key(t.name))) continue; // two courses with one title: the first one counts
            long theirs = one.changed > 0 ? one.changed : PC_UNTIMED;
            Entry old = titled(t.name);
            if (old == null) {
                if (deletedAt(t.name) > theirs) continue; // deleted here since: the PC hears it below
            } else if (old.track.sameAs(t)) {
                if (theirs >= changedAt(t.name)) { // map position or Race grouping can differ without a gate edit
                    if (!old.track.gogglesText().equals(t.gogglesText())) add(t, theirs);
                    else if (theirs != changedAt(t.name)) mark(t.name, theirs, false);
                }
                there.add(key(t.name));
                continue;
            } else if (theirs < changedAt(t.name)) {
                continue; // newer here
            } else {
                keepReplaced(old, batch);
            }
            add(t, theirs);
            there.add(key(t.name));
            out.changed.add(t);
        }
        if (!pc.sync) return out; // an older GhostGates PC: it only gives
        for (Map.Entry<String, Long> e : pc.empty.entrySet()) {
            Entry old = titled(e.getKey());
            if (old != null && changedAt(old.track.name) <= e.getValue()) there.add(key(old.track.name));
        }
        StringBuilder next = new StringBuilder();
        for (String title : deletedTitles()) {
            if (!seen.contains(title) || there.contains(title) || titled(title) != null) continue;
            next.append("# deleted: ").append(deletedAt(title)).append(' ').append(title).append('\n');
            out.sent.add(title + " (deleted)");
        }
        for (Entry e : list(null)) {
            if (there.contains(key(e.track.name))) continue;
            if (next.length() > MESSAGE) { out.send.add(next.toString()); next.setLength(0); }
            next.append("@@ ").append(e.track.name).append("\n# changed: ").append(changedAt(e.track.name)).append('\n').append(e.track.gogglesText());
            out.sent.add(e.track.name);
        }
        if (next.length() > 0) out.send.add(next.toString());
        return out;
    }

    /** before a sync writes over a course: keep it, with the others of the same sync ({@code batch}, a time) */
    private void keepReplaced(Entry e, long batch) throws IOException {
        File to = new File(replaced, String.valueOf(batch));
        if (!to.isDirectory() && !to.mkdirs()) throw new IOException("cannot make " + to);
        Files.copy(e.file.toPath(), new File(to, e.file.getName()).toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
        File[] all = batches();
        for (int i = 0; i < all.length - KEEP_REPLACED; i++) drop(all[i]);
    }

    /** the last sync that wrote over or deleted courses, or null */
    File lastReplaced() {
        File[] all = batches();
        return all.length == 0 ? null : all[all.length - 1];
    }

    /** put one kept course back; it is the newest version now, so the next sync takes it to the PC too. Its title */
    String putBack(File kept) throws IOException {
        String file = kept.getName();
        Track t = Track.parse(new String(Files.readAllBytes(kept.toPath()), StandardCharsets.UTF_8), file.substring(0, file.length() - 4));
        add(t);
        return t.name;
    }

    static void drop(File batch) {
        File[] files = batch.listFiles();
        if (files != null) for (File f : files) f.delete();
        batch.delete();
    }

    private File[] batches() {
        File[] all = replaced.listFiles(File::isDirectory);
        if (all == null) return new File[0];
        Arrays.sort(all, java.util.Comparator.comparing(File::getName)); // times in ms: oldest first
        return all;
    }

    /** deleted here: the next sync deletes it on the PC too */
    boolean delete(Entry e) {
        if (!dir.equals(e.file.getParentFile()) || !e.file.delete()) return false;
        try { mark(e.track.name, after(e.track.name), true); } catch (IOException ignored) { /* it comes back with the next sync */ }
        return true;
    }
}
