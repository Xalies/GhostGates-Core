package com.xalies.ghostgates;

import android.content.res.AssetManager;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/** Core release handoff over the app's existing, connected USB session. */
final class CoreUpdates {
    private static final String WIFI = "/data/local/tmp/goggles-wifi";
    private static final String INCOMING = WIFI + "/incoming";
    private static final String ASSETS = "core-updates";
    private static final String MARKER = Goggles.DIR + "/core.version";
    private static final String[] TOOLS = {"core.version", "wifi-panel", "wifi-row.so", "session.sh",
            "core-updater", "companion.sh"};
    private static final boolean CORE = "com.xalies.ghostgates.core".equals(BuildConfig.APPLICATION_ID);
    private static final String VERSION = BuildConfig.VERSION_NAME.replaceFirst("-debug$", "");

    static boolean available(AssetManager assets) {
        if (!CORE || BuildConfig.DEBUG) return false;
        try {
            String[] files = assets.list(ASSETS);
            return files != null && Arrays.asList(files).containsAll(Arrays.asList(TOOLS))
                    && (VERSION + "\n").equals(new String(Goggles.asset(assets, ASSETS + "/core.version"),
                    StandardCharsets.US_ASCII)) && versionCode(VERSION) > 0;
        } catch (IOException e) {
            return false;
        }
    }

    // Same three numeric fields as the Android version code. A malformed marker must not permit a downgrade.
    private static long versionCode(String version) throws IOException {
        if (!version.matches("(0|[1-9][0-9]{0,8})(\\.(0|[1-9][0-9]?)){2}") || "0.0.0".equals(version))
            throw new IOException("Invalid Core version. Check Software Updates.");
        String[] p = version.split("\\.");
        return Long.parseLong(p[0]) * 10000 + Long.parseLong(p[1]) * 100 + Long.parseLong(p[2]);
    }

    static final class Busy extends IOException {
        Busy(String why) { super(why); }
    }

    // session.sh stop is asynchronous. Wait for restore() to remove events and both stock services to return.
    private static final String GUARD = "if [ -e " + Goggles.DIR + "/core.installing ]; then echo RECOVER; exit; fi; "
            + "if [ -e " + WIFI + "/paused ] || pidof core-updater >/dev/null; then echo PAUSED; exit; fi; ";
    private static final String MENU = "if pidof wifi-panel >/dev/null; then ";
    private static final String STOP = "if ! head -n 3 /proc/display/plane | grep -q 'actually disabled'; then echo ACTIVE; exit; fi; "
            + "sh " + WIFI + "/session.sh stop || exit; "
            + "i=0; while [ -p " + WIFI + "/events ] || pidof wifi-panel >/dev/null "
            + "|| [ \"$(getprop init.svc.dji_glasses)\" != running ] || [ \"$(getprop init.svc.dji_arhome)\" != running ]; do "
            + "[ $i -lt 20 ] || exit; sleep 1; i=$((i+1)); done; ";

    /** Only a deliberate AR launch can close the Wi-Fi menu. Live View also checks before touching its two files. */
    static boolean mayDeploy(AdbUsb adb, boolean stopMenu, Goggles.Log log) throws IOException {
        String state = adb.shell(GUARD + MENU + (stopMenu ? STOP : "echo PAUSED; exit; ") + "fi; " + GUARD
                + "if [ -e " + MARKER + " ]; then v=$(cat " + MARKER + ") && echo \"VERSION $v\"; else echo NONE; fi",
                stopMenu ? 25000 : 5000).trim();
        if (state.equals("RECOVER")) throw new Busy("Open Software Updates in GhostGates Core to recover the interrupted update.");
        if (state.equals("PAUSED")) throw new Busy("Close the Wi-Fi or Software Updates menu on the goggles first.");
        if (state.equals("ACTIVE")) throw new Busy("Disconnect the aircraft before closing the Wi-Fi session.");
        if (state.equals("NONE")) return true;
        if (!state.startsWith("VERSION ")) throw new IOException("Could not confirm the goggles are ready. Try again.");
        String installed = state.substring(8);
        if (CORE && versionCode(installed) > versionCode(VERSION)) {
            if (log != null) log.log("Keeping newer Core " + installed + " on the goggles");
            return false;
        }
        return true;
    }

    static void clearVersion(AdbUsb adb) throws IOException {
        if (!adb.shell("rm -f " + MARKER + " && echo OK", 5000).trim().equals("OK"))
            throw new IOException("Could not clear the previous Core version.");
    }

    static void markInstalled(AdbUsb adb, AssetManager assets) throws IOException {
        if (!available(assets)) return;
        String stage = MARKER + ".android";
        Goggles.pushChecked(adb, Goggles.asset(assets, ASSETS + "/core.version"), stage, 0100644);
        if (!adb.shell("chmod 644 " + stage + " && mv -f " + stage + " " + MARKER + " && echo OK", 5000).trim().equals("OK"))
            throw new IOException("Could not save the Core version. Try again.");
    }

    private static String lastLine(String output) {
        String s = output.trim();
        return s.substring(s.lastIndexOf('\n') + 1);
    }

    static void open(AdbUsb adb, AssetManager assets, Goggles.Log log) throws IOException {
        if (!available(assets)) throw new IOException("This build does not include Software Updates.");
        if (!adb.shell("umask 077; mkdir -p " + INCOMING + " && chmod 700 " + INCOMING + " && echo OK",
                5000).trim().equals("OK")) throw new IOException("Could not prepare the update folder.");
        for (String name : TOOLS) {
            Goggles.pushChecked(adb, Goggles.asset(assets, ASSETS + "/" + name), INCOMING + "/" + name, 0100700);
        }
        String result = lastLine(adb.shell("sh " + INCOMING + "/companion.sh prepare", 30000));
        if (result.equals("READY")) Goggles.deploy(adb, assets, log);
        else if (!result.equals("RECOVER")) throw new IOException("Could not prepare Software Updates. " + result);
        String started = lastLine(adb.shell("sh " + WIFI + "/companion.sh start", 25000));
        if (!started.equals("OK")) throw new IOException("Could not start Software Updates. " + started);
    }
}
