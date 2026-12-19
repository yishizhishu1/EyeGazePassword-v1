package com.example.eyegazekeyboard;

import android.content.Context;
import android.util.Log;

import org.opencv.core.Core;
import org.opencv.core.CvType;
import org.opencv.core.Mat;
import org.opencv.core.MatOfRect;
import org.opencv.core.Point;
import org.opencv.core.Rect;
import org.opencv.core.Scalar;
import org.opencv.core.Size;
import org.opencv.imgproc.Imgproc;
import org.opencv.imgproc.Moments;
import org.opencv.objdetect.CascadeClassifier;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;

/**
 * 安卓端视线估计（Haar 找脸、眼睛 + 阈值/椭圆掩码找瞳孔 + 眼/头融合）。
 *
 * 这是桌面 GazeTracker 的 Java 精简版：
 *   - 每帧返回人脸框、眼睛框、瞳孔点；
 *   - 眼通道 = 瞳孔相对眼框中心的偏移；
 *   - 头通道 = 脸框相对中立位的平移（0.7）+ 眼中点相对脸框的转角代理（0.3）；
 *   - 融合特征 = 0.55 * 眼 + 0.55 * 头；
 *   - 5 点标定后，用中心 + 两轴量程把融合特征映射到 [-1,1]。
 */
public class GazeTracker {
    private static final String TAG = "GazeTracker";

    private static final float kEyeWeight = 0.55f;
    private static final float kHeadWeight = 0.55f;
    private static final float kTransWeight = 0.70f;
    private static final float kPoseWeight = 0.30f;

    public static class EyeInfo {
        public Rect box = new Rect();
        public Point pupil = new Point();
        public boolean hasPupil = false;
    }

    public static class Result {
        public boolean faceFound = false;
        public Rect face = new Rect();
        public final List<EyeInfo> eyes = new ArrayList<>();
        public int eyeCount = 0;
        public int pupilCount = 0;
        public boolean hasPupil = false;
        public float rawEyeX, rawEyeY;
        public float rawHeadX, rawHeadY;
        public float featX, featY;
        public float gazeX, gazeY;
        public boolean calibrated = false;
    }

    private final CascadeClassifier faceCascade = new CascadeClassifier();
    private final CascadeClassifier eyeCascade = new CascadeClassifier();
    private boolean loaded = false;

    // 头部中立位与结构偏置
    private float headRefX, headRefY;
    private boolean headRefInit = false;
    private float poseBiasX, poseBiasY;
    private boolean poseBiasInit = false;

    // 标定结果：raw feature -> gaze
    private boolean calibValid = false;
    private float calibCenterX, calibCenterY;
    private float calibScaleX = 0.2f, calibScaleY = 0.2f;
    private int calibSignX = 1, calibSignY = 1;

    // 平滑
    private float smoothGazeX = 0f, smoothGazeY = 0f;
    private float lastFeatX = 0f, lastFeatY = 0f;
    private float lastEyeX = 0f, lastEyeY = 0f;
    private boolean lastEyeValid = false;

    public GazeTracker(Context ctx) {
        try {
            File dir = new File(ctx.getFilesDir(), "haarcascades");
            if (!dir.exists()) dir.mkdirs();
            String[] names = {
                    "haarcascade_frontalface_alt2.xml",
                    "haarcascade_eye_tree_eyeglasses.xml",
                    "haarcascade_eye.xml"
            };
            for (String name : names) {
                File out = new File(dir, name);
                if (!out.exists() || out.length() < 1000) {
                    try (InputStream in = ctx.getAssets().open("haarcascades/" + name);
                         OutputStream os = new FileOutputStream(out)) {
                        byte[] buf = new byte[8192];
                        int n;
                        while ((n = in.read(buf)) > 0) os.write(buf, 0, n);
                    }
                }
            }
            faceCascade.load(new File(dir, "haarcascade_frontalface_alt2.xml").getAbsolutePath());
            eyeCascade.load(new File(dir, "haarcascade_eye_tree_eyeglasses.xml").getAbsolutePath());
            if (eyeCascade.empty())
                eyeCascade.load(new File(dir, "haarcascade_eye.xml").getAbsolutePath());
            loaded = !faceCascade.empty() && !eyeCascade.empty();
        } catch (Throwable t) {
            Log.e(TAG, "load cascades failed", t);
            loaded = false;
        }
    }

    public boolean isLoaded() { return loaded; }
    public boolean hasCalibration() { return calibValid; }

    /** 开始新的 5 点标定：以当前头位为中立位，清掉旧标定。 */
    public void beginCalibration() {
        headRefInit = false;
        poseBiasInit = false;
        calibValid = false;
        smoothGazeX = smoothGazeY = 0f;
        lastEyeValid = false;
    }

