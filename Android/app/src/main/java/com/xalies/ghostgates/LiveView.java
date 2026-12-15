package com.xalies.ghostgates;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaFormat;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.text.Layout;
import android.text.StaticLayout;
import android.text.TextPaint;
import android.text.TextUtils;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.widget.FrameLayout;

import java.nio.ByteBuffer;
import java.util.ArrayDeque;
import java.util.Locale;

/**
 * The drone's live video, as the goggles receive it: raw H.265 Annex-B from g3vidhook.so (DJI's wireless
 * decoder dump, served on the goggles at 127.0.0.1:43211; 1832x1032, 30 fps, ~20 Mbit/s, camera only).
 * feed() takes stream bytes in any chunking (adb thread), cuts them into access units at the AUD NALs and
 * hands them to a hardware MediaCodec decoder that renders straight to a SurfaceView. VPS/SPS/PPS go in
 * as codec config. Everything worth knowing (decoder, format, errors, fps and decode time) goes to the log.
 */
public class LiveView extends FrameLayout implements SurfaceHolder.Callback {
    interface Log { void log(String s); }

    private static final String MIME = MediaFormat.MIMETYPE_VIDEO_HEVC;
    private final SurfaceView surface;
    private final Overlay overlay;
    private Log log = s -> { };

    // decoder: created and used on its own thread (MediaCodec callbacks run there too)
    private final HandlerThread decThread = new HandlerThread("ghostgates-dec");
    private final Handler dec;
    private Surface out;
    private MediaCodec codec;
    private final ArrayDeque<byte[]> pending = new ArrayDeque<>();
    private final ArrayDeque<Integer> freeIn = new ArrayDeque<>();
    private int videoW = 1832, videoH = 1032;

    // stream parser state (adb thread only)
    private byte[] acc = new byte[1 << 20];
    private int accLen, scanFrom;

    // stats
    private volatile String note = "Waiting for goggles";
    private volatile boolean showing;
    private volatile float fps, decMs;
    private int nOut, nIn, nDropped;
    private long statT0, decSumUs, bytesIn;
    private final java.util.HashMap<Long, Long> queuedAt = new java.util.HashMap<>();

