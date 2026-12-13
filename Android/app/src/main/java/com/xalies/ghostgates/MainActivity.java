package com.xalies.ghostgates;

import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.DialogInterface;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.res.ColorStateList;
import android.database.Cursor;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.provider.OpenableColumns;
import android.text.InputType;
import android.util.Log;
import android.view.Gravity;
import android.view.LayoutInflater;
import android.view.View;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import androidx.activity.OnBackPressedCallback;
import androidx.activity.result.ActivityResultLauncher;
import androidx.activity.result.contract.ActivityResultContracts;
import androidx.appcompat.app.AppCompatActivity;
import androidx.core.content.ContextCompat;
import androidx.core.graphics.Insets;
import androidx.core.view.ViewCompat;
import androidx.core.view.WindowCompat;
import androidx.core.view.WindowInsetsCompat;
import androidx.core.view.WindowInsetsControllerCompat;

import com.google.android.material.dialog.MaterialAlertDialogBuilder;
import com.google.android.material.snackbar.Snackbar;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.text.DateFormat;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Date;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

import com.xalies.ghostgates.databinding.ActivityMainBinding;
import com.xalies.ghostgates.databinding.CourseRowBinding;
import com.xalies.ghostgates.databinding.MenuRowBinding;

public class MainActivity extends AppCompatActivity {
    static final String TAG = "GhostGates";
    static final String ACTION_PERM = "com.xalies.ghostgates.USB_PERMISSION";
    static final int AR_SECS = 0; // no time limit: AR runs until QUIT AR in the goggles menu (or Stop here)
    static final String CMD = Goggles.DIR + "/ghostgates cmd ";
    static final int[] LAPS = {1, 3, 5, 10};

    private ActivityMainBinding binding;
    private UsbManager usb;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private SpotterView map;
    private enum Panel { CLOSED, MENU, MODE, COURSES, GATES, RECORDS, LOGS }
    private Panel panel = Panel.CLOSED;
    private boolean fromMenu;             // the open page was reached through the menu: back goes there
    private boolean commandsAvailable, runInProgress;

    private final OnBackPressedCallback cockpitBack = new OnBackPressedCallback(false) {
        @Override public void handleOnBackPressed() {
            if (panel != Panel.CLOSED) showPanel(fromMenu ? Panel.MENU : Panel.CLOSED);
            else binding.viewSwitch.check(R.id.btn_map);
        }
    };
    private Track track;                  // the selected course of the library (Place here uses it); UI thread
    private CourseLibrary library;        // files/courses/: the courses from GhostGates PC or files, copied to the goggles
    private volatile boolean fetchingTrack;
    private ActivityResultLauncher<String[]> openTrack;
    private volatile boolean alive, busy, startAfterPermission;

    // Start AR / Stop AR (see ArState)
    private volatile ArState ar = ArState.IDLE;
    private volatile String problem;      // why the last Start AR did not work, until the next one
    private static volatile long launchedAt = -1; // static: a start goes on when the activity is made anew
    private volatile long stopAskedAt = -1;
    private long ranAt = -1;              // poll thread: ghostgates was last seen drawing
    private boolean phaseSeen;            // poll thread: these goggles do tell ghostgates.sh's phase
    private String phaseLogged = "-";

    private final Object adbLock = new Object();
    private AdbUsb adb;
    private UsbDeviceConnection conn;

    private volatile String uiMode = "free";
    private volatile int uiLaps = 3;
    private final java.util.Map<String, Integer> uiOpt = new java.util.concurrent.ConcurrentHashMap<>(); // an add-on mode's choice
    private final java.util.Map<Integer, String> chipModes = new java.util.HashMap<>(); // the add-on modes' buttons
    private boolean fillingOpts;          // the add-on mode's choices are being put up: not a choice of the user's
    private boolean pointRoute;           // the goggles fly the gates another way (an add-on's route, see Addons.Route)
    private String pollError;             // the status poll's last error, so each one is logged once
    private volatile long userChangeAt;   // a mode the user just picked wins over the goggles' for a moment
    private boolean syncing;              // the UI is being set from the goggles: don't send it back

