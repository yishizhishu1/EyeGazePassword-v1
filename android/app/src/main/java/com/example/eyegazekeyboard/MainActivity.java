package com.example.eyegazekeyboard;

import android.Manifest;
import android.app.Activity;
import android.content.pm.PackageManager;
import android.hardware.Camera;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Surface;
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
    private static final String TAG = "GazeApp";

    private static final int CAL_SETTLE = 0;
    private static final int CAL_COLLECT = 1;
    // 5 点标定：中心、左、右、上、下
    private static final int[] TARGET_R = {1, 1, 1, 0, 2};
    private static final int[] TARGET_C = {1, 0, 2, 1, 1};
    private static final String[] TARGET_NAME = {"中心", "左", "右", "上", "下"};

    private static final double DWELL_MS = 900.0;
    private static final double GRACE_MS = 450.0;
    private static final double COOLDOWN_MS = 200.0;

    private FillJavaCameraView cameraView;
    private GazeOverlayView overlayView;
    private TextView statusText;
    private View helpOverlay;
    private Button btnStart;
    private Button btnCalibrate;
    private Button btnZero;
    private Button btnMode;
    private Button btnClear;
    private Button btnHelp;

    // 摄像头帧：Android Camera1 的预览回调是传感器方向，竖屏时需要先顺时针旋转再镜像
    private int cameraRotation = 90;
    private int defaultCameraRotation = 90;
    private Mat workFrame;   // 延迟到 OpenCV native 库加载完成后再创建
    private boolean rotationLocked = false;   // 检测到人脸后锁定画面旋转
    private int rotationProbeCount = 0;       // 已额外尝试过几个 90° 方向
    private long lastRotationProbeMs = 0;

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
        // 允许内容延伸到挖孔/刘海区域，横屏时左边不再留一条黑边
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(lp);
        }
        setContentView(R.layout.activity_main);

        statusText = findViewById(R.id.status_text);
        helpOverlay = findViewById(R.id.help_overlay);
        cameraView = findViewById(R.id.camera_view);
        overlayView = findViewById(R.id.overlay_view);
        btnStart = findViewById(R.id.btn_start);
        btnCalibrate = findViewById(R.id.btn_calibrate);
        btnZero = findViewById(R.id.btn_zero);
        btnMode = findViewById(R.id.btn_mode);
        btnClear = findViewById(R.id.btn_clear);
        btnHelp = findViewById(R.id.btn_help);

        cameraView.setCvCameraViewListener(this);

        // 竖屏：Camera1 的预览回调是传感器方向，需要先顺时针旋转到竖直，再左右镜像。
        // 前置传感器通常 orientation=270；官方公式得到逆时针 270° = 顺时针 90°。
        int frontId = CameraBridgeViewBase.CAMERA_ID_FRONT;
        int sensorOrientation = 270;
        boolean isFront = true;
        try {
            int n = Camera.getNumberOfCameras();
            Camera.CameraInfo info = new Camera.CameraInfo();
            for (int i = 0; i < n; i++) {
                Camera.getCameraInfo(i, info);
                if (info.facing == Camera.CameraInfo.CAMERA_FACING_FRONT) {
                    frontId = i;
                    sensorOrientation = info.orientation;
                    isFront = true;
                    break;
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "query camera info failed", t);
        }
        int displayDegrees = 0;
        try {
            switch (getWindowManager().getDefaultDisplay().getRotation()) {
                case Surface.ROTATION_90: displayDegrees = 90; break;
                case Surface.ROTATION_180: displayDegrees = 180; break;
                case Surface.ROTATION_270: displayDegrees = 270; break;
                default: displayDegrees = 0; break;
            }
        } catch (Throwable t) {
            // ignore
        }
        if (isFront) {
            int rotCCW = (sensorOrientation - displayDegrees + 360) % 360;
            cameraRotation = (360 - rotCCW) % 360;
        } else {
            cameraRotation = (sensorOrientation + displayDegrees) % 360;
        }
        Log.i(TAG, "frontId=" + frontId + " sensorOrientation=" + sensorOrientation
                + " displayDegrees=" + displayDegrees + " rotationCW=" + cameraRotation);
        defaultCameraRotation = cameraRotation;
        cameraView.setCameraIndex(frontId);
        cameraView.setFrameRotation(cameraRotation);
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
        hideSystemUi();
        ensureOpenCV();
        ensureTracker();
        if (cameraStarted && opencvReady) {
            cameraView.enableView();
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideSystemUi();
    }

    /** 隐藏状态栏/导航栏，让相机预览和九宫格铺满屏幕。 */
    @SuppressWarnings("deprecation")
    private void hideSystemUi() {
        getWindow().getDecorView().setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                        | View.SYSTEM_UI_FLAG_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                        | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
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
        overlayView.setVisibility(View.VISIBLE);
        rotationLocked = false;
        rotationProbeCount = 0;
        cameraRotation = defaultCameraRotation;
        cameraView.setFrameRotation(cameraRotation);
        lastRotationProbeMs = nowMs();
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
                // 标定把左右/上下格中心分别映射到 ±1，格子的几何边界就在 ±0.5；
                // 用 0.5 做死区，选中分界才和屏幕上看到的九宫格边界对齐。
                rawC = r.gazeX < -0.5f ? 0 : (r.gazeX > 0.5f ? 2 : 1);
                rawR = r.gazeY < -0.5f ? 0 : (r.gazeY > 0.5f ? 2 : 1);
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
        Mat raw = inputFrame.rgba();
        Mat rgba;
        try {
            if (workFrame == null) workFrame = new Mat();
            // 先按传感器方向转到竖直，再左右镜像
            switch (cameraRotation) {
                case 90:
                    Core.rotate(raw, workFrame, Core.ROTATE_90_CLOCKWISE);
                    break;
                case 180:
                    Core.rotate(raw, workFrame, Core.ROTATE_180);
                    break;
                case 270:
                    Core.rotate(raw, workFrame, Core.ROTATE_90_COUNTERCLOCKWISE);
                    break;
                default:
                    raw.copyTo(workFrame);
                    break;
            }
            Core.flip(workFrame, workFrame, 1);
            rgba = workFrame;
        } catch (Throwable t) {
            return raw;
        }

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

        // 兜底：如果 CameraInfo 给出的方向仍找不到人脸，最多额外尝试 3 个 90° 方向，
        // 一旦检测到人脸就锁定；若四个方向都没找到，就回到 CameraInfo 的方向并停止探测，
        // 避免用户在画面外时预览一直转。
        if (r.faceFound) {
            rotationLocked = true;
        } else if (!rotationLocked && now - lastRotationProbeMs > 1500) {
            if (rotationProbeCount < 3) {
                rotationProbeCount++;
                cameraRotation = (cameraRotation + 90) % 360;
                lastRotationProbeMs = now;
                if (cameraView != null) cameraView.setFrameRotation(cameraRotation);
                Log.i(TAG, "auto-rotate probe " + rotationProbeCount + " -> " + cameraRotation + " degree");
            } else {
                cameraRotation = defaultCameraRotation;
                lastRotationProbeMs = now;
                rotationLocked = true;
                if (cameraView != null) cameraView.setFrameRotation(cameraRotation);
                Log.i(TAG, "auto-rotate probe exhausted, back to " + cameraRotation + " degree");
            }
        }

        drawHot = false;
        drawHotR = drawHotC = -1;
        drawProgress = 0f;

        if (calibrating) {
            handleCalibration(r, now);
        } else {
            handleDwell(r, now);
        }

        int overlayTargetR = -1, overlayTargetC = -1;
        if (calibrating && calibTarget >= 0 && calibTarget < 5) {
            overlayTargetR = TARGET_R[calibTarget];
            overlayTargetC = TARGET_C[calibTarget];
        }
        overlayView.setState(calibrating, overlayTargetR, overlayTargetC,
                drawHot, drawHotR, drawHotC, drawProgress,
                r.gazeX, r.gazeY, tracker.hasCalibration());

        drawFrame(rgba, r);
        updateStatus(r, now);
        lastFrameMs = now;
        return rgba;
    }

    private void drawFrame(Mat rgba, GazeTracker.Result r) {
        // 九宫格、进度、标定目标、视线十字由 GazeOverlayView 用屏幕坐标绘制，
        // 这里只在摄像头帧上画人脸/眼睛/瞳孔检测框。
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
        } else if (!r.faceFound) {
            sb.append(rotationLocked
                    ? "未检测到人脸，请调整距离和光线"
                    : "未检测到人脸，正在自动匹配画面方向…");
        } else if (!r.hasPupil) {
            sb.append("眼睛/瞳孔未检测到（可能眨眼），请保持眼睛睁开");
        } else if (!tracker.hasCalibration()) {
            sb.append("请点击【开始标定】完成 5 点标定");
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