    public LiveView(Context c) {
        super(c);
        setBackgroundColor(Color.BLACK);
        surface = new SurfaceView(c);
        surface.getHolder().addCallback(this);
        addView(surface, new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));
        overlay = new Overlay(c);
        addView(overlay, new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));
        decThread.start();
        dec = new Handler(decThread.getLooper());
        setContentDescription("Drone live view. " + note);
    }

    void setLog(Log l) { log = l; }

    void setNote(String s) {
        if (note.equals(s)) return;
        note = s;
        post(() -> setContentDescription(showing ? "Live video from the drone" : "Drone live view. " + note));
        overlay.postInvalidate();
    }

    // ---------------------------------------------------------------- layout: video fitted, centred

    @Override protected void onLayout(boolean changed, int l, int t, int r, int b) {
        int w = r - l, h = b - t;
        float s = Math.min((float) w / videoW, (float) h / videoH);
        int dw = Math.round(videoW * s), dh = Math.round(videoH * s);
        int x = (w - dw) / 2, y = (h - dh) / 2;
        surface.layout(x, y, x + dw, y + dh);
        overlay.layout(0, 0, w, h);
    }

    // ---------------------------------------------------------------- stream parsing (adb thread)

    /** Raw stream bytes (any chunking). Called on the adb thread; never blocks on the decoder. */
    void feed(byte[] d) {
        bytesIn += d.length;
        if (accLen + d.length > acc.length) {
            if (accLen + d.length > 8 << 20) { log.log("live: no frame boundary in 8 MB, dropping"); accLen = scanFrom = 0; return; }
            acc = java.util.Arrays.copyOf(acc, Math.max(acc.length * 2, accLen + d.length));
        }
        System.arraycopy(d, 0, acc, accLen, d.length);
        accLen += d.length;
        int auStart = 0;
        for (int i = Math.max(0, scanFrom - 4); i + 4 < accLen; i++) {
            if (acc[i] != 0 || acc[i + 1] != 0 || acc[i + 2] != 1) continue;
            int type = (acc[i + 3] >> 1) & 0x3f;
            if (type != 35) continue;                     // AUD: a new access unit starts here
            int st = (i > 0 && acc[i - 1] == 0) ? i - 1 : i;
            if (st > auStart) emit(acc, auStart, st - auStart);
            auStart = st;
            i += 3;
        }
        if (auStart > 0) { System.arraycopy(acc, auStart, acc, 0, accLen - auStart); accLen -= auStart; }
        scanFrom = accLen;
    }

    private void emit(byte[] b, int off, int len) {
        byte[] au = java.util.Arrays.copyOfRange(b, off, off + len);
        dec.post(() -> { pending.add(au); pumpInput(); });
    }

    /** Stream ended or a new one starts: drop the decoder (the next stream begins with fresh headers). */
    void clear() {
        accLen = scanFrom = 0;
        dec.post(this::releaseCodec);
        showing = false;
        overlay.postInvalidate();
    }

    // ---------------------------------------------------------------- decoder (decoder thread)

    @Override public void surfaceCreated(SurfaceHolder h) {
        Surface s = h.getSurface();
        dec.post(() -> { out = s; });
    }

    @Override public void surfaceChanged(SurfaceHolder h, int f, int w, int hh) { }

    @Override public void surfaceDestroyed(SurfaceHolder h) {
        // must finish before returning: the codec may not render to a destroyed surface
        final Object done = new Object();
        synchronized (done) {
            dec.post(() -> { releaseCodec(); out = null; synchronized (done) { done.notifyAll(); } });
            try { done.wait(1000); } catch (InterruptedException ignored) { }
        }
    }

    private void startCodec() {
        if (codec != null || out == null) return;
        try {
            MediaFormat f = MediaFormat.createVideoFormat(MIME, videoW, videoH);
            if (Build.VERSION.SDK_INT >= 30) f.setInteger(MediaFormat.KEY_LOW_LATENCY, 1);
            f.setInteger(MediaFormat.KEY_PRIORITY, 0); // realtime
            codec = MediaCodec.createDecoderByType(MIME);
            codec.setCallback(new MediaCodec.Callback() {
                @Override public void onInputBufferAvailable(MediaCodec c, int i) {
                    if (c != codec) return;
                    freeIn.add(i); pumpInput();
                }
                @Override public void onOutputBufferAvailable(MediaCodec c, int i, MediaCodec.BufferInfo info) {
                    if (c != codec) return;
                    c.releaseOutputBuffer(i, true);
                    Long q = queuedAt.remove(info.presentationTimeUs);
                    if (q != null) decSumUs += (SystemClock.elapsedRealtimeNanos() / 1000) - q;
                    nOut++;
                    if (!showing) { showing = true; log.log("live: first frame on screen"); post(() -> setContentDescription("Live video from the drone")); }
                    stats();
                }
                @Override public void onError(MediaCodec c, MediaCodec.CodecException e) {
                    if (c != codec) return;
                    log.log("live: decoder error " + e.getDiagnosticInfo() + (e.isRecoverable() ? " (recoverable)" : e.isTransient() ? " (transient)" : ", restarting"));
                    if (!e.isRecoverable() && !e.isTransient()) { releaseCodec(); startCodec(); }
                }
                @Override public void onOutputFormatChanged(MediaCodec c, MediaFormat fmt) {
                    log.log("live: output format " + fmt);
                    int w = fmt.getInteger(MediaFormat.KEY_WIDTH), h = fmt.getInteger(MediaFormat.KEY_HEIGHT);
                    if (fmt.containsKey("crop-right")) { w = fmt.getInteger("crop-right") + 1 - fmt.getInteger("crop-left"); h = fmt.getInteger("crop-bottom") + 1 - fmt.getInteger("crop-top"); }
                    if (w > 0 && h > 0 && (w != videoW || h != videoH)) { videoW = w; videoH = h; post(LiveView.this::requestLayout); }
                }
            }, dec);
            codec.configure(f, out, null, 0);
            codec.start();
            MediaCodecInfo ci = codec.getCodecInfo();
            log.log("live: decoder " + ci.getName() + (Build.VERSION.SDK_INT >= 29 ? (ci.isHardwareAccelerated() ? " (hardware)" : " (software)") : "")
                    + ", " + videoW + "x" + videoH + ", low latency " + (Build.VERSION.SDK_INT >= 30 ? "on" : "n/a"));
            statT0 = SystemClock.elapsedRealtime();
            nIn = nOut = nDropped = 0; decSumUs = 0; bytesIn = 0;
        } catch (Exception e) {
            log.log("live: decoder start failed: " + e);
            if (codec != null) { try { codec.release(); } catch (Exception ignored) { } }
            codec = null;
        }
    }

    private void releaseCodec() {
        if (codec != null) {
            log.log(String.format(Locale.US, "live: decoder stopped (%d in, %d out, %d dropped)", nIn, nOut, nDropped));
            try { codec.stop(); } catch (Exception ignored) { }
            try { codec.release(); } catch (Exception ignored) { }
            codec = null;
        }
        pending.clear();
        freeIn.clear();
        queuedAt.clear();
    }

    private void pumpInput() {
        if (codec == null) startCodec();
        if (codec == null) { if (pending.size() > 90) { nDropped += pending.size(); pending.clear(); } return; }
        if (pending.size() > 60) {
            log.log("live: decoder " + pending.size() + " frames behind, dropping the backlog");
            nDropped += pending.size(); pending.clear();
        }
        while (!freeIn.isEmpty() && !pending.isEmpty()) {
            byte[] au = pending.poll();
            int cfgEnd = paramSetsEnd(au);
            if (cfgEnd > 0) { // VPS/SPS/PPS first, as codec config, then the rest of the unit
                queue(au, 0, cfgEnd, MediaCodec.BUFFER_FLAG_CODEC_CONFIG);
                if (cfgEnd < au.length) pending.addFirst(java.util.Arrays.copyOfRange(au, cfgEnd, au.length));
                continue;
            }
            queue(au, 0, au.length, 0);
        }
    }

    private void queue(byte[] b, int off, int len, int flags) {
        int i = freeIn.poll();
        ByteBuffer in = codec.getInputBuffer(i);
        if (in == null || in.capacity() < len) {
            log.log("live: input buffer too small (" + (in == null ? 0 : in.capacity()) + " < " + len + "), frame dropped");
            nDropped++;
            codec.queueInputBuffer(i, 0, 0, 0, 0);
            return;
        }
        in.clear();
        in.put(b, off, len);
        long pts = SystemClock.elapsedRealtimeNanos() / 1000;
        if (flags == 0) { queuedAt.put(pts, pts); nIn++; }
        codec.queueInputBuffer(i, 0, len, pts, flags);
    }

    /** If the unit starts with VPS/SPS/PPS (the cached headers the hook sends first), where they end; else 0. */
    private static int paramSetsEnd(byte[] b) {
        int n = Math.min(b.length, 2048), firstPs = -1;
        for (int i = 0; i + 3 < n; i++) {
            if (b[i] != 0 || b[i + 1] != 0 || b[i + 2] != 1) continue;
            int st = (i > 0 && b[i - 1] == 0) ? i - 1 : i;
            int t = (b[i + 3] >> 1) & 0x3f;
            if (t == 32 || t == 33 || t == 34) { if (firstPs < 0) firstPs = st; }
            else if (firstPs >= 0) return firstPs == 0 ? st : 0;
            else return 0;
            i += 3;
        }
        return firstPs == 0 ? b.length : 0;
    }

    private void stats() {
        long t = SystemClock.elapsedRealtime();
        if (t - statT0 < 5000) return;
        float secs = (t - statT0) / 1000f;
        fps = nOut / secs;
        decMs = nOut > 0 ? decSumUs / 1000f / nOut : 0;
        log.log(String.format(Locale.US, "live: %.1f fps, decode %.1f ms, %.1f Mbit/s, %d waiting, %d dropped",
                fps, decMs, bytesIn * 8 / secs / 1e6, pending.size(), nDropped));
        statT0 = t; nOut = 0; decSumUs = 0; bytesIn = 0;
        overlay.postInvalidate();
    }

    @Override protected void onDetachedFromWindow() {
        super.onDetachedFromWindow();
        dec.post(() -> { releaseCodec(); decThread.quitSafely(); });
    }

    // ---------------------------------------------------------------- caption / waiting message

    private final class Overlay extends View {
        private final TextPaint p = new TextPaint(Paint.ANTI_ALIAS_FLAG);
        Overlay(Context c) { super(c); setWillNotDraw(false); }

        @Override protected void onDraw(Canvas c) {
            int w = getWidth(), h = getHeight();
            float dp = getResources().getDisplayMetrics().density;
            if (showing) {
                p.setTypeface(SpotterView.display(getContext()));
                p.setTextSize(11 * dp);
                String caption = fps > 0 ? String.format(Locale.US, "Live · %.0f fps · decode %.0f ms", fps, decMs) : "Live";
                float left = surface.getLeft() + 12 * dp, top = surface.getTop() + 12 * dp;
                SpotterView.panel(c, p, left, top, left + p.measureText(caption) + 16 * dp, top + 24 * dp, 7 * dp, SpotterView.OUTLINE, dp);
                p.setColor(Color.WHITE);
                c.drawText(caption, left + 8 * dp, top + 16 * dp, p);
                return;
            }
            int width = Math.min(w - Math.round(32 * dp), Math.round(340 * dp));
            if (width <= 0) return;
            String message = note;
            p.setTypeface(Typeface.DEFAULT);
            p.setTextSize(14 * dp);
            p.setColor(SpotterView.MUTED);
            StaticLayout body = StaticLayout.Builder.obtain(message, 0, message.length(), p, width)
                    .setAlignment(Layout.Alignment.ALIGN_CENTER).setMaxLines(3)
                    .setEllipsize(TextUtils.TruncateAt.END).build();
            float top = (h - body.getHeight() - 36 * dp) / 2;
            c.save();
            c.translate((w - width) / 2f, top + 36 * dp);
            body.draw(c);
            c.restore();
            p.setTypeface(SpotterView.display(getContext()));
            p.setTextSize(19 * dp);
            p.setColor(Color.WHITE);
            String title = getResources().getString(R.string.live_view).toUpperCase(Locale.ROOT);
            c.drawText(title, (w - p.measureText(title)) / 2, top + 22 * dp, p);
        }
    }
}
