package com.velo.runtime;

import android.app.Activity;
import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.os.Build;
import android.os.Bundle;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.text.InputType;
import android.view.Choreographer;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;
import android.widget.FrameLayout;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;

public class VeloUniversalActivity extends Activity implements SurfaceHolder.Callback, Choreographer.FrameCallback {
    static {
        System.loadLibrary("velov1");
    }

    private ByteBuffer paintBuf;
    private UiOverlayView uiView;
    private boolean running = false;
    private float density = 2.0f;
    private int lastFocused = 0;

    private native void nativeInit(ByteBuffer paintBuf);
    private native void nativeSurfaceCreated(android.view.Surface surface);
    private native void nativeSurfaceDestroyed();
    private native void nativeFrame(float uiW, float uiH);
    private native void nativePointerDown(float x, float y);
    private native void nativePointerMove(float x, float y, float dx, float dy);
    private native void nativePointerUp();
    private native void nativeTextChar(int ch);
    private native void nativeKey(int key, boolean down);
    private native void nativeOnHttp(int reqId, int status, String body);

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        density = getResources().getDisplayMetrics().density;
        if (density <= 0.1f) density = 2.0f;

        paintBuf = ByteBuffer.allocateDirect(256 * 1024).order(ByteOrder.nativeOrder());
        nativeInit(paintBuf);

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(0xFF0A111F);

