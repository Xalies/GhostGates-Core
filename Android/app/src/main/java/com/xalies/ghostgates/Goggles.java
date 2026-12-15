package com.xalies.ghostgates;

import android.content.res.AssetManager;
import android.hardware.usb.UsbConstants;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbEndpoint;
import android.hardware.usb.UsbInterface;
import android.hardware.usb.UsbManager;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.util.HashMap;
import java.util.Map;

/**
 * Goggles setup from the Thor, the same steps as reroot-goggles.ps1 + a ghostgates launch (taken from G3Link's
 * G3Setup): root (DUML 07/64), SELinux permissive (verified kernel table only), push ghostgates from the APK,
 * start ghostgates.sh detached. Everything is runtime only: a goggles restart returns them to stock.
 */
final class Goggles {
    interface Log { void log(String s); }

    static final int VID = 0x2CA3, PID = 0x0020;
    static final String DIR = "/data/local/tmp/ghostgates";
    private static final String WALLPAPER = "ghostgates-avata-2.jpg";
    /** pushed from the APK's assets on every start (course.txt, .best and flights/ on the goggles are kept) */
    static final String[] FILES = {"ghostgates", "ghostgates.sh", "ghostgateshook.so", "g3cap", "g3vidhook.so", "g3vid.sh", WALLPAPER};

    /** kernel release -> {selinux_state phys, expected avc VA, expected ss VA}; from /dev/mem kallsyms dumps. */
    static final Map<String, String[]> KNOWN = new HashMap<>();
    static {
        KNOWN.put("5.4.123-rt59-g9f5c230d0af7-ab29020", new String[]{"17b6648", "ffffffc0117ad628", "ffffffc0117bb2d0"}); // fw 1300
        KNOWN.put("5.4.123-rt59-g4d0cc6697013-ab38460", new String[]{"17b6648", "ffffffc0117ad628", "ffffffc0117bb2d0"}); // fw 1600
    }

    static UsbDevice find(UsbManager usb) {
        for (UsbDevice d : usb.getDeviceList().values())
            if (d.getVendorId() == VID && d.getProductId() == PID) return d;
        return null;
    }

    // ---------------------------------------------------------------- root (stock USB mode)

    /** Stock mode exposes the DUML pipe on a vendor interface with bulk OUT 0x04 / IN 0x85. */
    static UsbInterface findDumlInterface(UsbDevice d) {
        for (int i = 0; i < d.getInterfaceCount(); i++) {
            UsbInterface f = d.getInterface(i);
            boolean o = false, in = false;
            for (int k = 0; k < f.getEndpointCount(); k++) {
                UsbEndpoint e = f.getEndpoint(k);
                if (e.getAddress() == 0x04) o = true;
                if (e.getAddress() == 0x85) in = true;
            }
            if (o && in) return f;
        }
        return null;
    }

    /**
     * DJI Assistant's read-only handshake, then 07/64 [01] ("engpc mode": USB becomes acm,adb with root
     * adbd). Returns true if the command was sent; the goggles then re-enumerate.
     */
    static boolean sendRoot(UsbManager usb, UsbDevice d, Log log) {
        UsbInterface f = findDumlInterface(d);
        if (f == null) { log.log("no DUML interface (0x04/0x85) on this USB config"); return false; }
        UsbDeviceConnection c = usb.openDevice(d);
        if (c == null) { log.log("openDevice failed"); return false; }
        try {
            if (!c.claimInterface(f, true)) { log.log("claim DUML interface failed"); return false; }
            UsbEndpoint out = null, in = null;
            for (int k = 0; k < f.getEndpointCount(); k++) {
                UsbEndpoint e = f.getEndpoint(k);
                if (e.getDirection() == UsbConstants.USB_DIR_IN) in = e; else out = e;
            }
            byte[] rx = new byte[65536];
            for (int k = 0; k < 15 && c.bulkTransfer(in, rx, rx.length, 100) > 0; k++) { } // drain
            ByteArrayOutputStream got = new ByteArrayOutputStream();
            for (byte[] p : Duml.assistantHandshake()) {
                c.bulkTransfer(out, p, p.length, 2000);
                int n = c.bulkTransfer(in, rx, rx.length, 80);
                if (n > 0) got.write(rx, 0, n);
                if (got.toString().contains("</dji>")) break;
            }
            String text = got.toString().replaceAll("[^\\x20-\\x7e]", " ");
            boolean alive = text.contains("</dji>");
            log.log("handshake: " + got.size() + " B" + (alive ? "" : ", no answer (goggles still booting?)"));
            int fi = text.indexOf("formal=\"");
            if (fi >= 0) log.log("firmware " + text.substring(fi + 8, Math.min(text.length(), fi + 20)).split("\"")[0]);
            if (!alive) return false;
            byte[] en = Duml.cmd(0x2A, 0x1B, 0x2711, 0x40, 0x07, 0x64, 0x01);
            int w = c.bulkTransfer(out, en, en.length, 2000);
            log.log("root command sent; goggles USB re-connects");
            return w == en.length;
        } finally {
            c.close();
        }
    }

