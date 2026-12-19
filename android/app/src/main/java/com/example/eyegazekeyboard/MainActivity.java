package com.example.eyegazekeyboard;

import android.Manifest;
import android.app.Activity;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.TextView;
import android.widget.Toast;

import org.opencv.android.CameraBridgeViewBase;
import org.opencv.android.JavaCameraView;
import org.opencv.android.OpenCVLoader;
import org.opencv.core.Core;
import org.opencv.core.Mat;
import org.opencv.core.Point;
import org.opencv.core.Rect;
import org.opencv.core.Scalar;
import org.opencv.core.Size;
import org.opencv.imgproc.Imgproc;

import java.util.ArrayList;
import java.util.List;

/**
 * 眼神密码安卓演示版（任务 6）。
 *
 * 流程：启动先显示汉语使用说明 → 点击“开始使用”打开前置摄像头 →
 * 5 点标定（中心/左/右/上/下）→ 九宫格 0.9 秒驻留选中 → 密码模式输入 1234。
 */
public class MainActivity extends Activity implements CameraBridgeViewBase.CvCameraViewListener2 {
    private static final int REQ_CAMERA = 1001;

    private static final int CAL_SETTLE = 0;
    private static final int CAL_COLLECT = 1;
    // 5 点标定：中心、左、右、上、下
    private static final int[] TARGET_R = {1, 1, 1, 0, 2};
    private static final int[] TARGET_C = {1, 0, 2, 1, 1};
    private static final String[] TARGET_NAME = {"中心", "左", "右", "上", "下"};

    private static final double DWELL_MS = 900.0;
    private static final double GRACE_MS = 450.0;
    private static final double COOLDOWN_MS = 200.0;

    private JavaCameraView cameraView;
    private TextView statusText;
    private View helpOverlay;
    private Button btnStart;
    private Button btnCalibrate;
    private Button btnZero;
    private Button btnMode;
    private Button btnClear;
    private Button btnHelp;

    private GazeTracker tracker;
    private final PasswordGate gate = new PasswordGate();
    private final Handler ui = new Handler(Looper.getMainLooper());

    private boolean cameraStarted = false;
    private boolean opencvReady = false;
    private volatile boolean helpShowing = true;
    private boolean passwordMode = false;

    // 标定状态
    private volatile boolean calibrating = false;
    private int calibTarget = 0;
    private int calibPhase = CAL_SETTLE;
    private long calibReadySince = -1;
    private long calibCollectStart = 0;
    private long calibDeadline = 0;
    private final List<float[]> calibSamples = new ArrayList<>();
    private final float[][] calibAvg = new float[5][2];

    // 凝视状态
    private int focusR = -1, focusC = -1;
    private double focusMs = 0.0;
    private int candR = -1, candC = -1, candN = 0;
    private int holdR = -1, holdC = -1;
    private double graceMs = 0.0;
    private double cooldownMs = 0.0;
    private long lastFrameMs = 0;

    // 绘制状态（由相机线程写，drawFrame 读）
    private boolean drawHot = false;
    private int drawHotR = -1, drawHotC = -1;
    private float drawProgress = 0f;

    // 最近一次选中的数字（演示模式提示）
    private int lastPickCell = -1;
    private long lastPickMs = 0;

    private volatile boolean pendingZero = false;

    private String lastStatus = "";
    private long lastStatusPostMs = 0;
    private long statusHoldUntil = 0;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        setContentView(R.layout.activity_main);

        statusText = findViewById(R.id.status_text);
        helpOverlay = findViewById(R.id.help_overlay);
        cameraView = findViewById(R.id.camera_view);
        btnStart = findViewById(R.id.btn_start);
        btnCalibrate = findViewById(R.id.btn_calibrate);
        btnZero = findViewById(R.id.btn_zero);
        btnMode = findViewById(R.id.btn_mode);
        btnClear = findViewById(R.id.btn_clear);
        btnHelp = findViewById(R.id.btn_help);

        cameraView.setCvCameraViewListener(this);
        cameraView.setCameraIndex(CameraBridgeViewBase.CAMERA_ID_FRONT);
        cameraView.setMaxFrameSize(640, 480);   // 手机端 640x480 足够，处理更流畅
        cameraView.setVisibility(View.GONE);

