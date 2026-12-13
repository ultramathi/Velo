package com.gameme.logcutter.velo;

import android.app.Activity;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.res.AssetManager;
import android.graphics.Color;
import android.graphics.PixelFormat;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.util.TypedValue;
import android.view.Display;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;
import org.json.JSONObject;
import java.io.File;

public class VeloActivity extends Activity implements SurfaceHolder.Callback {
    static {
        System.loadLibrary("velo");
    }

    private static native void nativeInit(AssetManager mgr, boolean autoBench, boolean isMustang);
    private static native void nativeSetSurface(Surface surface, int w, int h);
    private static native void nativeClearSurface();
    private static native void nativeTapScene();
    private static native void nativeStartBenchmark();
    private static native void nativeSetEnvTelemetry(int thermal, float batteryPct);
    private static native int nativeGetMaxRenderPixels();
    private static native int nativeGetTargetFps();
    private static native String nativeGetHudJson();

    private boolean isMustangMode = false;
    private SurfaceView surfaceView;
    private int mFixedW = 0, mFixedH = 0;
    private TextView lblPhase, lblFps, lblMeta, lblSummary;
    private LinearLayout summaryCard;
    private Button btnBench;
    private Handler hudHandler;
    private int tickCounter = 0;
    private PowerManager cachedPowerMgr;
    private IntentFilter batteryFilter;
    private String lastPhaseText = "";
    private String lastBtnText = "";
    private int lastBtnEnabled = -1;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            cachedPowerMgr = getSystemService(PowerManager.class);
        }
        batteryFilter = new IntentFilter(Intent.ACTION_BATTERY_CHANGED);

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            Display d = getDisplay();
            if (d != null) {
                Display.Mode best = d.getMode();
                for (Display.Mode m : d.getSupportedModes()) {
                    if (m.getPhysicalWidth() == best.getPhysicalWidth()
                            && m.getPhysicalHeight() == best.getPhysicalHeight()
                            && m.getRefreshRate() > best.getRefreshRate()) {
                        best = m;
                    }
                }
                WindowManager.LayoutParams lp = getWindow().getAttributes();
                lp.preferredDisplayModeId = best.getModeId();
                getWindow().setAttributes(lp);
            }
        }

        boolean autoBench = false;
        boolean isMustang = false;
        Intent intent = getIntent();
        if (intent != null && intent.getBooleanExtra("benchmark", false)) {
            autoBench = true;
        }
        if (intent != null && intent.getBooleanExtra("mustang", false)) {
            isMustang = true;
        }
        File marker = new File(getFilesDir(), "auto_bench");
        if (marker.exists()) {
            autoBench = true;
            marker.delete();
        }
        File mMarker = new File(getFilesDir(), "auto_mustang");
        if (mMarker.exists()) {
            isMustang = true;
            mMarker.delete();
        }
        File extM = getExternalFilesDir(null);
        if (extM != null) {
            File extMarker = new File(extM, "auto_mustang");
            if (extMarker.exists()) { isMustang = true; extMarker.delete(); }
        }
        this.isMustangMode = isMustang;
        nativeInit(getAssets(), autoBench, isMustang);

        FrameLayout root = new FrameLayout(this);
        surfaceView = new SurfaceView(this);
        surfaceView.getHolder().setFormat(PixelFormat.OPAQUE);
        surfaceView.getHolder().addCallback(this);
        surfaceView.setOnTouchListener((v, ev) -> {
            if (ev.getAction() == MotionEvent.ACTION_DOWN) {
                nativeTapScene();
            }
            return true;
        });
        root.addView(surfaceView, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        installHud(root);
        setContentView(root);

        hudHandler = new Handler(Looper.getMainLooper());
        hudHandler.postDelayed(hudTick, 250);
    }

    private float dp(float v) {
        return TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics());
    }

    private GradientDrawable roundBg(int color, float radDp) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(color);
        gd.setCornerRadius(dp(radDp));
        return gd;
    }

    private void installHud(FrameLayout root) {
        LinearLayout top = new LinearLayout(this);
        top.setOrientation(LinearLayout.VERTICAL);
        top.setBackground(roundBg(0xCC0D131D, 12));
        int p = (int) dp(12);
        top.setPadding(p, p, p, p);

        LinearLayout row1 = new LinearLayout(this);
        row1.setOrientation(LinearLayout.HORIZONTAL);
        TextView title = new TextView(this);
        title.setText(isMustangMode ? "MUSTANGBENCH · VELO" : "TIMBERBENCH · VELO");
        title.setTextColor(Color.parseColor("#06D6A0"));
        title.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        LinearLayout.LayoutParams tp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        row1.addView(title, tp);

        lblPhase = new TextView(this);
        lblPhase.setText("INTERACTIVE");
        lblPhase.setTextColor(Color.parseColor("#FFD166"));
        lblPhase.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        lblPhase.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        lblPhase.setGravity(Gravity.END);
        row1.addView(lblPhase);
        top.addView(row1);

        lblFps = new TextView(this);
        lblFps.setText("0.0 FPS · 4 meshes");
        lblFps.setTextColor(Color.WHITE);
        lblFps.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        lblFps.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        top.addView(lblFps);

        lblMeta = new TextView(this);
        lblMeta.setText("RAM 0 MB · Nominal · Logs 0");
        lblMeta.setTextColor(0xFFC8D0DC);
        lblMeta.setTypeface(Typeface.MONOSPACE);
        lblMeta.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        top.addView(lblMeta);

        FrameLayout.LayoutParams topLp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP);
        int m = (int) dp(14);
        topLp.setMargins(m, (int) dp(34), m, 0);
        root.addView(top, topLp);

        summaryCard = new LinearLayout(this);
        summaryCard.setOrientation(LinearLayout.VERTICAL);
        summaryCard.setBackground(roundBg(0xD60D141F, 12));
        summaryCard.setPadding(p, p, p, p);
        summaryCard.setVisibility(View.GONE);
        lblSummary = new TextView(this);
        lblSummary.setTextColor(Color.WHITE);
        lblSummary.setTypeface(Typeface.MONOSPACE);
        lblSummary.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        summaryCard.addView(lblSummary);
        FrameLayout.LayoutParams sumLp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM);
        sumLp.setMargins(m, 0, m, (int) dp(92));
        root.addView(summaryCard, sumLp);

        btnBench = new Button(this);
        btnBench.setText("RUN BENCH");
        btnBench.setTextColor(Color.BLACK);
        btnBench.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        btnBench.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        btnBench.setBackground(roundBg(Color.parseColor("#06D6A0"), 12));
        btnBench.setOnClickListener(v -> nativeStartBenchmark());
        FrameLayout.LayoutParams btnLp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, (int) dp(46), Gravity.BOTTOM);
        btnLp.setMargins(m, 0, m, (int) dp(34));
        root.addView(btnBench, btnLp);
    }

    private final Runnable hudTick = new Runnable() {
        @Override
        public void run() {
            if ((tickCounter++ & 7) == 0) {
                int th = 0;
                if (cachedPowerMgr != null && Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                    th = cachedPowerMgr.getCurrentThermalStatus();
                }
                float bat = -1f;
                Intent bi = registerReceiver(null, batteryFilter);
                if (bi != null) {
                    int lvl = bi.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
                    int scl = bi.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
                    if (lvl >= 0 && scl > 0) bat = (lvl * 100f) / scl;
                }
                nativeSetEnvTelemetry(th, bat);
            }
            try {
                JSONObject o = new JSONObject(nativeGetHudJson());
                double fps = o.optDouble("fps", 0);
                double ms = o.optDouble("ms", 0);
                int meshes = o.optInt("meshes", 4);
                double ram = o.optDouble("ram_mb", 0);
                int logs = o.optInt("logs_split", 0);
                int therm = o.optInt("thermal", 0);
                String phase = o.optString("phase", "INTERACTIVE");
                boolean isBench = o.optBoolean("is_bench", false);
                boolean done = o.optBoolean("bench_done", false);
                int pct = o.optInt("pct", 0);
                String summary = o.optString("summary", "");
                String[] tl = {"Nominal", "Fair", "Serious", "Critical"};
                String ts = (therm >= 0 && therm <= 3) ? tl[therm] : "Mod";
                if (isMustangMode) {
                    int cars = o.optInt("cars", 1);
                    int tris = o.optInt("tris", 224947);
                    lblFps.setText(String.format("%.1f FPS (%.1f ms) · %d cars", fps, ms, cars));
                    lblMeta.setText(String.format("RAM %.0f MB · %s · %d tris", ram, ts, tris));
                } else {
                    lblFps.setText(String.format("%.1f FPS (%.1f ms) · %d meshes", fps, ms, meshes));
                    lblMeta.setText(String.format("RAM %.0f MB · %s · Logs %d", ram, ts, logs));
                }
                if (isBench) {
                    String pTxt = String.format("%s · %d%%", phase, pct);
                    if (!pTxt.equals(lastPhaseText)) { lastPhaseText = pTxt; lblPhase.setText(pTxt); }
                    if (lastBtnEnabled != 0) { lastBtnEnabled = 0; btnBench.setEnabled(false); }
                    if (!"RUNNING...".equals(lastBtnText)) { lastBtnText = "RUNNING..."; btnBench.setText(lastBtnText); }
                    if (summaryCard.getVisibility() != View.GONE) summaryCard.setVisibility(View.GONE);
                } else {
                    if (!phase.equals(lastPhaseText)) { lastPhaseText = phase; lblPhase.setText(phase); }
                    if (lastBtnEnabled != 1) { lastBtnEnabled = 1; btnBench.setEnabled(true); }
                    if (!"RUN BENCH".equals(lastBtnText)) { lastBtnText = "RUN BENCH"; btnBench.setText(lastBtnText); }
                    if (done && !summary.isEmpty() && summaryCard.getVisibility() != View.VISIBLE) {
                        lblSummary.setText(summary);
                        summaryCard.setVisibility(View.VISIBLE);
                    }
                }
            } catch (Exception ignored) {}
            hudHandler.postDelayed(this, 250);
        }
    };

    private boolean maybeApplyHardwareScaler(SurfaceHolder holder, int w, int h) {
        if (w <= 0 || h <= 0) return false;
        int maxPx = nativeGetMaxRenderPixels();
        if (mFixedW == 0 && maxPx > 0 && (long) w * (long) h > (long) maxPx) {
            double scale = Math.sqrt((double) maxPx / ((double) w * (double) h));
            if (scale < 0.60) scale = 0.60;
            int sw = ((int) Math.round(w * scale) + 8) & ~15;
            int sh = ((int) Math.round(h * scale) + 8) & ~15;
            if (sw > 0 && sh > 0 && (sw < w || sh < h)) {
                mFixedW = sw;
                mFixedH = sh;
                holder.setFixedSize(sw, sh);
                return false;
            }
        }
        return mFixedW == 0 || (w == mFixedW && h == mFixedH);
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            float targetFps = Math.max(60.0f, (float) nativeGetTargetFps());
            holder.getSurface().setFrameRate(targetFps, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE, Surface.CHANGE_FRAME_RATE_ALWAYS);
        }
        android.graphics.Rect r = holder.getSurfaceFrame();
        if (maybeApplyHardwareScaler(holder, r.width(), r.height())) {
            nativeSetSurface(holder.getSurface(), r.width(), r.height());
        }
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            float targetFps = Math.max(60.0f, (float) nativeGetTargetFps());
            holder.getSurface().setFrameRate(targetFps, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE, Surface.CHANGE_FRAME_RATE_ALWAYS);
        }
        if (maybeApplyHardwareScaler(holder, width, height)) {
            nativeSetSurface(holder.getSurface(), width, height);
        }
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        mFixedW = 0;
        mFixedH = 0;
        nativeClearSurface();
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        if (hudHandler != null) hudHandler.removeCallbacks(hudTick);
    }
}