    // ---------------------------------------------------------------- SELinux

    private static String read32(AdbUsb adb, long addr) throws IOException {
        String v = adb.shell(String.format("/sbin/busybox devmem 0x%x 32", addr), 5000).trim();
        if (!v.matches("0x[0-9A-Fa-f]{8}")) throw new IOException("devmem read failed: " + v);
        return v.substring(2).toLowerCase();
    }

    /** Same checks as reroot-goggles.ps1: known kernel, live enforcing word, both pointers; else no write. */
    static boolean selinuxPermissive(AdbUsb adb, Log log) throws IOException {
        if ("0".equals(adb.shell("cat /sys/fs/selinux/enforce", 5000).trim())) { log.log("SELinux already permissive"); return true; }
        String kernel = adb.shell("uname -r", 5000).trim();
        String[] k = KNOWN.get(kernel);
        if (k == null) { log.log("kernel " + kernel + " is not in the verified table: NOT writing"); return false; }
        long st = Long.parseLong(k[0], 16);
        String word = read32(adb, st);
        String avc = read32(adb, st + 20) + read32(adb, st + 16);
        String ss = read32(adb, st + 28) + read32(adb, st + 24);
        if (!avc.equals(k[1]) || !ss.equals(k[2])) { log.log("selinux_state pointers mismatch: NOT writing"); return false; }
        if (!word.equals("01000100")) { log.log("unexpected enforcing word 0x" + word + ": NOT writing"); return false; }
        adb.shell(String.format("/sbin/busybox devmem 0x%x 8 0x00", st + 1), 5000);
        // the change can show in /sys/fs/selinux/enforce a moment later (2026-12-12: "did not take", then
        // permissive a second later), so read it back a few times before calling it failed
        boolean ok = false;
        for (int i = 0; i < 6 && !ok; i++) {
            if (i > 0) try { Thread.sleep(200); } catch (InterruptedException ignored) { }
            ok = "0".equals(adb.shell("cat /sys/fs/selinux/enforce", 5000).trim());
        }
        log.log(ok ? "SELinux permissive" : "SELinux write did not take");
        return ok;
    }

    // ---------------------------------------------------------------- deploy + start

    static byte[] asset(AssetManager am, String name) throws IOException {
        try (InputStream in = am.open(name)) {
            ByteArrayOutputStream o = new ByteArrayOutputStream();
            byte[] b = new byte[65536];
            int n;
            while ((n = in.read(b)) > 0) o.write(b, 0, n);
            return o.toByteArray();
        }
    }

    static void pushChecked(AdbUsb adb, byte[] bytes, String path, int mode) throws IOException {
        adb.push(bytes, path, mode);
        if (!adb.shell("md5sum " + path + " 2>/dev/null", 5000).trim().startsWith(md5(bytes)))
            throw new IOException("Could not verify " + path + " on the goggles.");
    }

    /** Copy the programs and disconnected-screen wallpaper only when their content changes. */
    static void deploy(AdbUsb adb, AssetManager am, Log log) throws IOException {
        if (!CoreUpdates.mayDeploy(adb, true, log)) return;
        adb.shell("mkdir -p " + DIR + "/flights", 5000);
        int pushed = 0;
        for (String name : FILES) {
            byte[] b = asset(am, name);
            String have = adb.shell("md5sum " + DIR + "/" + name + " 2>/dev/null", 5000).trim();
            String sum = md5(b);
            if (have.startsWith(sum)) continue;
            // An interrupted transfer or a different edition must never inherit a signed Core version.
            if (pushed == 0) CoreUpdates.clearVersion(adb);
            if (WALLPAPER.equals(name)) {
                // An interrupted transfer must leave the last usable image intact.
                String path = DIR + "/" + name, stage = path + ".android";
                adb.push(b, stage, 0100644);
                String result = adb.shell("chmod 644 " + stage + " && md5sum " + stage, 5000);
                if (!result.trim().startsWith(sum) ||
                        !adb.shell("mv -f " + stage + " " + path + " && echo OK", 5000).trim().equals("OK"))
                    throw new IOException("Could not install the goggles wallpaper. Try again.");
                log.log("Updated goggles wallpaper");
            } else {
                pushChecked(adb, b, DIR + "/" + name, 0100755);
            }
            pushed++;
        }
        if (!adb.shell("chmod 755 " + DIR + "/ghostgates " + DIR + "/ghostgates.sh " + DIR + "/g3cap " + DIR + "/g3vid.sh && echo OK",
                5000).trim().equals("OK")) throw new IOException("Could not make the goggles programs executable.");
        CoreUpdates.markInstalled(adb, am);
        log.log(pushed == 0 ? "GhostGates already up to date on the goggles" : "pushed " + pushed + " file(s) to the goggles");
    }