        // 注意：OpenCV 的 native 库在 onResume 的 ensureOpenCV() 里加载，
        // GazeTracker 的 CascadeClassifier 必须在 native 库加载之后才能创建。
        statusText.setText("正在加载 OpenCV…");

        btnStart.setOnClickListener(v -> onStartClicked());
        btnHelp.setOnClickListener(v -> onHelpClicked());
        btnCalibrate.setOnClickListener(v -> startCalibration());
        btnZero.setOnClickListener(v -> onZeroClicked());
        btnMode.setOnClickListener(v -> onModeClicked());
        btnClear.setOnClickListener(v -> onClearClicked());
    }

    @Override
    protected void onResume() {
        super.onResume();
        ensureOpenCV();
        ensureTracker();
        if (cameraStarted && opencvReady) {
            cameraView.enableView();
        }
    }

    /** OpenCV native 库加载完成后才能创建 CascadeClassifier。 */
    private void ensureTracker() {
        if (tracker != null || !opencvReady) return;
        tracker = new GazeTracker(this);
        if (!tracker.isLoaded()) {
            statusText.setText("级联文件加载失败");
            postStatus("级联文件加载失败");
        } else {
            statusText.setText("请阅读使用说明后点击【开始使用】");
            lastStatus = "请阅读使用说明后点击【开始使用】";
        }
    }

    @Override
    protected void onPause() {
        super.onPause();
        if (calibrating) {
            finishCalibration("相机暂停，标定已取消", false);
        }
        if (cameraStarted) cameraView.disableView();
    }

    private boolean ensureOpenCV() {
        if (opencvReady) return true;
        try {
            opencvReady = OpenCVLoader.initLocal();
            if (!opencvReady) opencvReady = OpenCVLoader.initDebug();
        } catch (Throwable t) {
            opencvReady = false;
        }
        if (!opencvReady) {
            Toast.makeText(this, R.string.opencv_failed, Toast.LENGTH_LONG).show();
        }
        return opencvReady;
    }

    private void onStartClicked() {
        if (!ensureOpenCV()) return;
        if (cameraStarted) {
            // 已经打开过相机：说明页再次点击“开始使用”只是继续
            hideHelp();
            return;
        }
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{Manifest.permission.CAMERA}, REQ_CAMERA);
            return;
        }
        startCamera();
    }

    private void startCamera() {
        if (!ensureOpenCV()) return;
        ensureTracker();
        if (tracker == null) return;
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            return;
        }
        if (cameraStarted) {
            hideHelp();
            return;
        }
        cameraView.setCameraPermissionGranted();
        cameraView.setVisibility(View.VISIBLE);
        cameraView.enableView();
        cameraStarted = true;
        hideHelp();
        postStatus("相机已启动。请点击【开始标定】做 5 点标定。");
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_CAMERA) {
            if (grantResults.length > 0 && grantResults[0] == PackageManager.PERMISSION_GRANTED) {
                startCamera();
            } else {
                Toast.makeText(this, R.string.camera_permission_denied, Toast.LENGTH_LONG).show();
            }
        }
    }

    private void hideHelp() {
        helpOverlay.setVisibility(View.GONE);
        helpShowing = false;
        postStatus("请点击【开始标定】完成 5 点标定");
    }

    private void onHelpClicked() {
        if (calibrating) {
            Toast.makeText(this, "标定中不能打开说明", Toast.LENGTH_SHORT).show();
            return;
        }
        if (helpOverlay.getVisibility() != View.VISIBLE) {
            helpOverlay.setVisibility(View.VISIBLE);
            helpShowing = true;
            postStatus("请阅读使用说明后点击【开始使用】");
        }
    }

    private void onZeroClicked() {
        if (calibrating) return;
        pendingZero = true;
    }

    private void onModeClicked() {
        if (calibrating) return;
        passwordMode = !passwordMode;
        gate.clear();
        resetDwell();
        postStatus(passwordMode ? "已进入密码输入模式" : "已进入视线演示模式");
    }

    private void onClearClicked() {
        if (calibrating) return;
        gate.clear();
        resetDwell();
        postStatus("PIN 已清空，请重新注视数字");
    }

    // ------------------------------------------------------------------
    // 5 点标定
    // ------------------------------------------------------------------
    private void startCalibration() {
        if (!cameraStarted) {
            postStatus("请先点击【开始使用】打开摄像头");
            return;
        }
        if (calibrating) return;
        if (tracker == null) {
            postStatus("OpenCV 未完成初始化，请重新打开应用");
            return;
        }
        if (!tracker.isLoaded()) {
            postStatus("级联文件加载失败，无法标定");
            return;
        }
        hideHelp();
        tracker.beginCalibration();
        calibrating = true;
        statusHoldUntil = 0;
        calibTarget = 0;
        calibPhase = CAL_SETTLE;
        calibReadySince = -1;
        calibCollectStart = 0;
        calibDeadline = nowMs() + 15000;
        calibSamples.clear();
        gate.clear();
        pendingZero = false;
        resetDwell();
        btnCalibrate.setEnabled(false);
        btnCalibrate.setText("标定中…");
        postStatus("标定 1/5：请注视【中心】黄色圆点");
    }

    private void finishCalibration(String message, boolean success) {
        calibrating = false;
        calibTarget = 0;
        resetDwell();
        statusHoldUntil = nowMs() + 3000;
        final boolean ok = success;
        runOnUiThread(() -> {
            btnCalibrate.setEnabled(true);
            btnCalibrate.setText(R.string.calibrate);
        });
        postStatus(message);
    }

    private void handleCalibration(GazeTracker.Result r, long now) {
        if (!calibrating || calibTarget < 0 || calibTarget >= 5) return;
        if (now > calibDeadline) {
            finishCalibration("标定失败：等待时间过长，请重试", false);
            return;
        }
        if (!r.faceFound || !r.hasPupil) {
            calibReadySince = -1;
            return;
        }
        if (calibPhase == CAL_SETTLE) {
            if (calibReadySince < 0) calibReadySince = now;
            if (now - calibReadySince < 600) return;
            calibPhase = CAL_COLLECT;
            calibCollectStart = now;
            calibSamples.clear();
            return;
        }

        // COLLECT
        if (now - calibCollectStart > 4000) {
            finishCalibration("标定失败：采集时间过长，请保持眼睛可见后重试", false);
            return;
        }
        calibSamples.add(new float[]{r.featX, r.featY});
        if (now - calibCollectStart < 1500) return;
        if (calibSamples.size() < 10) {
            finishCalibration("标定失败：有效样本太少，请重试", false);
            return;
        }

        float sx = 0f, sy = 0f;
        for (float[] s : calibSamples) {
            sx += s[0];
            sy += s[1];
        }
        int n = calibSamples.size();
        calibAvg[calibTarget][0] = sx / n;
        calibAvg[calibTarget][1] = sy / n;
        calibTarget++;
        calibPhase = CAL_SETTLE;
        calibReadySince = -1;
        calibCollectStart = 0;
        calibDeadline = now + 15000;
        calibSamples.clear();

        if (calibTarget >= 5) {
            finishCalibrationFromSamples();
        }
    }

    private void finishCalibrationFromSamples() {
        float cx = calibAvg[0][0], cy = calibAvg[0][1];
        float leftX = calibAvg[1][0], rightX = calibAvg[2][0];
        float upY = calibAvg[3][1], downY = calibAvg[4][1];
        if (Math.abs(rightX - leftX) < 0.01f || Math.abs(downY - upY) < 0.01f) {
            finishCalibration("标定失败：移动幅度太小，请重新标定（可稍大范围转动眼睛和头部）", false);
            return;
        }
        int signX = rightX >= leftX ? 1 : -1;
        int signY = downY >= upY ? 1 : -1;
        float scaleX = Math.max(0.02f, Math.max(Math.abs(rightX - cx), Math.abs(leftX - cx)));
        float scaleY = Math.max(0.02f, Math.max(Math.abs(downY - cy), Math.abs(upY - cy)));
        tracker.setCalibration(cx, cy, scaleX, scaleY, signX, signY);
        finishCalibration("标定完成！请注视九宫格中的数字约 0.9 秒选择", true);
    }

    // ------------------------------------------------------------------
    // 凝视选中
    // ------------------------------------------------------------------
    private void resetDwell() {
        focusR = focusC = -1;
        candR = candC = -1;
        candN = 0;
        holdR = holdC = -1;
        focusMs = 0.0;
        graceMs = 0.0;
        cooldownMs = 0.0;
        drawHot = false;
        drawHotR = drawHotC = -1;
        drawProgress = 0f;
    }

    private void handleDwell(GazeTracker.Result r, long now) {
        double dt = lastFrameMs <= 0 ? 0.0 : Math.min(200.0, Math.max(0.0, now - lastFrameMs));
        boolean eyesLost = !r.hasPupil;

        int rawR = -1, rawC = -1;
        boolean hasDir = false;
        if (tracker.hasCalibration() && r.faceFound && !eyesLost) {
            if (!(Math.abs(r.gazeX) < 0.15f && Math.abs(r.gazeY) < 0.15f)) {
                rawC = r.gazeX < -0.35f ? 0 : (r.gazeX > 0.35f ? 2 : 1);
                rawR = r.gazeY < -0.35f ? 0 : (r.gazeY > 0.35f ? 2 : 1);
                hasDir = true;
            }
        }

        if (hasDir) {
            if (holdR >= 0 && (rawR != holdR || rawC != holdC)) {
                holdR = holdC = -1;
            }
            boolean holding = holdR >= 0;
            if (rawR == focusR && rawC == focusC) {
                candN = 0;
            } else {
                if (rawR == candR && rawC == candC) candN++;
                else {
                    candR = rawR;
                    candC = rawC;
                    candN = 1;
                }
                if (focusR < 0 || candN >= 3) {
                    focusR = rawR;
                    focusC = rawC;
                    focusMs = 0.0;
                    candN = 0;
                }
            }
            graceMs = 0.0;
            if (cooldownMs > 0) cooldownMs = Math.max(0, cooldownMs - dt);
            if (focusR == rawR && focusC == rawC) {
                if (!holding && cooldownMs <= 0) {
                    focusMs += dt;
                    if (focusMs >= DWELL_MS) {
                        pickCell(focusR, focusC);
                        holdR = focusR;
                        holdC = focusC;
                        focusMs = 0.0;
                        cooldownMs = COOLDOWN_MS;
                    }
                }
                drawHot = true;
                drawHotR = focusR;
                drawHotC = focusC;
                drawProgress = (float) Math.min(1.0, focusMs / DWELL_MS);
            } else if (focusR >= 0) {
                drawHot = true;
                drawHotR = focusR;
                drawHotC = focusC;
                drawProgress = 0f;
            }
        } else if (eyesLost || !r.faceFound) {
            graceMs += dt;
            if (graceMs > GRACE_MS) {
                focusMs = 0.0;
                focusR = focusC = -1;
                candN = 0;
                holdR = holdC = -1;
            }
            if (focusR >= 0) {
                drawHot = true;
                drawHotR = focusR;
                drawHotC = focusC;
                drawProgress = (float) Math.min(1.0, focusMs / DWELL_MS);
            }
        } else {
            // 正前方待机区 / 未标定：进度回退
            graceMs = 0.0;
            focusMs = Math.max(0.0, focusMs - dt * 1.5);
            if (focusMs <= 0.0) {
                focusR = focusC = -1;
                candN = 0;
            }
            if (focusR >= 0) {
                drawHot = true;
                drawHotR = focusR;
                drawHotC = focusC;
                drawProgress = (float) Math.min(1.0, focusMs / DWELL_MS);
            }
        }
    }

    private void pickCell(int r, int c) {
        int cell = r * 3 + c + 1;
        if (passwordMode) {
            gate.inputDigit((char) ('0' + cell));
        } else {
            lastPickCell = cell;
            lastPickMs = nowMs();
        }
    }

    // ------------------------------------------------------------------
    // 相机回调与绘制
    // ------------------------------------------------------------------
    @Override
    public void onCameraViewStarted(int width, int height) {
        resetDwell();
        lastFrameMs = 0;
    }

    @Override
    public void onCameraViewStopped() {
    }

    @Override
    public Mat onCameraFrame(CameraBridgeViewBase.CvCameraViewFrame inputFrame) {
        Mat rgba = inputFrame.rgba();
        // 先左右镜像，后续检测/框/九宫格都在镜像图上，方向与用户看屏幕一致
        Core.flip(rgba, rgba, 1);

        if (helpShowing) return rgba;
        if (tracker == null) return rgba;

        long now = nowMs();
        if (pendingZero) {
            pendingZero = false;
            if (tracker.hasCalibration()) {
                tracker.recenter();
                resetDwell();
                postStatus("已取零位（当前视线作为中心）");
            } else {
                postStatus("请先完成 5 点标定");
            }
        }

        GazeTracker.Result r;
        try {
            r = tracker.process(rgba);
        } catch (Throwable t) {
            return rgba;
        }
        drawHot = false;
        drawHotR = drawHotC = -1;
        drawProgress = 0f;

        if (calibrating) {
            handleCalibration(r, now);
        } else {
            handleDwell(r, now);
        }

        drawFrame(rgba, r);
        updateStatus(r, now);
        lastFrameMs = now;
        return rgba;
    }

    private void drawFrame(Mat rgba, GazeTracker.Result r) {
        int w = rgba.cols();
        int h = rgba.rows();
        int gs = (int) Math.min(w * 0.78, h * 0.68);
        int gx = (w - gs) / 2;
        int gy = (int) ((h - gs) * 0.45);
        int cw = Math.max(1, gs / 3);

        // 人脸/眼睛/瞳孔框
        if (r.faceFound) {
            Imgproc.rectangle(rgba, new Point(r.face.x, r.face.y),
                    new Point(r.face.x + r.face.width, r.face.y + r.face.height),
                    new Scalar(255, 255, 0, 255), 2);
        }
        for (GazeTracker.EyeInfo e : r.eyes) {
            Imgproc.rectangle(rgba, new Point(e.box.x, e.box.y),
                    new Point(e.box.x + e.box.width, e.box.y + e.box.height),
                    new Scalar(255, 0, 0, 255), 2);
            if (e.hasPupil) {
                Imgproc.circle(rgba, e.pupil, 3, new Scalar(0, 0, 255, 255), -1);
            }
        }

        // 九宫格自动量程
        for (int rr = 0; rr < 3; rr++) {
            for (int cc = 0; cc < 3; cc++) {
                Rect cr = new Rect(gx + cc * cw, gy + rr * cw, cw, cw);
                boolean hot = drawHot && rr == drawHotR && cc == drawHotC;

                Mat roi = new Mat(rgba, cr);
                Mat lay = new Mat(roi.size(), rgba.type(),
                        hot ? new Scalar(0, 150, 0, 255) : new Scalar(50, 50, 50, 255));
                Core.addWeighted(roi, hot ? 0.55 : 0.78, lay, hot ? 0.45 : 0.22, 0, roi);
                roi.release();
                lay.release();

                Imgproc.rectangle(rgba, new Point(cr.x, cr.y),
                        new Point(cr.x + cr.width, cr.y + cr.height),
                        hot ? new Scalar(0, 230, 0, 255) : new Scalar(110, 110, 110, 255), 2);

                String label = String.valueOf(rr * 3 + cc + 1);
                double fs = Math.max(1.0, cr.height / 85.0);
                int th = Math.max(2, (int) (cr.height / 40.0));
                int[] baseline = new int[1];
                Size ts = Imgproc.getTextSize(label, Imgproc.FONT_HERSHEY_SIMPLEX, fs, th, baseline);
                Point org = new Point(cr.x + (cr.width - ts.width) / 2.0,
                        cr.y + (cr.height + ts.height) / 2.0);
                Imgproc.putText(rgba, label, org, Imgproc.FONT_HERSHEY_SIMPLEX, fs,
                        hot ? new Scalar(0, 255, 0, 255) : new Scalar(240, 240, 240, 255),
                        th, Imgproc.LINE_AA);

                if (hot) {
                    int barH = Math.max(6, cr.height / 22);
                    Imgproc.rectangle(rgba,
                            new Point(cr.x + 3, cr.y + 3),
                            new Point(cr.x + 3 + (int) ((cr.width - 6) * Math.max(0f, Math.min(1f, drawProgress))),
                                    cr.y + 3 + barH),
                            new Scalar(0, 255, 255, 255), -1);
                }
            }
        }

        // 视线十字（仅已标定时）
        if (tracker.hasCalibration() && !calibrating) {
            double cx = gx + gs / 2.0;
            double cy = gy + gs / 2.0;
            double px = cx + r.gazeX * gs * 0.45;
            double py = cy + r.gazeY * gs * 0.45;
            Imgproc.line(rgba, new Point(cx, cy), new Point(px, py),
                    new Scalar(0, 255, 0, 255), 2);
            Imgproc.circle(rgba, new Point(px, py), 5, new Scalar(0, 255, 0, 255), 2);
        }

        // 标定目标圆点
        if (calibrating && calibTarget >= 0 && calibTarget < 5) {
            int tr = TARGET_R[calibTarget], tc = TARGET_C[calibTarget];
            Rect cr = new Rect(gx + tc * cw, gy + tr * cw, cw, cw);
            Imgproc.rectangle(rgba, new Point(cr.x, cr.y),
                    new Point(cr.x + cr.width, cr.y + cr.height),
                    new Scalar(0, 255, 255, 255), 4);
            int rad = (int) (Math.min(cr.width, cr.height) * 0.12);
            Point center = new Point(cr.x + cr.width / 2.0, cr.y + cr.height / 2.0);
            Imgproc.circle(rgba, center, rad, new Scalar(0, 255, 255, 255), -1);
            Imgproc.circle(rgba, center, rad + 8, new Scalar(0, 220, 220, 255), 2);
        }

        // 检测数量（eyes/pupil）显示在顶部 Android TextView 状态栏里，避免与摄像头画面上的文字重叠
    }

    private void updateStatus(GazeTracker.Result r, long now) {
        if (now < statusHoldUntil) return;
        if (now - lastStatusPostMs < 200) return;
        lastStatusPostMs = now;
        StringBuilder sb = new StringBuilder();
        if (calibrating) {
            if (calibTarget >= 0 && calibTarget < 5) {
                sb.append("标定 ").append(calibTarget + 1).append("/5：请注视【")
                        .append(TARGET_NAME[calibTarget]).append("】黄色圆点（")
                        .append(calibPhase == CAL_COLLECT ? "采集中" : "准备").append("）");
            }
        } else if (!tracker.hasCalibration()) {
            sb.append("请点击【开始标定】完成 5 点标定");
        } else if (!r.faceFound) {
            sb.append("未检测到人脸，请调整距离和光线");
        } else if (!r.hasPupil) {
            sb.append("眼睛/瞳孔未检测到（可能眨眼），请保持眼睛睁开");
        } else {
            if (passwordMode) {
                sb.append("密码模式  ");
                if (gate.state() == 1) {
                    sb.append("ACCESS GRANTED");
                } else if (gate.state() == 2) {
                    sb.append("WRONG PASSWORD");
                } else {
                    sb.append("PIN: ");
                    for (int i = 0; i < PasswordGate.LEN; i++) {
                        sb.append(i < gate.entered().length() ? '*' : '_');
                    }
                }
            } else {
                sb.append("视线演示");
                if (lastPickCell > 0 && now - lastPickMs < 2500) {
                    sb.append("  选中 ").append(lastPickCell);
                }
            }
        }
        sb.append("  eyes=").append(r.eyeCount).append(" pupil=").append(r.pupilCount);
        postStatus(sb.toString());
    }

    private void postStatus(final String s) {
        if (s == null || s.equals(lastStatus)) return;
        lastStatus = s;
        ui.post(() -> statusText.setText(s));
    }

    private static long nowMs() {
        return System.nanoTime() / 1000000L;
    }
}