    private final BroadcastReceiver usbRx = new BroadcastReceiver() {
        @Override public void onReceive(Context c, Intent i) {
            if (ACTION_PERM.equals(i.getAction())) {
                boolean ok = i.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false);
                log("USB permission " + (ok ? "granted" : "denied"));
                if (ok && startAfterPermission) { startAfterPermission = false; startAr(); }
            } else if (UsbManager.ACTION_USB_DEVICE_DETACHED.equals(i.getAction())) {
                closeAdb();
            }
        }
    };

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        binding = ActivityMainBinding.inflate(getLayoutInflater());
        setContentView(binding.getRoot());
        WindowInsetsControllerCompat bars = WindowCompat.getInsetsController(getWindow(), binding.getRoot());
        bars.setSystemBarsBehavior(WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        bars.hide(WindowInsetsCompat.Type.statusBars());
        getOnBackPressedDispatcher().addCallback(this, cockpitBack);
        ViewCompat.setOnApplyWindowInsetsListener(binding.getRoot(), (v, insets) -> { // Android 15 draws edge to edge
            Insets i = insets.getInsets(WindowInsetsCompat.Type.systemBars() | WindowInsetsCompat.Type.displayCutout());
            v.setPadding(i.left, i.top, i.right, i.bottom);
            return WindowInsetsCompat.CONSUMED;
        });
        usb = (UsbManager) getSystemService(USB_SERVICE);

        map = new SpotterView(this);
        binding.contentArea.addView(map, 0, new FrameLayout.LayoutParams(-1, -1));
        liveHere = new LiveView(this);
        liveHere.setVisibility(View.GONE);
        binding.contentArea.addView(liveHere, 1, new FrameLayout.LayoutParams(-1, -1));

        binding.btnStart.setOnClickListener(v -> startAr());
        binding.btnStop.setOnClickListener(v -> {
            stopAskedAt = SystemClock.uptimeMillis();
            binding.btnStop.setEnabled(false);
            binding.btnStop.setText(R.string.stopping);
            run("kill $(pidof ghostgates) 2>/dev/null; echo stop sent");
        });
        binding.btnDropHere.setOnClickListener(v -> run(CMD + "drop 0"));
        binding.btnDrop15.setOnClickListener(v -> run(CMD + "drop 15"));
        binding.btnClear.setOnClickListener(v -> new MaterialAlertDialogBuilder(this)
                .setTitle(R.string.clear_course_title)
                .setMessage(R.string.clear_course_msg)
                .setNegativeButton(R.string.cancel, null)
                .setPositiveButton(R.string.clear_course, (d, w) -> run(CMD + "clear"))
                .show());
        binding.btnRunStart.setOnClickListener(v -> run(CMD + "start"));
        binding.btnRunAbort.setOnClickListener(v -> run(CMD + "abort"));
        binding.btnMenu.setOnClickListener(v -> showPanel(panel == Panel.MENU ? Panel.CLOSED : Panel.MENU));
        binding.btnCourses.setOnClickListener(v -> {
            boolean open = panel == Panel.COURSES;
            fromMenu = false;
            showPanel(open ? Panel.CLOSED : Panel.COURSES);
        });
        menuRow(binding.menuMode, R.string.setup_panel_title, Panel.MODE);
        menuRow(binding.menuCourses, R.string.section_courses, Panel.COURSES);
        menuRow(binding.menuGates, R.string.section_course, Panel.GATES);
        menuRow(binding.menuRecords, R.string.section_records, Panel.RECORDS);
        menuRow(binding.menuLogs, R.string.log, Panel.LOGS);
        binding.btnPanelBack.setOnClickListener(v -> showPanel(Panel.MENU));
        binding.btnPanelClose.setOnClickListener(v -> showPanel(Panel.CLOSED));
        binding.panelOutside.setOnClickListener(v -> showPanel(Panel.CLOSED));
        binding.btnResetRecords.setOnClickListener(v -> new MaterialAlertDialogBuilder(this)
                .setTitle(R.string.reset_records_title)
                .setMessage(R.string.reset_records_msg)
                .setNegativeButton(R.string.cancel, null)
                .setPositiveButton(R.string.reset_records, (d, w) -> { run(CMD + "resetbest"); resultsDirty = true; })
                .show());

        for (Addons.Mode am : Addons.MODES) { // the add-on modes' buttons, after the Core ones
            com.google.android.material.chip.Chip chip = (com.google.android.material.chip.Chip)
                    getLayoutInflater().inflate(R.layout.mode_chip, binding.modeGroup, false);
            chip.setId(View.generateViewId());
            chip.setText(am.label);
            chipModes.put(chip.getId(), am.id);
            binding.modeGroup.addView(chip);
        }
        binding.modeGroup.setOnCheckedStateChangeListener((g, ids) -> {
            if (ids.isEmpty()) return;
            String m = modeForChip(ids.get(0));
            uiMode = m;
            showMode(m);
            if (syncing) return;
            userChangeAt = SystemClock.uptimeMillis();
            if (commandsAvailable) sendMode();
        });
        binding.lapsGroup.addOnButtonCheckedListener((g, id, checked) -> {
            if (!checked) return;
            for (int i = 0; i < LAPS.length; i++) if (lapButtons()[i].getId() == id) uiLaps = LAPS[i];
            if (syncing) return;
            userChangeAt = SystemClock.uptimeMillis();
            if (commandsAvailable && "race".equals(uiMode)) sendMode();
        });
        binding.optGroup.setOnCheckedStateChangeListener((g, ids) -> {
            if (ids.isEmpty() || fillingOpts) return;
            uiOpt.put(uiMode, g.indexOfChild(g.findViewById(ids.get(0))));
            if (syncing) return;
            updateMenu();
            userChangeAt = SystemClock.uptimeMillis();
            if (commandsAvailable) sendMode();
        });
        showMode(uiMode);
        showResults(new ArrayList<>());

        openTrack = registerForActivityResult(new ActivityResultContracts.OpenDocument(), uri -> {
            if (uri != null) importTrack(uri);
        });
        binding.btnTrackFetch.setOnClickListener(v -> fetchTrack(prefs().getString("pc_host", null), Fetch.ASKED));
        binding.messageCard.setOnClickListener(v -> { if (cardState == ArState.RUNNING) hideCard.run(); });
        binding.btnTrackUndo.setOnClickListener(v -> undoUpdate());
        binding.btnTrackOpen.setOnClickListener(v -> openTrack.launch(new String[] {"text/plain", "application/octet-stream"}));
        binding.btnTrackPlace.setOnClickListener(v -> confirmPlace());
        binding.btnTrackSend.setOnClickListener(v -> sendCourses());
        library = new CourseLibrary(getFilesDir());
        loadSavedTrack();
        if (b == null) handleIncoming(getIntent());

        android.hardware.display.DisplayManager dm =
                (android.hardware.display.DisplayManager) getSystemService(DISPLAY_SERVICE);
        android.view.Display[] pres = dm.getDisplays(
                android.hardware.display.DisplayManager.DISPLAY_CATEGORY_PRESENTATION);
        secondScreen = pres.length > 0 ? pres[0] : null;
        if (secondScreen != null) binding.btnLive.setVisibility(View.GONE);
        binding.viewSwitch.addOnButtonCheckedListener((g, id, checked) -> {
            if (checked) setLiveHere(id == R.id.btn_live);
        });

        IntentFilter f = new IntentFilter(ACTION_PERM);
        f.addAction(UsbManager.ACTION_USB_DEVICE_DETACHED);
        ContextCompat.registerReceiver(this, usbRx, f, ContextCompat.RECEIVER_NOT_EXPORTED);
    }

    @Override protected void onResume() {
        super.onResume();
        alive = true;
        new Thread(this::pollLoop, "gg-poll").start();
        ui.removeCallbacks(pcCheck);
        ui.post(pcCheck);
        if (secondScreen != null) {
            presentation = new android.app.Presentation(this, secondScreen);
            liveSecond = new LiveView(presentation.getContext());
            presentation.setContentView(liveSecond);
            try {
                presentation.show();
                startLive(liveSecond);
            } catch (WindowManager.InvalidDisplayException e) {
                log("second screen not available: " + e.getMessage());
                presentation = null;
                secondScreen = null;
                binding.btnLive.setVisibility(View.VISIBLE);
            }
        } else if (liveHere != null && liveHere.getVisibility() == View.VISIBLE) {
            startLive(liveHere);
        }
    }

    // ---------------------------------------------------------------- modes

    private String modeForChip(int id) {
        if (id == R.id.mode_train) return "train";
        if (id == R.id.mode_race) return "race";
        if (id == R.id.mode_rings) return "rings";
        String m = chipModes.get(id);
        return m != null ? m : "free";
    }

    private int chipForMode(String m) {
        switch (m) {
            case "train": return R.id.mode_train;
            case "race": return R.id.mode_race;
            case "rings": return R.id.mode_rings;
            default:
                for (java.util.Map.Entry<Integer, String> e : chipModes.entrySet()) if (e.getValue().equals(m)) return e.getKey();
                return R.id.mode_free;
        }
    }

    /** an add-on mode's choice (index in its list) */
    private int opt(String m) {
        Addons.Mode am = Addons.mode(m);
        Integer o = uiOpt.get(m);
        return o != null ? o : am != null ? am.defaultOpt() : 0;
    }

    private View[] lapButtons() {
        return new View[] {binding.laps1, binding.laps3, binding.laps5, binding.laps10};
    }

    /** Controls for the selected mode. */
    private void showMode(String m) {
        Addons.Mode am = Addons.mode(m);
        int desc;
        switch (m) {
            case "train": desc = R.string.desc_train; break;
            case "race": desc = R.string.desc_race; break;
            case "rings": desc = R.string.desc_rings; break;
            default: desc = am != null ? am.desc : R.string.desc_free; break;
        }
        boolean train = m.equals("train"), race = m.equals("race");
        // no controller button is used (the RC buttons all do something else); the goggles menu is the in-flight control
        binding.modeDesc.setText(getString(desc) + (race && Addons.route != null ? Addons.route.raceNote() : ""));
        binding.runHint.setText(R.string.run_hint);
        binding.raceOpts.setVisibility(race && !pointRoute ? View.VISIBLE : View.GONE);
        showOpts(am);
        binding.btnRunStart.setText(train ? R.string.reset_lap : R.string.start_run);
        binding.btnRunAbort.setVisibility(train ? View.GONE : View.VISIBLE);
        updateSessionControls();
        updateMenu();
    }

    /** an add-on mode's own list (shapes, levels...) as buttons under the modes */
    private void showOpts(Addons.Mode am) {
        String[] labels = am != null ? am.optLabels() : new String[0];
        binding.optGroup.setVisibility(labels.length > 0 ? View.VISIBLE : View.GONE);
        fillingOpts = true;
        binding.optGroup.removeAllViews();
        binding.optGroup.setContentDescription(am != null ? am.optSection() : "");
        for (String l : labels) {
            View chip = getLayoutInflater().inflate(R.layout.mode_chip, binding.optGroup, false);
            chip.setId(View.generateViewId());
            ((TextView) chip).setText(l);
            binding.optGroup.addView(chip);
        }
        if (labels.length > 0) binding.optGroup.check(binding.optGroup.getChildAt(Math.min(opt(am.id), labels.length - 1)).getId());
        fillingOpts = false;
    }

    private void sendMode() {
        String m = uiMode;
        Addons.Mode am = Addons.mode(m);
        String[] ids = am != null ? am.optIds() : new String[0];
        int o = opt(m);
        run(CMD + "mode " + m + ("race".equals(m) ? " " + uiLaps : o >= 0 && o < ids.length ? " " + ids[o] : ""));
    }

    // ---------------------------------------------------------------- live view

    private android.view.Display secondScreen;
    private android.app.Presentation presentation;
    private LiveView liveHere, liveSecond;
    private volatile int liveGen;

    private void setLiveHere(boolean on) {
        showPanel(Panel.CLOSED);
        if (on == (liveHere.getVisibility() == View.VISIBLE)) return;
        liveHere.setVisibility(on ? View.VISIBLE : View.GONE);
        map.setVisibility(on ? View.GONE : View.VISIBLE);
        cockpitBack.setEnabled(on);
        if (on) startLive(liveHere); else stopLive();
    }

    private void startLive(LiveView v) {
        final int gen = ++liveGen;
        new Thread(() -> liveLoop(v, gen), "gg-live").start();
    }

    private void stopLive() { liveGen++; }

    /** The video hook is not running (live view waits for AR start, see ghostgates.sh). */
    private static final class NoHook extends Exception { }
    private boolean noHookLogged;

    private void liveLoop(LiveView v, int gen) {
        while (alive && gen == liveGen) {
            if (usbState() != Usb.ADB) {
                v.clear();
                v.setNote(usbState() == Usb.NONE ? "Connect your goggles to watch their feed." : "Start AR to enable the goggles feed.");
                sleepMs(1000);
                continue;
            }
            AdbUsb.Stream s = null;
            final boolean[] ended = {false};
            try {
                v.setLog(this::log);
                synchronized (adbLock) {
                    sh("true", 3000);
                    Goggles.ensure(adb, getAssets(), "g3vidhook.so");
                    Goggles.ensure(adb, getAssets(), "g3vid.sh");
                    // Only ghostgates.sh turns the video hook on, at AR start, and it stays on. Starting it here could
                    // blank the goggles' video for ~2 s mid-flight, so live view just waits for it.
                    String st = sh("sh " + Goggles.DIR + "/g3vid.sh status", 5000);
                    if (!st.contains("hooked '") || st.contains("hooked ''")) {
                        if (!noHookLogged) { log("live: video hook not running (" + st.trim().replace('\n', ' ') + "); start AR to turn it on"); noHookLogged = true; }
                        v.clear();
                        v.setNote("Start AR to turn on live view. It restarts the goggles' video once (about 2 s), so do it before take-off.");
                        throw new NoHook();
                    }
                    noHookLogged = false;
                    v.setNote("Waiting for the drone's video…");
                    v.clear();
                    s = adb.listen("tcp:43211", d -> {
                        if (d == null) ended[0] = true; else v.feed(d);
                    });
                    log("live: connected to the video hook");
                }
                while (alive && gen == liveGen && !ended[0]) {
                    synchronized (adbLock) {
                        if (adb == null) break;
                        adb.pump(200);
                    }
                    sleepMs(1);
                }
            } catch (NoHook e) {
                sleepMs(2000);
            } catch (java.io.IOException e) {
                String m = String.valueOf(e.getMessage());
                if (m.startsWith("tcp:43211") && m.contains("refused")) {
                    // the hook serves frames once DJI's decoder has started: the drone is not linked yet
                    v.clear();
                    v.setNote("Waiting for the drone's video. Is the drone on and linked?");
                    sleepMs(2000);
                } else {
                    log("live: " + m);
                    v.setNote("Live view: " + m);
                    closeAdb();
                    sleepMs(1000);
                }
            } catch (Exception e) {
                log("live: " + e);
                v.setNote("Live view: " + e.getMessage());
                closeAdb();
                sleepMs(1000);
            } finally {
                synchronized (adbLock) { if (adb != null && s != null) adb.unlisten(s); }
            }
            if (ended[0]) sleepMs(500);
        }
        v.clear();
    }

    private static void sleepMs(long ms) {
        try { Thread.sleep(ms); } catch (InterruptedException ignored) { }
    }

    @Override protected void onPause() {
        alive = false;
        ui.removeCallbacks(pcCheck);
        stopLive();
        if (presentation != null) { presentation.dismiss(); presentation = null; }
        super.onPause();
    }

    @Override protected void onDestroy() {
        alive = false;
        unregisterReceiver(usbRx);
        closeAdb();
        super.onDestroy();
    }

    // ---------------------------------------------------------------- goggles connection

    private enum Usb { NONE, NO_PERMISSION, STOCK, ADB }

    private Usb usbState() {
        if (usb == null) return Usb.NONE;
        UsbDevice d = Goggles.find(usb);
        if (d == null) return Usb.NONE;
        if (!usb.hasPermission(d)) return Usb.NO_PERMISSION;
        return AdbUsb.findAdbInterface(d) == null ? Usb.STOCK : Usb.ADB;
    }

    private String sh(String cmd, int timeoutMs) throws Exception {
        synchronized (adbLock) {
            if (adb == null) {
                UsbDevice d = Goggles.find(usb);
                if (d == null || !usb.hasPermission(d) || AdbUsb.findAdbInterface(d) == null)
                    throw new java.io.IOException("goggles not ready");
                conn = usb.openDevice(d);
                if (conn == null) throw new java.io.IOException("openDevice failed");
                adb = new AdbUsb(conn, AdbUsb.findAdbInterface(d));
                adb.tracer = this::log;   // adb-level events (reconnects, bad headers, pushes) go to the log
                try { adb.connect(); } catch (Exception e) { closeAdb(); throw e; }
            }
            try { return adb.shell(cmd, timeoutMs); }
            catch (Exception e) { closeAdb(); throw e; }
        }
    }

    private void closeAdb() {
        synchronized (adbLock) {
            if (adb != null) adb.close();
            if (conn != null) conn.close();
            adb = null;
            conn = null;
        }
    }

    private volatile boolean resultsDirty = true;

    private void pollLoop() {
        boolean wasRunning = false, hadDone = false;
        String phase = "-";               // the last answer (see ArState.QUERY), kept while the goggles do not answer
        long failingSince = -1;           // the goggles' adb does not answer (a busy moment, or worse)
        int n = 0;
        while (alive) {
            String line, status = "", chip;
            int chipColor;
            boolean running = false, answered = true;
            List<String> results = null;
            Usb state = usbState();
            switch (state) {
                case NONE: {
                    line = getString(R.string.connect_instruction);
                    chip = getString(R.string.not_connected);
                    chipColor = R.color.bg_card;
                    StringBuilder otherUsb = new StringBuilder();
                    if (usb != null) {
                        for (UsbDevice device : usb.getDeviceList().values()) {
                            otherUsb.append(String.format(Locale.US, " [%04X:%04X]", device.getVendorId(), device.getProductId()));
                        }
                    }
                    if (otherUsb.length() > 0) line += " USB" + otherUsb;
                    if (wasRunning) results = Collections.emptyList();
                    if (launchedAt >= 0) answered = false; // a USB hiccup during the start: see below
                    break;
                }
                case NO_PERMISSION:
                    line = "Goggles found. Allow USB access to go on.";
                    chip = "USB access";
                    chipColor = R.color.accent_amber;
                    break;
                case STOCK:
                    line = "Start AR roots the goggles first (until they restart).";
                    chip = "Connected";
                    chipColor = R.color.accent_blue;
                    break;
                default:
                    try {
                        String out = sh(ArState.QUERY + "cat " + Goggles.DIR + "/status.txt 2>/dev/null", 3000);
                        String[] parts = out.split("\n", 3);
                        running = parts[0].trim().equals("RUN");
                        phase = parts.length > 1 ? parts[1].trim() : "-";
                        status = parts.length > 2 ? parts[2] : "";
                        line = "Ready to start AR.";
                        chip = "Connected";
                        chipColor = R.color.accent_blue;
                        boolean done = status.contains("\nX ");
                        if (resultsDirty || n % 10 == 0 || (done && !hadDone)) {
                            results = lines(sh("tail -n 8 " + Goggles.DIR + "/results.txt 2>/dev/null", 3000));
                            resultsDirty = false;
                        }
                        hadDone = done;
                        if (pollError != null) log("status poll OK again");
                        pollError = null;
                    } catch (Exception e) {
                        answered = false;
                        line = "Goggles: " + e.getMessage();
                        chip = "Error";
                        chipColor = R.color.accent_red;
                        if (!line.equals(pollError)) log("status poll failed: " + e.getMessage()); // once per new error
                        pollError = line;
                    }
            }
            if (state != Usb.ADB && answered) phase = "-";
            if (answered) failingSince = -1;
            else if (failingSince < 0) failingSince = SystemClock.uptimeMillis();
            // one unanswered look says nothing about AR: what it was still holds for a few seconds
            final ArState now = !answered && !busy && SystemClock.uptimeMillis() - failingSince < 8000 ? ar : arState(running, phase, answered, state);
            if (now == ArState.RUNNING && !wasRunning && state == Usb.ADB && !"free".equals(uiMode)) sendMode(); // ghostgates starts in free
            wasRunning = now == ArState.RUNNING;
            switch (now) {
                case STARTING:
                    line = ""; // the card says it
                    chip = getString(R.string.starting);
                    chipColor = R.color.status_busy;
                    break;
                case STOPPING:
                    line = "";
                    chip = getString(R.string.stopping);
                    chipColor = R.color.status_busy;
                    break;
                case RUNNING:
                    if (!answered) break;
                    line = "";
                    chip = "AR running";
                    chipColor = R.color.accent_green;
                    break;
                default:
                    if (problem != null && state != Usb.NO_PERMISSION) {
                        line = getString(R.string.start_failed, problem);
                        chip = "Not started";
                        chipColor = R.color.accent_red;
                    }
            }
            if (now != ArState.RUNNING) status = ""; // a file left from an earlier run: its gates are not out now
            final String l = line, c = chip, st = status;
            final int cc = chipColor;
            final List<String> res = results;
            ui.post(() -> {
                if (!l.contentEquals(binding.statusText.getText())) binding.statusText.setText(l);
                showCard(now);
                binding.connChip.setText(c);
                // the button already says Starting… or Stopping…; the steps get the room
                binding.connChip.setVisibility(now == ArState.STARTING || now == ArState.STOPPING ? View.GONE : View.VISIBLE);
                binding.connChip.setChipBackgroundColor(ColorStateList.valueOf(ContextCompat.getColor(this, cc)));
                applyStatus(st);
                applyConnectionControls(state, now);
                updateMenu();
                if (res != null) showResults(res);
            });
            map.setStatus(status, now == ArState.STARTING || now == ArState.STOPPING ? "" : state == Usb.NONE ? "Waiting for goggles" : "AR is not running");
            n++;
            sleepMs(500);
        }
        closeAdb();
    }

    /** where AR is now; keeps {@link #ar} and the launch and stop times up to date (poll thread) */
    private ArState arState(boolean running, String phaseLine, boolean answered, Usb usbNow) {
        long t = SystemClock.uptimeMillis();
        ArState before = ar;
        long launched = launchedAt, stopped = stopAskedAt;
        long up = launched < 0 ? -1 : t - launched, down = stopped < 0 ? -1 : t - stopped;
        if (running) ranAt = t;
        boolean recent = up >= 0 && up < ArState.START_MS || ranAt >= 0 && t - ranAt < ArState.STOP_MS;
        String phase = answered ? ArState.phase(phaseLine, recent) : "-";
        if (!"-".equals(phase)) phaseSeen = true;
        boolean launching = up >= 0 && usbNow == Usb.ADB
                && (up < ArState.LAUNCH_MS || up < ArState.START_MS && (!phaseSeen || !answered));
        boolean stopping = down >= 0 && down < ArState.STOP_MS && (running || !phaseSeen);
        ArState now = ArState.of(busy, running, phase, before, launching, stopping);
        if (!phase.equals(phaseLogged)) {
            log("goggles: ghostgates.sh phase " + phase + (answered ? " (\"" + (phaseLine.startsWith("-") ? "-" : phaseLine) + "\")" : " (no answer)"));
            phaseLogged = phase;
        }
        if (now != before) log("AR " + before + " -> " + now + (up >= 0 ? String.format(Locale.US, " %.1f s after the launch", up / 1000f) : "")
                + " (phase " + phase + ", ghostgates " + (running ? "draws" : "does not draw") + ")");
        if (ArState.failed(before, now, launched >= 0) && usbState() == Usb.ADB) {
            problem = "open Logs in the menu to see why.";
            try { log("AR ended before it was up; the goggles' log ends with:\n" + sh("tail -n 12 " + Goggles.DIR + "/ghostgates.log 2>/dev/null", 3000).trim()); }
            catch (Exception e) { log("AR ended before it was up (the goggles' log could not be read: " + e.getMessage() + ")"); }
        }
        if (now != ArState.STARTING) launchedAt = -1;
        if (now == ArState.IDLE || now == ArState.STARTING) stopAskedAt = -1;
        if (now == ArState.RUNNING) problem = null;
        ar = now;
        return now;
    }

    private ArState cardState = ArState.IDLE;

    /** the card in the middle of the screen: one message while AR starts or stops, and one when it is on */
    private void showCard(ArState now) {
        if (now == cardState) return;
        boolean cameUp = now == ArState.RUNNING && cardState == ArState.STARTING;
        cardState = now;
        ui.removeCallbacks(hideCard);
        if (now == ArState.STARTING || now == ArState.STOPPING || cameUp) {
            boolean start = now == ArState.STARTING;
            binding.cardTitle.setText(cameUp ? R.string.ar_on : start ? R.string.starting_ar : R.string.stopping_ar);
            binding.cardNote.setText(cameUp ? R.string.ar_on_note : start ? R.string.starting_note : R.string.stopping_note);
            binding.messageCard.setVisibility(View.VISIBLE);
            if (cameUp) ui.postDelayed(hideCard, 15000); // or tapped away
        } else {
            hideCard.run();
        }
    }

    private final Runnable hideCard = () -> binding.messageCard.setVisibility(View.GONE);

    private static List<String> lines(String s) {
        List<String> out = new ArrayList<>();
        if (s != null) for (String x : s.split("\n")) if (!x.trim().isEmpty()) out.add(x.trim());
        return out;
    }

    // ---------------------------------------------------------------- status and records on screen

    static String fmtTime(float s) {
        if (s < 0) return "-:--.-";
        int m = (int) (s / 60);
        return String.format(Locale.US, "%d:%04.1f", m, s - 60 * m);
    }

    static String fmtScore(String mode, float v) {
        Addons.Mode am = Addons.mode(mode);
        if (am != null) return am.fmtScore(v);
        return "rings".equals(mode) ? Math.round(v) + (Math.round(v) == 1 ? " ring" : " rings") : fmtTime(v);
    }

    static String modeLabel(String m) {
        switch (m) {
            case "train": return "Training";
            case "race": return "Race";
            case "rings": return "Rings";
            default: {
                Addons.Mode am = Addons.mode(m);
                return am != null ? am.label : "Free fly";
            }
        }
    }

    /** after the mode's name: the race's laps (or its route), an add-on mode's choice */
    private String modeDetail(String m, int n) {
        if ("race".equals(m)) return " · " + (pointRoute ? Addons.route.raceDetail() : n + (n == 1 ? " lap" : " laps"));
        Addons.Mode am = Addons.mode(m);
        return am != null ? am.detail(n - 1) : "";
    }

    /** The goggles' status file: course size, the mode's record, and the goggles' mode if it changed. */
    private void applyStatus(String status) {
        String mode = null;
        int run = 0, laps = 0, gates = 0;
        float best = -1;
        boolean point = false;
        for (String ln : status.split("\n")) {
            String[] f = ln.trim().split("\\s+");
            try {
                switch (f[0]) {
                    case "M": mode = f[1]; run = Integer.parseInt(f[2]); laps = Integer.parseInt(f[3]); break;
                    case "G": gates++; break;
                    case "V": point = Addons.route != null && "point".equals(f[1]); break;
                    case "B": best = Float.parseFloat(f[1]); break;
                    default: break;
                }
            } catch (RuntimeException ignored) { }
        }
        gatesOut = gates;
        if (pointRoute != point) {
            pointRoute = point;
            showMode(uiMode);
        }
        binding.courseInfo.setText(gates == 0 ? "No gates out on the goggles." : gates == 1 ? "1 gate out on the goggles." : gates + " gates out on the goggles.");
        boolean settled = SystemClock.uptimeMillis() - userChangeAt > 3000;
        if (mode != null && settled) {
            syncing = true;
            if (!mode.equals(uiMode)) binding.modeGroup.check(chipForMode(mode));
            Addons.Mode am = Addons.mode(mode);
            if (am != null && laps >= 1 && laps <= am.optIds().length && laps - 1 != opt(mode)) {
                uiOpt.put(mode, laps - 1);
                if (mode.equals(uiMode)) showOpts(am);
            }
            if ("race".equals(mode) && !point && laps != uiLaps)
                for (int i = 0; i < LAPS.length; i++) if (LAPS[i] == laps) binding.lapsGroup.check(lapButtons()[i].getId());
            syncing = false;
        }
        String m = uiMode;
        int rl = mode != null && laps > 0 ? laps : uiLaps;
        Addons.Mode am = Addons.mode(m);
        String label = m.equals("free") || m.equals("train") ? "Best lap" : m.equals("race") ? "Record, " + rl + (rl == 1 ? " lap" : " laps")
                : am != null ? am.record(opt(m)) : "Best";
        String routeLabel = point ? Addons.route.record(m) : null;
        if (routeLabel != null) label = routeLabel;
        binding.pbText.setText(label + ": " + (best > 0 ? fmtScore(m, best) : "–"));
        boolean going = run == 1 || run == 2;
        runInProgress = going;
        if (!m.equals("train")) binding.btnRunStart.setText(going ? R.string.restart_run : R.string.start_run);
    }

    private void applyConnectionControls(Usb state, ArState now) {
        boolean running = now == ArState.RUNNING, starting = now == ArState.STARTING, stopping = now == ArState.STOPPING;
        commandsAvailable = running;
        // one button at a time, and never Start AR while AR is on its way up or down
        binding.btnStart.setVisibility(running || stopping ? View.GONE : View.VISIBLE);
        binding.btnStart.setEnabled(now == ArState.IDLE && state != Usb.NONE);
        binding.btnStart.setText(starting ? R.string.starting : state == Usb.NO_PERMISSION ? R.string.usb_access : R.string.start_ar);
        binding.btnStop.setVisibility(running || stopping ? View.VISIBLE : View.GONE);
        binding.btnStop.setEnabled(running);
        binding.btnStop.setText(stopping ? R.string.stopping : R.string.stop_ar);
        binding.arProgress.setVisibility(starting || stopping ? View.VISIBLE : View.GONE);
        binding.btnTrackSend.setVisibility(running ? View.VISIBLE : View.GONE);
        binding.btnTrackSend.setEnabled(!sending);
        updateSessionControls();
    }

    private void updateSessionControls() {
        boolean courseMode = "free".equals(uiMode) || "train".equals(uiMode) || "race".equals(uiMode);
        binding.btnDropHere.setEnabled(commandsAvailable && courseMode);
        binding.btnDrop15.setEnabled(commandsAvailable && courseMode);
        binding.btnClear.setEnabled(commandsAvailable && courseMode);
        binding.btnTrackPlace.setVisibility(commandsAvailable && courseMode && track != null ? View.VISIBLE : View.GONE);
        boolean runs = commandsAvailable && !"free".equals(uiMode);
        binding.runControls.setVisibility(runs ? View.VISIBLE : View.GONE);
        binding.btnCourses.setVisibility(runs ? View.GONE : View.VISIBLE); // the run needs the room
        binding.btnResetRecords.setEnabled(commandsAvailable);
        binding.btnRunStart.setEnabled(commandsAvailable);
        binding.btnRunAbort.setEnabled(commandsAvailable && runInProgress);
    }

    /** results.txt lines, oldest first: session mode score best top_kmh n x1..xn */
    private void showResults(List<String> res) {
        LinearLayout list = binding.resultsList;
        list.removeAllViews();
        List<String> rows = new ArrayList<>(res);
        Collections.reverse(rows);
        String[] mon = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        int shown = 0;
        for (String r : rows) {
            String[] f = r.split("\\s+");
            if (f.length < 6) continue;
            try {
                String when = f[0];
                if (when.length() >= 13) {
                    int mo = Integer.parseInt(when.substring(4, 6));
                    when = when.substring(6, 8) + " " + mon[Math.max(0, Math.min(11, mo - 1))] + " "
                            + when.substring(9, 11) + ":" + when.substring(11, 13);
                }
                Addons.Mode am = Addons.mode(f[1]);
                String label = modeLabel(f[1]) + ("race".equals(f[1]) ? " · " + f[5] + (f[5].equals("1") ? " lap" : " laps")
                        : am != null ? am.detail(Integer.parseInt(f[5]) - 1) : "");
                boolean pb = "1".equals(f[3]);
                list.addView(resultRow(when + "   " + label, fmtScore(f[1], Float.parseFloat(f[2])) + (pb ? "  ★" : ""), pb));
                if (++shown == 6) break;
            } catch (RuntimeException ignored) { }
        }
        if (shown == 0) {
            TextView t = new TextView(this);
            t.setText(R.string.no_results);
            t.setTextColor(ContextCompat.getColor(this, R.color.text_muted));
            t.setTextSize(13);
            list.addView(t);
        }
    }

    private View resultRow(String left, String right, boolean pb) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setPadding(0, 6, 0, 6);
        TextView a = new TextView(this), b = new TextView(this);
        a.setText(left);
        a.setTextSize(13);
        a.setTextColor(ContextCompat.getColor(this, R.color.text_secondary));
        b.setText(right);
        b.setTextSize(14);
        b.setGravity(Gravity.END);
        b.setTextColor(ContextCompat.getColor(this, pb ? R.color.hold_amber : R.color.text_primary));
        row.addView(a, new LinearLayout.LayoutParams(0, -2, 1));
        row.addView(b, new LinearLayout.LayoutParams(-2, -2));
        return row;
    }

    // ---------------------------------------------------------------- actions

    /** one step of Start AR, for the log (steps 5 to 8 are ghostgates.sh's phases) */
    private void stage(int step, String text) {
        log("Step " + step + " of 8 · " + text);
    }

    /** Start AR gave up: the reason stays in the bar until the next start */
    private void startFailed(String why) {
        problem = why;
        log("AR did not start: " + why);
    }

    private void startAr() {
        if (busy || ar == ArState.STARTING) { log("already starting"); return; }
        UsbDevice d = Goggles.find(usb);
        if (d == null) { log("Goggles not found on USB"); return; }
        problem = null;
        if (!usb.hasPermission(d)) { askPermission(d, true); return; }
        launchedAt = -1;
        busy = true;
        ar = ArState.STARTING;
        log("Start AR tapped");
        showCard(ArState.STARTING);
        applyConnectionControls(usbState(), ArState.STARTING); // at once, not at the next look
        new Thread(() -> {
            try {
                UsbDevice g = d;
                if (AdbUsb.findAdbInterface(g) == null) {
                    stage(1, "Rooting the goggles; they reconnect");
                    closeAdb();
                    if (!Goggles.sendRoot(usb, g, this::log)) {
                        startFailed("the goggles did not answer. Are they fully on? Try again in a moment.");
                        return;
                    }
                    g = null;
                    for (int i = 0; i < 40 && g == null; i++) {
                        Thread.sleep(500);
                        UsbDevice n = Goggles.find(usb);
                        if (n != null && AdbUsb.findAdbInterface(n) != null) g = n;
                    }
                    if (g == null) { startFailed("the goggles did not reconnect within 20 s. Unplug them, plug them in again and retry."); return; }
                    if (!usb.hasPermission(g)) { askPermission(g, true); return; }
                    log("goggles back in root adb mode");
                } else {
                    stage(1, "Connecting to the goggles");
                    log("goggles already rooted");
                }
                String owner = sh("for p in g3view g3st3d g3ar ghostgates; do [ -n \"$(pidof $p)\" ] && echo $p; done", 5000).trim();
                if (!owner.isEmpty()) {
                    if (owner.contains("ghostgates")) log("AR is already running");
                    else startFailed(owner.replace('\n', ' ') + " is using the goggles' display.");
                    return;
                }
                String[] at = sh(ArState.QUERY, 5000).split("\n");
                if (at.length > 1 && !"-".equals(ArState.phase(at[1], false))) {
                    log("ghostgates.sh is already at work on the goggles: not starting a second one");
                    return;
                }
                stage(2, "Preparing the goggles"); // SELinux
                boolean ok;
                synchronized (adbLock) { sh("true", 3000); ok = Goggles.selinuxPermissive(adb, this::log); }
                if (!ok) { startFailed("SELinux could not be set on this firmware. See the log."); return; }
                stage(3, "Copying AR and your courses");
                synchronized (adbLock) {
                    Goggles.deploy(adb, getAssets(), this::log);
                    toSend = false;
                    Goggles.syncCourses(adb, library.dir(), getPackageName(), this::log);
                }
                stage(4, "Launching AR");
                launchedAt = SystemClock.uptimeMillis();
                synchronized (adbLock) { Goggles.start(adb, AR_SECS, this::log); }
            } catch (Exception e) {
                launchedAt = -1;
                startFailed(e.getMessage() != null ? e.getMessage() : e.toString());
                closeAdb();
            } finally {
                busy = false;
            }
        }, "gg-start").start();
    }

    private void askPermission(UsbDevice d, boolean thenStart) {
        startAfterPermission = thenStart;
        Intent pi = new Intent(ACTION_PERM).setPackage(getPackageName());
        usb.requestPermission(d, PendingIntent.getBroadcast(this, 0, pi, PendingIntent.FLAG_MUTABLE));
        log("Allow USB access on the dialog");
    }

    private void run(String cmd) {
        if (usbState() != Usb.ADB) { log("goggles not ready (not rooted or not connected)"); return; }
        new Thread(() -> {
            try { String o = sh(cmd, 15000).trim(); log(o.isEmpty() ? "ok" : o); }
            catch (Exception e) { log("ERROR: " + e.getMessage()); }
        }, "gg-cmd").start();
    }

    // ---------------------------------------------------------------- track from GhostGates PC

    private android.content.SharedPreferences prefs() { return getPreferences(MODE_PRIVATE); }

    private File trackFile() { return new File(getFilesDir(), "track.txt"); }

    @Override protected void onNewIntent(Intent i) {
        super.onNewIntent(i);
        handleIncoming(i);
    }

    /** a track file opened with, or shared to, the app */
    private void handleIncoming(Intent i) {
        if (i == null) return;
        if (Intent.ACTION_VIEW.equals(i.getAction()) && i.getData() != null) {
            importTrack(i.getData());
        } else if (Intent.ACTION_SEND.equals(i.getAction())) {
            Uri stream = i.getParcelableExtra(Intent.EXTRA_STREAM);
            String text = i.getStringExtra(Intent.EXTRA_TEXT);
            if (stream != null) importTrack(stream);
            else if (text != null) new Thread(() -> useTrack(text, "Shared track", "Shared with the app"), "gg-track").start();
            else return;
        } else {
            return;
        }
        fromMenu = false;
        showPanel(Panel.COURSES);
    }

    /** show the selected course (the first one if none is selected); the one-track file of older versions
     *  becomes the library's first course */
    private void loadSavedTrack() {
        File old = trackFile();
        if (old.exists()) {
            try {
                Track t = Track.parse(new String(Files.readAllBytes(old.toPath()), StandardCharsets.UTF_8), "Track");
                File f = library.add(t);
                prefs().edit().putString("course_sel", f.getName())
                        .putString("from:" + f.getName(), prefs().getString("track_from", null)).apply();
                log("courses: kept the earlier track \"" + t.name + "\" as a course");
            } catch (IOException e) {
                log("earlier track unreadable, dropped: " + e.getMessage());
            }
            if (!old.delete()) log("could not remove " + old);
        }
        List<String> bad = new ArrayList<>();
        List<CourseLibrary.Entry> all = library.list(bad);
        for (String b : bad) log("course file unreadable: " + b);
        CourseLibrary.Entry sel = library.find(prefs().getString("course_sel", null));
        if (sel == null && !all.isEmpty()) sel = all.get(0);
        showCourses(all, sel);
    }

    /** the course list: tap one to select it (Place here uses it), or its bin to remove it */
    private void showCourses(List<CourseLibrary.Entry> all, CourseLibrary.Entry sel) {
        track = sel == null ? null : sel.track;
        courseCount = all.size();
        binding.courseList.removeAllViews();
        for (CourseLibrary.Entry e : all) {
            CourseRowBinding row = CourseRowBinding.inflate(LayoutInflater.from(this), binding.courseList, true);
            String from = prefs().getString("from:" + e.file.getName(), null);
            row.courseName.setText(e.track.name);
            row.courseDetail.setText(e.track.detail());
            row.getRoot().setSelected(sel != null && e.file.equals(sel.file));
            if (from != null) row.getRoot().setTooltipText(from);
            row.getRoot().setOnClickListener(v -> {
                prefs().edit().putString("course_sel", e.file.getName()).apply();
                log("course selected: " + e.track.summary());
                loadSavedTrack();
            });
            row.courseRemove.setContentDescription(getString(R.string.course_remove_named, e.track.name));
            row.courseRemove.setOnClickListener(v -> confirmRemoveCourse(e));
        }
        if (track != null) binding.btnTrackPlace.setText(getString(R.string.place_named, track.name));
        if (all.isEmpty()) binding.pcStatus.setText(R.string.track_none);
        binding.btnTrackUndo.setVisibility(library.lastReplaced() != null ? View.VISIBLE : View.GONE);
        updateSessionControls();
        updateMenu();
    }

    /** check and keep a course from the PC or a file (it becomes the selected one); any thread */
    private void useTrack(String text, String fallbackName, String from) {
        try {
            Track t = Track.parse(text, fallbackName);
            File f = library.add(t);
            prefs().edit().putString("course_sel", f.getName()).putString("from:" + f.getName(), from).apply();
            log("course: " + t.summary() + " (" + from + ", " + f.getName() + ")");
            toSend = true;
            ui.post(() -> { loadSavedTrack(); binding.pcStatus.setText(from + ": " + t.name); syncSoon(); });
        } catch (IOException e) {
            log("track not loaded: " + e.getMessage());
            ui.post(() -> binding.pcStatus.setText(getString(R.string.track_error, e.getMessage())));
        }
    }

    private void confirmRemoveCourse(CourseLibrary.Entry e) {
        new MaterialAlertDialogBuilder(this)
                .setTitle(R.string.course_delete_title)
                .setMessage(getString(prefs().contains("pc_host")
                        ? R.string.course_delete_pc_msg : R.string.course_delete_msg, e.track.name))
                .setNegativeButton(R.string.cancel, null)
                .setPositiveButton(R.string.course_delete, (d, w) -> removeCourse(e))
                .show();
    }

    /** Remove a course from the phone, and from the goggles when they are connected (else at the next AR start,
     *  which removes the courses this app sent and no longer has). Gates already laid out stay. The next sync removes it on the PC too. */
    private void removeCourse(CourseLibrary.Entry e) {
        if (!library.delete(e)) { log("course not removed: " + e.file); return; }
        prefs().edit().remove("from:" + e.file.getName()).apply();
        log("course removed: " + e.track.name);
        loadSavedTrack();
        syncSoon();
        if (usbState() == Usb.ADB && e.file.getName().matches("[a-z0-9-]+\\.txt"))
            run("rm -f " + Goggles.DIR + "/courses/" + e.file.getName() + " && echo 'removed from the goggles too: " + e.file.getName() + "'");
    }

    /** copy every course to the goggles now (AR start does it too); ghostgates' menu sees them when it next opens, and a
     *  running ghostgates brings the course it has laid out up to date if that one was edited */
    private void sendCourses() {
        if (usbState() != Usb.ADB) { log("goggles not ready (not rooted or not connected)"); return; }
        sending = true;
        binding.btnTrackSend.setEnabled(false);
        new Thread(() -> {
            try {
                synchronized (adbLock) {
                    sh("true", 3000);
                    toSend = false;
                    Goggles.syncCourses(adb, library.dir(), getPackageName(), this::log);
                }
                ui.post(() -> snack(getString(R.string.courses_sent), false));
                if (sh("pidof ghostgates", 5000).trim().isEmpty()) return; // it looks at them itself when AR starts
                String grep = "grep -E 'course update|cmd \\?: refresh' " + Goggles.DIR + "/ghostgates.log 2>/dev/null";
                int seen = 0;
                try { seen = Integer.parseInt(sh(grep + " | wc -l", 5000).trim()); } catch (NumberFormatException ignored) { }
                sh(CMD + "refresh", 15000);
                sleepMs(800);
                String result = sh(grep + " | tail -n +" + (seen + 1), 5000).trim();
                if (result.isEmpty()) log("course update: no answer from ghostgates");
                else if (result.contains("?: refresh")) log("course update: needs the new ghostgates; quit AR and start it again");
                else for (String line : result.split("\n")) log(line.trim());
            } catch (Exception e) {
                log("ERROR sending the courses: " + e.getMessage());
                toSend = true;
                ui.post(() -> snack(getString(R.string.courses_not_sent, e.getMessage()), true));
                closeAdb();
            } finally {
                sending = false;
            }
        }, "gg-courses").start();
    }

    private void importTrack(Uri uri) {
        new Thread(() -> {
            String name = displayName(uri);
            try (InputStream in = getContentResolver().openInputStream(uri)) {
                if (in == null) throw new IOException("the file cannot be opened");
                ByteArrayOutputStream data = new ByteArrayOutputStream();
                byte[] buf = new byte[8192];
                for (int n; (n = in.read(buf)) > 0; ) {
                    data.write(buf, 0, n);
                    if (data.size() > 256 * 1024) throw new IOException("the file is too large for a track");
                }
                useTrack(data.toString("UTF-8"), name.replaceFirst("(?i)\\.txt$", ""), "From file " + name);
            } catch (IOException | SecurityException e) {
                log("track file not read: " + e.getMessage());
                ui.post(() -> binding.pcStatus.setText(getString(R.string.track_error, e.getMessage())));
            }
        }, "gg-track").start();
    }

    private String displayName(Uri uri) {
        try (Cursor c = getContentResolver().query(uri, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && !c.isNull(0)) return c.getString(0);
        } catch (RuntimeException ignored) { }
        String last = uri.getLastPathSegment();
        return last != null ? last : "track.txt";
    }

    /** why the PC is asked: by itself, Sync with PC, or an address typed in */
    private enum Fetch { AUTO, ASKED, ADDRESS }

    /** Undo sync: the courses the last one wrote over or deleted here come back, as the newest version, so the PC takes
     *  them over too. Tapped again: one sync earlier. */
    private void undoUpdate() {
        File batch = library.lastReplaced();
        File[] kept = batch == null ? null : batch.listFiles();
        if (kept == null) return;
        List<String> names = new ArrayList<>();
        for (File f : kept) {
            try {
                names.add(library.putBack(f));
            } catch (IOException e) {
                log("course not put back: " + f.getName() + ": " + e.getMessage());
                return;
            }
        }
        CourseLibrary.drop(batch);
        toSend = true;
        log("sync undone: " + String.join(", ", names));
        lastPcNews = "Back as before: " + String.join(", ", names) + ".";
        loadSavedTrack();
        syncSoon();
        binding.pcStatus.setText(lastPcNews);
    }

    private static final String FROM_PC = "From PC ";
    private static final long PC_CHECK_MS = 30000, PC_CHECK_OPEN_MS = 8000;
    private String pcProblem;             // the automatic check's last trouble, so each one is logged once
    private boolean pcSilent;
    private String lastPcNews;            // the last courses that changed, for the Courses page
    private volatile boolean toSend, sending; // courses the running AR does not have yet; a copy is under way
    private int courseCount, gatesOut;

    /** While the app is open it syncs by itself with the PC it last synced with (only that one), so there is nothing to
     *  tap after a change on either side. */
    private final Runnable pcCheck = new Runnable() {
        @Override public void run() {
            if (!alive) return;
            String host = prefs().getString("pc_host", null);
            if (host != null) fetchTrack(host, Fetch.AUTO);
            ui.postDelayed(this, panel == Panel.COURSES ? PC_CHECK_OPEN_MS : PC_CHECK_MS);
        }
    };

    /** a course was changed here: to the PC now, if it is there */
    private void syncSoon() {
        String host = prefs().getString("pc_host", null);
        if (host != null) fetchTrack(host, Fetch.AUTO);
    }

    /** Sync with GhostGates PC on the Wi-Fi. Only Sync with PC asks for an address when none answers. */
    private void fetchTrack(String host, Fetch how) {
        boolean auto = how == Fetch.AUTO;
        if (fetchingTrack) {
            if (!auto) ui.postDelayed(() -> fetchTrack(host, how), 300); // an automatic check is under way: right after it
            return;
        }
        fetchingTrack = true;
        if (!auto) {
            binding.btnTrackFetch.setEnabled(false);
            binding.pcStatus.setText(R.string.track_searching);
        }
        new Thread(() -> {
            try {
                Track.Reply got = Track.fetchAll(host, !auto, 700);
                if (got != null) {
                    if (auto && pcSilent) log("courses: PC " + host + " answers again");
                    pcSilent = false;
                    prefs().edit().putString("pc_host", got.from).apply();
                    sync(got, how);
                } else if (auto) {
                    if (!pcSilent) log("courses: PC " + host + " does not answer (looking again now and then)");
                    pcSilent = true;
                } else {
                    log("no GhostGates PC answered on UDP " + Track.PORT + (host != null ? " (tried " + host + " and broadcast)" : " (broadcast)"));
                    ui.post(() -> {
                        binding.pcStatus.setText(R.string.pc_not_found);
                        if (how == Fetch.ASKED) askPcAddress(host);
                    });
                }
                pcProblem = null;
            } catch (IOException | RuntimeException e) {
                if (!auto || !String.valueOf(e.getMessage()).equals(pcProblem)) log("courses from PC failed: " + e.getMessage());
                pcProblem = String.valueOf(e.getMessage());
                if (!auto) ui.post(() -> binding.pcStatus.setText(getString(R.string.track_error, e.getMessage())));
            } finally {
                fetchingTrack = false;
                if (!auto) ui.post(() -> binding.btnTrackFetch.setEnabled(true));
            }
        }, "gg-track").start();
    }

    private static final int SEND_TRIES = 4;

    /** Bring this phone and the PC together (track thread): take over what is newer there, send what is newer here,
     *  and ask again to see that it arrived. CourseLibrary.merge decides. */
    private void sync(Track.Reply got, Fetch how) throws IOException {
        String when = DateFormat.getTimeInstance(DateFormat.SHORT).format(new Date());
        String from = FROM_PC + got.from + " at " + when;
        final long batch = System.currentTimeMillis();
        Set<String> changed = new LinkedHashSet<>(), deleted = new LinkedHashSet<>(), sent = new LinkedHashSet<>();
        int bad = 0;
        boolean arrived = true;
        for (int round = 0; ; round++) {
            CourseLibrary.Merged now = library.merge(got, batch);
            bad = now.bad.size();
            if (how != Fetch.AUTO && round == 0) for (String b : now.bad) log("course from PC not loaded: " + b);
            for (CourseLibrary.Entry e : now.deleted) {
                deleted.add(e.track.name);
                prefs().edit().remove("from:" + e.file.getName()).apply();
                log("course deleted on the PC, removed here: " + e.track.name);
            }
            for (Track t : now.changed) {
                changed.add(t.name);
                String file = library.titled(t.name).file.getName();
                prefs().edit().putString("from:" + file, from).apply();
                if (library.find(prefs().getString("course_sel", null)) == null) prefs().edit().putString("course_sel", file).apply();
                log("course from PC: " + t.summary());
            }
            arrived = now.send.isEmpty();
            if (arrived || round == SEND_TRIES) break;
            sent.addAll(now.sent);
            log("to the PC" + (round > 0 ? " (try " + (round + 1) + ")" : "") + ": " + String.join(", ", now.sent));
            Track.send(got.from, now.send);
            sleepMs(400);
            Track.Reply next = Track.fetchAll(got.from, false, 700);
            if (next == null) { log("the PC stopped answering"); break; } // left its screen: the rest goes next time
            got = next;
        }
        if (!arrived) log("the PC did not take: " + String.join(", ", sent));
        final boolean any = !changed.isEmpty() || !deleted.isEmpty(), all = arrived;
        if (how != Fetch.AUTO || any || !sent.isEmpty())
            log("sync with PC " + got.from + ": " + got.courses.size() + " there, " + changed.size() + " taken over, " + deleted.size()
                    + " deleted here, " + sent.size() + " sent" + (bad > 0 ? ", " + bad + " unreadable" : ""));
        if (any) toSend = true;
        final int nBad = bad;
        final boolean takes = got.sync;
        ui.post(() -> {
            List<String> news = new ArrayList<>();
            if (!changed.isEmpty()) news.add("Updated from the PC: " + few(changed));
            if (!deleted.isEmpty()) news.add("Deleted on the PC: " + few(deleted));
            String here = String.join(". ", news);
            if (!sent.isEmpty()) news.add((all ? "Sent to the PC: " : "The PC did not take: ") + few(sent));
            if (any) loadSavedTrack();
            if (!news.isEmpty()) lastPcNews = String.join(". ", news) + " (" + when + ").";
            else if (how != Fetch.AUTO) lastPcNews = null;
            binding.pcStatus.setText(lastPcNews != null ? lastPcNews : "In sync with the PC (" + when + ").");
            if (nBad > 0) binding.pcStatus.append(" " + nBad + " could not be read.");
            if (!takes && how != Fetch.AUTO) binding.pcStatus.append(" Update GhostGates PC to sync both ways.");
            if (!any) return;
            // while AR runs the gates only move when somebody here asks for it
            if (how == Fetch.AUTO) snack(here, true);
            else if (ar == ArState.RUNNING) sendCourses();
        });
    }

    private static String few(java.util.Collection<String> names) { return names.size() > 3 ? names.size() + " courses" : String.join(", ", names); }

    /** a short message at the bottom; offerSend adds a Send to goggles button while AR runs */
    private void snack(String text, boolean offerSend) {
        boolean offer = offerSend && ar == ArState.RUNNING;
        Snackbar s = Snackbar.make(binding.contentArea, text, offer ? 10000 : Snackbar.LENGTH_LONG);
        if (offer) s.setAction(R.string.course_send, v -> sendCourses());
        s.show();
    }

    private void askPcAddress(String last) {
        EditText input = new EditText(this);
        input.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        input.setSingleLine(true);
        input.setImeOptions(EditorInfo.IME_ACTION_DONE | EditorInfo.IME_FLAG_NO_EXTRACT_UI); // not the whole screen in landscape
        input.setHint("192.168.1.20");
        if (last != null) input.setText(last);
        FrameLayout box = new FrameLayout(this);
        int pad = Math.round(20 * getResources().getDisplayMetrics().density);
        box.setPadding(pad, pad / 2, pad, 0);
        box.addView(input);
        var dialog = new MaterialAlertDialogBuilder(this)
                .setTitle(R.string.track_pc_title)
                .setMessage(R.string.track_pc_msg)
                .setView(box)
                .setNegativeButton(R.string.cancel, null)
                .setPositiveButton(R.string.track_pc_fetch, (d, w) -> {
                    String host = input.getText().toString().trim();
                    if (!host.isEmpty()) fetchTrack(host, Fetch.ADDRESS);
                })
                .show();
        input.setOnEditorActionListener((v, action, e) -> { // the keyboard covers the buttons
            if (dialog.isShowing()) dialog.getButton(DialogInterface.BUTTON_POSITIVE).performClick();
            return true;
        });
    }

    private void confirmPlace() {
        Track t = track;
        if (t == null) return;
        new MaterialAlertDialogBuilder(this)
                .setTitle(R.string.track_place_title)
                .setMessage(getString(t.gps != null ? R.string.track_place_gps_msg : R.string.track_place_msg, t.name, t.gates.size()))
                .setNegativeButton(R.string.cancel, null)
                .setPositiveButton(R.string.track_place, (d, w) -> placeTrack(t))
                .show();
    }

    /** push the track to the goggles and have ghostgates lay it out from where the drone is */
    private void placeTrack(Track t) {
        if (usbState() != Usb.ADB) { log("goggles not ready (not rooted or not connected)"); return; }
        new Thread(() -> {
            String path = Goggles.DIR + "/track.txt";
            try {
                synchronized (adbLock) {
                    sh("true", 3000);
                    adb.push(t.gogglesText().getBytes(StandardCharsets.UTF_8), path, 0100644);
                }
                String grep = "grep 'cmd place' " + Goggles.DIR + "/ghostgates.log 2>/dev/null";
                int seen = 0;
                try { seen = Integer.parseInt(sh(grep + " | wc -l", 5000).trim()); } catch (NumberFormatException ignored) { }
                log("placing " + t.summary() + ": " + sh(CMD + "place " + path, 15000).trim());
                sleepMs(800);
                // ghostgates answers in its log: "cmd place: N gates, ..." (and for a GPS track how far away it is),
                // or why it did not place the track
                String result = sh(grep + " | tail -n +" + (seen + 1), 5000).trim();
                if (result.isEmpty()) log("no answer from ghostgates yet; check the gate count on the goggles");
                else for (String line : result.split("\n")) log(line.trim());
            } catch (Exception e) {
                log("ERROR placing the track: " + e.getMessage());
                closeAdb();
            }
        }, "gg-place").start();
    }

    private void menuRow(MenuRowBinding row, int title, Panel page) {
        row.rowTitle.setText(title);
        row.getRoot().setOnClickListener(v -> { fromMenu = true; showPanel(page); });
    }

    /** what each page is set to, beside its name in the menu */
    private void updateMenu() {
        boolean running = ar == ArState.RUNNING;
        binding.menuMode.rowValue.setText(modeLabel(uiMode) + modeDetail(uiMode, "race".equals(uiMode) ? uiLaps : opt(uiMode) + 1));
        binding.menuCourses.rowValue.setText(toSend && running ? "Not on the goggles yet" : courseCount == 0 ? "None" : String.valueOf(courseCount));
        binding.menuGates.rowValue.setText(!running ? "" : gatesOut == 0 ? "None out" : gatesOut + " out");
        binding.menuRecords.rowValue.setText(running ? binding.pbText.getText() : "");
    }

    private void showPanel(Panel next) {
        if (next == Panel.CLOSED || next == Panel.MENU) fromMenu = false;
        panel = next;
        int open = next == Panel.CLOSED ? View.GONE : View.VISIBLE;
        binding.toolsPanel.setVisibility(open);
        binding.panelOutside.setVisibility(open);
        binding.btnPanelBack.setVisibility(fromMenu ? View.VISIBLE : View.GONE);
        binding.menuPanel.setVisibility(next == Panel.MENU ? View.VISIBLE : View.GONE);
        binding.setupPanel.setVisibility(next == Panel.MODE ? View.VISIBLE : View.GONE);
        binding.coursesPanel.setVisibility(next == Panel.COURSES ? View.VISIBLE : View.GONE);
        binding.gatesPanel.setVisibility(next == Panel.GATES ? View.VISIBLE : View.GONE);
        binding.recordsPanel.setVisibility(next == Panel.RECORDS ? View.VISIBLE : View.GONE);
        binding.logView.setVisibility(next == Panel.LOGS ? View.VISIBLE : View.GONE);
        binding.btnCourses.setSelected(next == Panel.COURSES);
        int title = switch (next) {
            case MENU -> R.string.menu;
            case MODE -> R.string.setup_panel_title;
            case COURSES -> R.string.section_courses;
            case GATES -> R.string.section_course;
            case RECORDS -> R.string.section_records;
            case LOGS -> R.string.log;
            default -> 0;
        };
        if (title != 0) {
            binding.toolsTitle.setText(title);
            float dp = getResources().getDisplayMetrics().density;
            binding.toolsTitle.setPaddingRelative(Math.round(fromMenu ? 0 : 10 * dp), 0, 0, 0);
            View root = binding.getRoot();
            int width = root.getWidth() - root.getPaddingLeft() - root.getPaddingRight();
            if (width > 0) {
                var dimensions = binding.toolsPanel.getLayoutParams();
                dimensions.width = Math.min(Math.round(360 * dp), Math.round(width * 0.6f));
                binding.toolsPanel.setLayoutParams(dimensions);
            }
            if (next == Panel.LOGS) binding.toolsScroll.post(() -> binding.toolsScroll.fullScroll(View.FOCUS_DOWN));
            else binding.toolsScroll.scrollTo(0, 0);
        }
        if (next == Panel.COURSES) { // see what the PC has now rather than at the next check
            ui.removeCallbacks(pcCheck);
            ui.post(pcCheck);
        }
        cockpitBack.setEnabled(next != Panel.CLOSED || liveHere.getVisibility() == View.VISIBLE);
    }

    private void log(String s) {
        Log.i(TAG, s);
        ui.post(() -> {
            if (binding.logView.getText().toString().equals(getString(R.string.no_log_entries))) {
                binding.logView.setText("");
            }
            binding.logView.append(s + "\n");
            CharSequence t = binding.logView.getText();
            if (t.length() > 6000) binding.logView.setText(t.subSequence(t.length() - 4000, t.length()));
            if (panel == Panel.LOGS) binding.toolsScroll.post(() -> binding.toolsScroll.fullScroll(View.FOCUS_DOWN));
        });
    }
}