    /** a course file name the shell can take as it is */
    private static final java.util.regex.Pattern PLAIN_NAME = java.util.regex.Pattern.compile("[A-Za-z0-9][A-Za-z0-9._-]{0,80}\\.txt");

    /** Copy the app's course library to the goggles' courses/ folder. Of what is there already, only the courses this
     *  app sent before and no longer has are removed (deleted or renamed here); everything else stays, such as courses
     *  another GhostGates app sent. Each app lists what it sent in courses/.sent-by-<app id>. ghostgates' menu reads the
     *  folder each time it opens, and lists only the .txt files. */
    static int syncCourses(AdbUsb adb, File dir, String owner, Log log) throws IOException {
        File[] files = dir.listFiles((d, n) -> n.toLowerCase(java.util.Locale.ROOT).endsWith(".txt"));
        String list = DIR + "/courses/.sent-by-" + owner.replaceAll("[^A-Za-z0-9._-]", "_");
        String before = adb.shell("mkdir -p " + DIR + "/courses && cat " + list + " 2>/dev/null", 5000);
        java.util.Set<String> now = new java.util.TreeSet<>();
        if (files != null) for (File f : files) now.add(f.getName());
        java.util.List<String> gone = new java.util.ArrayList<>();
        for (String line : before.split("\n")) {
            String name = line.trim();
            if (PLAIN_NAME.matcher(name).matches() && !now.contains(name) && !gone.contains(name)) gone.add(name);
        }
        if (!gone.isEmpty()) adb.shell("cd " + DIR + "/courses && rm -f " + String.join(" ", gone), 5000);
        int n = 0;
        if (files != null) for (File f : files) {
            adb.push(java.nio.file.Files.readAllBytes(f.toPath()), DIR + "/courses/" + f.getName(), 0100644);
            n++;
        }
        StringBuilder sent = new StringBuilder();
        for (String name : now) if (PLAIN_NAME.matcher(name).matches()) sent.append(name).append('\n');
        adb.push(sent.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8), list, 0100644);
        String there = adb.shell("ls " + DIR + "/courses/ 2>/dev/null | grep -c '\\.txt$'", 5000).trim();
        log.log("courses: sent " + n + " to the goggles, removed " + gone.size()
                + (gone.isEmpty() ? "" : " this app had sent before (" + String.join(", ", gone) + ")")
                + "; " + there + " there now, the others left as they were");
        return n;
    }

    /** Live View can run independently of Start AR. Respect updates in both paths. */
    static void ensureLive(AdbUsb adb, AssetManager am) throws IOException {
        if (!CoreUpdates.mayDeploy(adb, false, null)) return;
        for (String name : new String[]{"g3vidhook.so", "g3vid.sh"}) {
            byte[] b = asset(am, name);
            String have = adb.shell("md5sum " + DIR + "/" + name + " 2>/dev/null", 5000).trim();
            if (have.startsWith(md5(b))) continue;
            CoreUpdates.clearVersion(adb);
            adb.shell("mkdir -p " + DIR, 5000);
            pushChecked(adb, b, DIR + "/" + name, 0100755);
            adb.shell("chmod 755 " + DIR + "/" + name, 5000);
        }
    }

    static String md5(byte[] b) {
        try {
            byte[] h = java.security.MessageDigest.getInstance("MD5").digest(b);
            StringBuilder s = new StringBuilder();
            for (byte x : h) s.append(String.format("%02x", x));
            return s.toString();
        } catch (java.security.NoSuchAlgorithmException e) {
            return "-";
        }
    }

    /** Another display program (Asymmetric's g3view / g3st3d, or ghostgates itself) running, or "" if none. */
    static String displayOwner(AdbUsb adb) throws IOException {
        return adb.shell("for p in g3view g3st3d ghostgates; do [ -n \"$(pidof $p)\" ] && echo $p; done", 5000).trim();
    }

    /** Start ghostgates.sh detached (it beeps 10 times, then draws for secs, 0 = until QUIT AR). In flight it is worked from the
     *  goggles menu (double press back); no controller button is used. */
    static void start(AdbUsb adb, int secs, Log log) throws IOException {
        // the sleep keeps this adb shell open until setsid has detached; without it adbd tears the
        // session down first and the new process dies with it
        adb.shell("cd " + DIR + "; setsid sh -c 'echo $$ > /acct/cgroup.procs; "
                + "sh ghostgates.sh " + secs
                + "' </dev/null >/dev/null 2>&1 & sleep 2", 8000);
        log.log("AR starting: 10 beeps in the goggles, then it draws "
                + (secs > 0 ? "(" + secs / 60 + " min)" : "until QUIT AR in the goggles menu"));
    }
}

