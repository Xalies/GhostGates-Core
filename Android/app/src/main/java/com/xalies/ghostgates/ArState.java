package com.xalies.ghostgates;

/**
 * What AR on the goggles is doing, for the Start AR / Stop AR button. ghostgates itself only runs about 30 s after
 * Start AR: first this app prepares the goggles, then ghostgates.sh beeps 10 times and restarts the goggles' video
 * and display (it writes how far it is to phase, see ghostgates.sh). All of that is STARTING, so the button never
 * offers Start AR again before AR is up. That must not hang on the phase alone: on 2026-12-12 the goggles never
 * gave one, and Start AR came back during the beeps. So after a launch it is STARTING until ghostgates draws, the
 * phase says the script ended, or START_MS is over.
 */
enum ArState {
    IDLE, STARTING, RUNNING, STOPPING;

    /** how long after the launch ghostgates.sh may take to write its first phase */
    static final long LAUNCH_MS = 5000;
    /** how long a start may take when the goggles tell nothing about it */
    static final long START_MS = 60000;
    /** how long Stop AR may take before the button comes back */
    static final long STOP_MS = 10000;

    /** Shell command, two lines: RUN or IDLE (is ghostgates drawing), then the phase file ("phase pid", or "-") and that
     *  pid's command line. tr, not grep on cmdline itself: its words end in NULs, where an old grep stops reading. */
    static final String QUERY = "pidof ghostgates >/dev/null && echo RUN || echo IDLE; "
            + "p=$(cat " + Goggles.DIR + "/phase 2>/dev/null); "
            + "echo \"${p:--} $([ -n \"$p\" ] && (tr '\\0' ' ' < /proc/${p##* }/cmdline) 2>/dev/null)\"; ";

    /**
     * ghostgates.sh's phase (beeps, video, display, draw, restore), or "-" when it is not running.
     * @param line   QUERY's second line
     * @param recent AR was started or ran a moment ago: then the file counts even if the pid can't be looked up.
     *               Otherwise it may be left from a script that was killed, or from before a goggles restart.
     */
    static String phase(String line, boolean recent) {
        String[] f = line.trim().split("\\s+", 3);
        if (f.length < 2 || f[0].equals("-")) return "-";
        if (f.length == 3) return f[2].contains("ghostgates.sh") ? f[0] : "-";
        return recent ? f[0] : "-";
    }

    /**
     * @param preparing   this app is rooting the goggles or copying files to them
     * @param drawing     ghostgates runs
     * @param phase       see {@link #phase}
     * @param before      the state at the last look
     * @param launching   this app launched ghostgates.sh and nothing says that it ended
     * @param stopping    Stop AR was tapped and nothing says that DJI's view is back
     */
    static ArState of(boolean preparing, boolean drawing, String phase, ArState before, boolean launching, boolean stopping) {
        if (drawing) return stopping ? STOPPING : RUNNING;
        if (preparing) return STARTING;
        switch (phase) {
            case "restore": return STOPPING;
            case "draw": return before == RUNNING || before == STOPPING ? STOPPING : STARTING; // just ended, or just about to draw
            case "beeps": case "video": case "display": return STARTING;
            default: return launching ? STARTING : stopping ? STOPPING : IDLE;
        }
    }

    /** the start ended without AR: ghostgates.sh refused, failed or was killed */
    static boolean failed(ArState before, ArState now, boolean launched) {
        return launched && before == STARTING && (now == IDLE || now == STOPPING);
    }
}