    /** 5 点标定完成后设置中心与两轴量程（sign 处理左右/上下方向）。 */
    public void setCalibration(float centerX, float centerY, float scaleX, float scaleY,
                               int signX, int signY) {
        calibCenterX = centerX;
        calibCenterY = centerY;
        calibScaleX = Math.max(0.02f, scaleX);
        calibScaleY = Math.max(0.02f, scaleY);
        calibSignX = signX >= 0 ? 1 : -1;
        calibSignY = signY >= 0 ? 1 : -1;
        calibValid = true;
        smoothGazeX = smoothGazeY = 0f;
    }

    /** 取零位：把当前看正前方时的融合特征当作中心，只平移不改量程。 */
    public void recenter() {
        if (!calibValid) return;
        calibCenterX = lastFeatX;
        calibCenterY = lastFeatY;
        smoothGazeX = smoothGazeY = 0f;
    }

    public float getLastFeatX() { return lastFeatX; }
    public float getLastFeatY() { return lastFeatY; }

    public Result process(Mat rgba) {
        Result res = new Result();
        res.calibrated = calibValid;
        res.gazeX = smoothGazeX;
        res.gazeY = smoothGazeY;
        if (!loaded || rgba == null || rgba.empty()) return res;

        Mat gray = new Mat();
        Imgproc.cvtColor(rgba, gray, Imgproc.COLOR_RGBA2GRAY);
        Imgproc.equalizeHist(gray, gray);

        MatOfRect faceRects = new MatOfRect();
        faceCascade.detectMultiScale(gray, faceRects, 1.1, 5, 0, new Size(80, 80));
        Rect[] faces = faceRects.toArray();
        if (faces.length == 0) {
            smoothGazeX *= 0.9f;
            smoothGazeY *= 0.9f;
            res.gazeX = smoothGazeX;
            res.gazeY = smoothGazeY;
            gray.release();
            return res;
        }

        Rect face = faces[0];
        for (Rect r : faces) {
            if (r.area() > face.area()) face = r;
        }
        res.faceFound = true;
        res.face = face;

        float faceW = Math.max(1f, face.width);
        float faceH = Math.max(1f, face.height);
        float fcx = face.x + face.width * 0.5f;
        float fcy = face.y + face.height * 0.5f;

        // ---- 头通道：平移 ----
        if (!headRefInit) {
            headRefX = fcx;
            headRefY = fcy;
            headRefInit = true;
        }
        float tx = (fcx - headRefX) / faceW;
        float ty = (fcy - headRefY) / faceH;

        // ---- 人眼检测：人脸框上半区域 ----
        Rect upper = clampRect(new Rect(face.x, face.y, face.width,
                (int) (face.height * 0.55f)), gray.cols(), gray.rows());
        MatOfRect eyeRects = new MatOfRect();
        if (upper.width > 8 && upper.height > 8) {
            Mat upperMat = gray.submat(upper);
            eyeCascade.detectMultiScale(upperMat, eyeRects, 1.1, 4, 0,
                    new Size(Math.max(10, face.width / 12), Math.max(10, face.height / 14)));
            upperMat.release();
        }
        Rect[] es = eyeRects.toArray();

        float sumEyeX = 0f, sumEyeY = 0f;
        int pupilN = 0;
        float sumEyeMidX = 0f, sumEyeMidY = 0f;
        int eyeN = 0;
        for (Rect er : es) {
            EyeInfo info = new EyeInfo();
            info.box = new Rect(er.x + upper.x, er.y + upper.y, er.width, er.height);
            info.hasPupil = findPupil(gray, info.box, info.pupil);
            res.eyes.add(info);
            eyeN++;
            sumEyeMidX += info.box.x + info.box.width * 0.5f;
            sumEyeMidY += info.box.y + info.box.height * 0.5f;
            if (info.hasPupil) {
                float nx = (float) ((info.pupil.x - (info.box.x + info.box.width * 0.5)) /
                        Math.max(1.0, info.box.width * 0.5));
                float ny = (float) ((info.pupil.y - (info.box.y + info.box.height * 0.5)) /
                        Math.max(1.0, info.box.height * 0.5));
                sumEyeX += nx;
                sumEyeY += ny;
                pupilN++;
            }
        }
        res.eyeCount = eyeN;
        res.pupilCount = pupilN;

        // ---- 眼通道 ----
        float rawEyeX = lastEyeX, rawEyeY = lastEyeY;
        if (pupilN > 0) {
            rawEyeX = sumEyeX / pupilN;
            rawEyeY = sumEyeY / pupilN;
            lastEyeX = rawEyeX;
            lastEyeY = rawEyeY;
            lastEyeValid = true;
        } else {
            lastEyeValid = false;
        }
        res.hasPupil = pupilN > 0;
        res.rawEyeX = rawEyeX;
        res.rawEyeY = rawEyeY;

        // ---- 头通道：转角代理 ----
        float eyeMidX = eyeN > 0 ? sumEyeMidX / eyeN : fcx;
        float eyeMidY = eyeN > 0 ? sumEyeMidY / eyeN : fcy;
        float relX = (eyeMidX - fcx) / faceW;
        float relY = (eyeMidY - fcy) / faceH;
        if (!poseBiasInit) {
            poseBiasX = relX;
            poseBiasY = relY;
            poseBiasInit = true;
        }
        float px = -(relX - poseBiasX);
        float py = -(relY - poseBiasY);
        float headX = kTransWeight * tx + kPoseWeight * px;
        float headY = kTransWeight * ty + kPoseWeight * py;
        res.rawHeadX = headX;
        res.rawHeadY = headY;

        // ---- 融合特征 ----
        float featX = kEyeWeight * rawEyeX + kHeadWeight * headX;
        float featY = kEyeWeight * rawEyeY + kHeadWeight * headY;
        res.featX = featX;
        res.featY = featY;
        lastFeatX = featX;
        lastFeatY = featY;

        // ---- 标定映射 ----
        if (calibValid && res.hasPupil && faceFoundOk(face)) {
            float gx = calibSignX * (featX - calibCenterX) / calibScaleX;
            float gy = calibSignY * (featY - calibCenterY) / calibScaleY;
            gx = clamp(gx, -1f, 1f);
            gy = clamp(gy, -1f, 1f);
            smoothGazeX = smoothGazeX * 0.7f + gx * 0.3f;
            smoothGazeY = smoothGazeY * 0.7f + gy * 0.3f;
        } else {
            smoothGazeX *= 0.9f;
            smoothGazeY *= 0.9f;
        }
        res.gazeX = smoothGazeX;
        res.gazeY = smoothGazeY;
        res.calibrated = calibValid;

        gray.release();
        return res;
    }