        SurfaceView sv = new SurfaceView(this);
        sv.getHolder().setFormat(PixelFormat.OPAQUE);
        sv.getHolder().addCallback(this);
        root.addView(sv, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        uiView = new UiOverlayView(this);
        final FrameLayout.LayoutParams uiLp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT);
        root.addView(uiView, uiLp);

        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            root.setOnApplyWindowInsetsListener((v, insets) -> {
                android.graphics.Insets sys = insets.getInsets(WindowInsets.Type.systemBars());
                uiLp.setMargins(sys.left, sys.top, sys.right, sys.bottom);
                uiView.setLayoutParams(uiLp);
                return insets;
            });
        }
        setContentView(root);
    }

    @Override
    protected void onResume() {
        super.onResume();
        running = true;
        Choreographer.getInstance().postFrameCallback(this);
    }

    @Override
    protected void onPause() {
        running = false;
        Choreographer.getInstance().removeFrameCallback(this);
        super.onPause();
    }

    @Override
    public void doFrame(long frameTimeNanos) {
        if (!running) return;
        float uiW = uiView.getWidth() > 0 ? (uiView.getWidth() / density) : 800.0f;
        float uiH = uiView.getHeight() > 0 ? (uiView.getHeight() / density) : 1200.0f;
        nativeFrame(uiW, uiH);

        paintBuf.position(0);
        paintBuf.getInt(); /* count */
        int foc = paintBuf.getInt();
        if (foc != lastFocused) {
            lastFocused = foc;
            InputMethodManager imm = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
            if (imm != null) {
                if (foc != 0) {
                    uiView.requestFocus();
                    imm.showSoftInput(uiView, InputMethodManager.SHOW_IMPLICIT);
                } else {
                    imm.hideSoftInputFromWindow(uiView.getWindowToken(), 0);
                }
            }
        }
        uiView.invalidate();
        Choreographer.getInstance().postFrameCallback(this);
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        nativeSurfaceCreated(holder.getSurface());
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        nativeSurfaceDestroyed();
    }

    public void onAudioBeep(final float freq, final float dur) {
        final float safeFreq = (freq > 20.0f && freq < 20000.0f) ? freq : 440.0f;
        final float safeDur = Math.max(0.02f, Math.min(2.0f, Float.isNaN(dur) ? 0.08f : dur));
        Thread t = new Thread(() -> {
            try {
                int sr = 44100;
                int n = Math.max(128, (int) (safeDur * sr));
                short[] pcm = new short[n];
                for (int i = 0; i < n; i++) {
                    float tt = (float) i / sr;
                    float env = Math.min(1.0f, i / 180.0f) * Math.max(0.0f, 1.0f - (float) i / n);
                    pcm[i] = (short) (Math.sin(2.0 * Math.PI * safeFreq * tt) * 0.22f * env * 32767.0f);
                }
                AudioTrack at = new AudioTrack.Builder()
                        .setAudioAttributes(new AudioAttributes.Builder()
                                .setUsage(AudioAttributes.USAGE_GAME)
                                .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
                                .build())
                        .setAudioFormat(new AudioFormat.Builder()
                                .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                                .setSampleRate(sr)
                                .setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                                .build())
                        .setBufferSizeInBytes(n * 2)
                        .setTransferMode(AudioTrack.MODE_STATIC)
                        .build();
                at.write(pcm, 0, n);
                at.play();
                Thread.sleep((long) (safeDur * 1000.0f) + 60L);
                at.release();
            } catch (Throwable ignored) {
            }
        });
        t.setDaemon(true);
        t.start();
    }

    public void onHaptic(int ms) {
        try {
            Vibrator v = (Vibrator) getSystemService(Context.VIBRATOR_SERVICE);
            if (v != null && v.hasVibrator()) {
                v.vibrate(VibrationEffect.createOneShot(ms, VibrationEffect.DEFAULT_AMPLITUDE));
            }
        } catch (Throwable ignored) {
        }
    }

    public String storeGet(String key) {
        SharedPreferences sp = getSharedPreferences("velo_store", Context.MODE_PRIVATE);
        return sp.getString(key, "");
    }

    public void storeSet(String key, String val) {
        SharedPreferences sp = getSharedPreferences("velo_store", Context.MODE_PRIVATE);
        sp.edit().putString(key, val).apply();
    }

    public void httpGet(final int reqId, final String urlStr) {
        if (urlStr == null || !(urlStr.regionMatches(true, 0, "http://", 0, 7) ||
                urlStr.regionMatches(true, 0, "https://", 0, 8))) {
            nativeOnHttp(reqId, 0, "blocked_scheme");
            return;
        }
        Thread t = new Thread(() -> {
            int code = 0;
            String body = "";
            HttpURLConnection conn = null;
            try {
                URL u = new URL(urlStr);
                conn = (HttpURLConnection) u.openConnection();
                conn.setInstanceFollowRedirects(false);
                conn.setConnectTimeout(6000);
                conn.setReadTimeout(6000);
                code = conn.getResponseCode();
                BufferedReader br = new BufferedReader(new InputStreamReader(
                        code >= 400 && conn.getErrorStream() != null ? conn.getErrorStream() : conn.getInputStream(),
                        StandardCharsets.UTF_8));
                StringBuilder sb = new StringBuilder();
                char[] buf = new char[1024];
                int r;
                while ((r = br.read(buf)) > 0 && sb.length() < 4096) {
                    sb.append(buf, 0, Math.min(r, 4096 - sb.length()));
                }
                br.close();
                body = sb.toString();
            } catch (Throwable e) {
                body = e.getMessage() != null ? e.getMessage() : "error";
            } finally {
                if (conn != null) conn.disconnect();
            }
            nativeOnHttp(reqId, code, body);
        });
        t.setDaemon(true);
        t.start();
    }

    private final class UiOverlayView extends View {
        private final Paint fillP = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint strokeP = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint textP = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF rf = new RectF();
        private final byte[] strTmp = new byte[512];
        private float lastX = 0.0f, lastY = 0.0f;

        UiOverlayView(Context ctx) {
            super(ctx);
            setFocusable(true);
            setFocusableInTouchMode(true);
            strokeP.setStyle(Paint.Style.STROKE);
        }

        @Override
        public boolean onCheckIsTextEditor() {
            return true;
        }

        @Override
        public InputConnection onCreateInputConnection(EditorInfo outAttrs) {
            outAttrs.inputType = InputType.TYPE_CLASS_TEXT;
            outAttrs.imeOptions = EditorInfo.IME_ACTION_DONE;
            return new BaseInputConnection(this, false) {
                @Override
                public boolean commitText(CharSequence text, int newCursorPosition) {
                    for (int i = 0; i < text.length(); i++) {
                        nativeTextChar((int) text.charAt(i));
                    }
                    return true;
                }

                @Override
                public boolean deleteSurroundingText(int beforeLength, int afterLength) {
                    for (int i = 0; i < beforeLength; i++) {
                        nativeTextChar(8);
                    }
                    return true;
                }

                @Override
                public boolean sendKeyEvent(KeyEvent event) {
                    if (event.getAction() == KeyEvent.ACTION_DOWN && event.getKeyCode() == KeyEvent.KEYCODE_DEL) {
                        nativeTextChar(8);
                        return true;
                    }
                    return super.sendKeyEvent(event);
                }
            };
        }

        @Override
        public boolean onTouchEvent(MotionEvent ev) {
            float x = ev.getX() / density;
            float y = ev.getY() / density;
            switch (ev.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    lastX = x;
                    lastY = y;
                    nativePointerDown(x, y);
                    invalidate();
                    return true;
                case MotionEvent.ACTION_MOVE:
                    nativePointerMove(x, y, x - lastX, y - lastY);
                    lastX = x;
                    lastY = y;
                    invalidate();
                    return true;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL:
                    nativePointerUp();
                    invalidate();
                    return true;
            }
            return super.onTouchEvent(ev);
        }

        @Override
        protected void onDraw(Canvas canvas) {
            if (paintBuf == null) return;
            paintBuf.position(0);
            if (paintBuf.remaining() < 8) return;
            int count = paintBuf.getInt();
            paintBuf.getInt(); /* focused */
            if (count < 0 || count > 2048) return;
            float d = density;

            for (int i = 0; i < count; i++) {
                if (paintBuf.remaining() < 44) break;
                int kind = paintBuf.getInt();
                float x = paintBuf.getFloat();
                float y = paintBuf.getFloat();
                float w = paintBuf.getFloat();
                float h = paintBuf.getFloat();
                float r = paintBuf.getFloat();
                int argb = paintBuf.getInt();
                int bargb = paintBuf.getInt();
                float fsz = paintBuf.getFloat();
                int flags = paintBuf.getInt();
                int tlen = paintBuf.getInt();
                if (tlen < 0) tlen = 0;
                int padded = (tlen + 3) & ~3;
                if (padded > paintBuf.remaining()) break;
                String txt = "";
                if (padded > 0) {
                    int nread = Math.min(tlen, strTmp.length);
                    if (nread > 0) paintBuf.get(strTmp, 0, nread);
                    if (padded > nread) paintBuf.position(paintBuf.position() + (padded - nread));
                    if (tlen > 0) txt = new String(strTmp, 0, nread, StandardCharsets.UTF_8);
                }

                if (kind == 0) { /* RECT */
                    rf.set(x * d, y * d, (x + w) * d, (y + h) * d);
                    if (Color.alpha(argb) > 0) {
                        fillP.setColor(argb);
                        canvas.drawRoundRect(rf, r * d, r * d, fillP);
                    }
                    if ((flags & 4) != 0) {
                        strokeP.setColor(bargb);
                        strokeP.setStrokeWidth(Math.max(1.0f, d));
                        canvas.drawRoundRect(rf, r * d, r * d, strokeP);
                    }
                } else if (kind == 1) { /* CIRCLE */
                    fillP.setColor(argb);
                    canvas.drawCircle(x * d, y * d, r * d, fillP);
                } else if (kind == 2) { /* LINE */
                    strokeP.setColor(argb);
                    strokeP.setStrokeWidth(Math.max(1.0f, r * d));
                    canvas.drawLine(x * d, y * d, w * d, h * d, strokeP);
                } else if (kind == 3) { /* TEXT */
                    textP.setColor(argb);
                    textP.setTextSize(fsz * d);
                    textP.setTypeface((flags & 1) != 0 ? Typeface.DEFAULT_BOLD : Typeface.DEFAULT);
                    boolean center = (flags & 2) != 0;
                    textP.setTextAlign(center ? Paint.Align.CENTER : Paint.Align.LEFT);
                    Paint.FontMetrics fm = textP.getFontMetrics();
                    float cy = y * d + h * d * 0.5f - (fm.ascent + fm.descent) * 0.5f;
                    float tx = center ? (x + w * 0.5f) * d : x * d;
                    canvas.drawText(txt, tx, cy, textP);
                } else if (kind == 4) { /* CLIP_PUSH */
                    canvas.save();
                    canvas.clipRect(x * d, y * d, (x + w) * d, (y + h) * d);
                } else if (kind == 5) { /* CLIP_POP */
                    canvas.restore();
                }
            }
        }
    }
}