    private boolean faceFoundOk(Rect face) {
        return face.width >= 40 && face.height >= 40;
    }

    /** 只在眼框内切椭圆掩码，阈值后取暗像素质心（避免镜框/眼角静态暗块）。 */
    private boolean findPupil(Mat gray, Rect eye, Point out) {
        if (eye.width < 8 || eye.height < 8) return false;
        Mat roi = gray.submat(eye);
        Mat blur = new Mat();
        Imgproc.GaussianBlur(roi, blur, new Size(5, 5), 0);

        Mat bin = new Mat();
        Imgproc.threshold(blur, bin, 0, 255, Imgproc.THRESH_BINARY_INV + Imgproc.THRESH_OTSU);

        Mat mask = Mat.zeros(bin.size(), CvType.CV_8UC1);
        Imgproc.ellipse(mask, new Point(bin.cols() / 2.0, bin.rows() / 2.0),
                new Size(Math.max(1, bin.cols() / 2 - 1), Math.max(1, bin.rows() / 2 - 1)),
                0, 0, 360, new Scalar(255), Core.FILLED);
        Core.bitwise_and(bin, mask, bin);

        Mat kernel = Imgproc.getStructuringElement(Imgproc.MORPH_ELLIPSE, new Size(3, 3));
        Imgproc.morphologyEx(bin, bin, Imgproc.MORPH_OPEN, kernel);

        double ratio = Core.countNonZero(bin) / (double) Math.max(1, bin.rows() * bin.cols());
        boolean ok = false;
        if (ratio >= 0.02 && ratio <= 0.6) {
            Moments m = Imgproc.moments(bin, true);
            if (m.m00 >= 5) {
                out.x = eye.x + m.m10 / m.m00;
                out.y = eye.y + m.m01 / m.m00;
                ok = true;
            }
        }
        roi.release();
        blur.release();
        bin.release();
        mask.release();
        kernel.release();
        return ok;
    }

    private static Rect clampRect(Rect r, int w, int h) {
        int x = Math.max(0, r.x);
        int y = Math.max(0, r.y);
        int x2 = Math.min(w, r.x + r.width);
        int y2 = Math.min(h, r.y + r.height);
        return new Rect(x, y, Math.max(0, x2 - x), Math.max(0, y2 - y));
    }

    private static float clamp(float v, float lo, float hi) {
        return Math.max(lo, Math.min(hi, v));
    }
}
