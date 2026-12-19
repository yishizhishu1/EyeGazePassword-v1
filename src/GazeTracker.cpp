#include "GazeTracker.h"
#include <algorithm>
#include <cmath>
#include <iostream>

bool GazeTracker::load(const std::string& cascadeDir)
{
    // 人脸级联分类器（OpenCV 自带，训练好的 xml 文件）
    bool okFace = faceCascade_.load(cascadeDir + "/haarcascade_frontalface_alt2.xml");
    // 戴眼镜也能识别的眼睛分类器
    bool okEye  = eyeCascade_.load(cascadeDir + "/haarcascade_eye_tree_eyeglasses.xml");
    if (!okEye)  // 退而求其次
        okEye = eyeCascade_.load(cascadeDir + "/haarcascade_eye.xml");

#ifdef EYEGAZE_USE_DLIB
    // 可选：dlib 68 点关键点模型（与 haarcascades 同级）。找不到时回退 Haar 找眼。
    landmarkOk_ = false;
    std::string base = cascadeDir;
    while (!base.empty() && (base.back() == '/' || base.back() == '\\')) base.pop_back();
    const std::string hc = "haarcascades";
    if (base.size() >= hc.size() && base.compare(base.size() - hc.size(), hc.size(), hc) == 0) {
        base = base.substr(0, base.size() - hc.size());
        while (!base.empty() && (base.back() == '/' || base.back() == '\\')) base.pop_back();
    }
    const std::string cands[] = {
        base + "/shape_predictor_68_face_landmarks.dat",
        base + "/../shape_predictor_68_face_landmarks.dat",
        "data/shape_predictor_68_face_landmarks.dat",
    };
    for (const auto& p : cands) {
        try {
            dlib::deserialize(p) >> landmarkPredictor_;
            landmarkOk_ = true;
            std::cout << "[INFO] dlib 68-point landmark model loaded: " << p << "\n";
            break;
        } catch (const std::exception&) {
            // 继续试下一个路径
        }
    }
    if (!landmarkOk_)
        std::cout << "[WARN] dlib landmark model not found, fallback to Haar eyes\n";
#else
    std::cout << "[INFO] built without dlib; using Haar eyes\n";
#endif
    return okFace && okEye;
}

float GazeTracker::autoRange(float v, float& ext, float floorVal, float gain)
{
    v = std::max(-1.f, std::min(1.f, v));
    // 历史极值每帧遗忘 0.05%，保证量程跟着使用者的实际活动范围走
    ext = std::max(std::fabs(v), ext * 0.9995f);
    ext = std::max(ext, floorVal);
    float n = v / ext * gain;
    return std::max(-1.f, std::min(1.f, n));
}

// ==================== 引导式标定 ====================
// 5 点眼标定 + 5 点头标定，每点先用中位数剔除眨眼/误检，再求中心与量程。
// 标定结果存在 data/calibration.yml，下次启动自动加载；按 C 可重取零位，X 清除。

float GazeTracker::medianValue(std::vector<float>& v)
{
    if (v.empty()) return 0.f;
    size_t mid = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + mid, v.end());
    float m = v[mid];
    if (v.size() % 2 == 0) {
        std::nth_element(v.begin(), v.begin() + (mid - 1), v.end());
        m = 0.5f * (m + v[mid - 1]);
    }
    return m;
}

cv::Point2f GazeTracker::medianPoint(std::vector<cv::Point2f>& v)
{
    std::vector<float> xs, ys;
    xs.reserve(v.size());
    ys.reserve(v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        xs.push_back(v[i].x);
        ys.push_back(v[i].y);
    }
    return cv::Point2f(medianValue(xs), medianValue(ys));
}

void GazeTracker::resetUncalibratedRefs()
{
    // 已标定通道的原始值依赖当前参考零位；重取零位/取消标定时不能把它重置，
    // 否则下一帧参考被重新初始化，已保存的 center 就对不上了。
    if (!calib_.eyeValid)  eyeBiasInit_ = false;
    if (!calib_.headValid) { headRefInit_ = false; poseBiasInit_ = false; }
}

void GazeTracker::startCalibration()
{
    calibPhase_ = CalibPhase::Prepare;
    calibIndex_ = 0;
    calibPhaseFrames_ = 0;
    calibFinished_ = false;
    calibEyeOk_ = false;
    calibHeadOk_ = false;
    calibFreezeRef_ = false;
    for (int i = 0; i < kCalibSteps; ++i) {
        calibEyeSamples_[i].clear();
        calibHeadSamples_[i].clear();
    }
    guideSamples_.clear();
    smoothGaze_ = cv::Point2f(0.f, 0.f);
    smoothHead_ = cv::Point2f(0.f, 0.f);
    lastCtl_ = cv::Point2f(0.f, 0.f);
}

void GazeTracker::cancelCalibration()
{
    bool wasRunning = isCalibrating();
    calibPhase_ = CalibPhase::Idle;
    calibIndex_ = 0;
    calibPhaseFrames_ = 0;
    calibFinished_ = false;
    calibFreezeRef_ = false;
    for (int i = 0; i < kCalibSteps; ++i) {
        calibEyeSamples_[i].clear();
        calibHeadSamples_[i].clear();
    }
    guideSamples_.clear();
    if (wasRunning && (!calib_.eyeValid || !calib_.headValid))
        resetUncalibratedRefs();
}

void GazeTracker::clearCalibration()
{
    calib_ = CalibData();
    calibEyeOk_ = false;
    calibHeadOk_ = false;
    cancelCalibration();
    resetHeadReference();
    // 回到自动量程时让历史极值从默认值重新收敛，避免沿用旧标定时期的值
    extX_ = 0.30f; extY_ = 0.30f;
    extTx_ = 0.10f; extTy_ = 0.10f;
    extPx_ = 0.006f; extPy_ = 0.006f;
    smoothGaze_ = cv::Point2f(0.f, 0.f);
    smoothHead_ = cv::Point2f(0.f, 0.f);
    lastCtl_ = cv::Point2f(0.f, 0.f);
}

void GazeTracker::recenterCalibration()
{
    // 已标定通道：把“当前原始值”当作新的中心，只平移不改变量程
    if (calib_.eyeValid)  calib_.eyeCenter  = rawEye_;
    if (calib_.headValid) calib_.headCenter = rawHead_;
    // 自动量程通道：重新收敛零位（已标定通道的基准保持不变）
    resetUncalibratedRefs();
    smoothGaze_ = cv::Point2f(0.f, 0.f);
    smoothHead_ = cv::Point2f(0.f, 0.f);
    lastCtl_ = cv::Point2f(0.f, 0.f);
}

float GazeTracker::calibProgress() const
{
    if (calibPhase_ == CalibPhase::Collect)
        return std::min(1.f, (float)calibPhaseFrames_ / (float)kCalibCollectFrames);
    if (calibPhase_ == CalibPhase::Idle)
        return 1.f;
    return 0.f;
}

void GazeTracker::calibTargetCell(int& r, int& c) const
{
    static const int cells[kCalibSteps][2] = {
        {1, 1},  // 中心
        {1, 0},  // 左
        {1, 2},  // 右
        {0, 1},  // 上
        {2, 1},  // 下
    };
    int i = ((calibIndex_ % kCalibSteps) + kCalibSteps) % kCalibSteps;
    r = cells[i][0];
    c = cells[i][1];
}

bool GazeTracker::consumeCalibFinished()
{
    bool f = calibFinished_;
    calibFinished_ = false;
    return f;
}

void GazeTracker::updateCalibration(const cv::Point2f& eye, const cv::Point2f& head,
                                    bool eyeOk, bool headOk)
{
    if (calibPhase_ == CalibPhase::Idle) return;

    if (calibPhase_ == CalibPhase::Prepare) {
        if (++calibPhaseFrames_ >= kCalibPrepareFrames) {
            // 准备结束，重取未标定通道的中立位；已标定通道保留原基准，
            // 新头相位的中心点采样会重新确定 headCenter。
            resetUncalibratedRefs();
            calibPhase_ = CalibPhase::Settle;
            calibPhaseFrames_ = 0;
        }
        return;
    }

    if (calibPhase_ == CalibPhase::Settle) {
        if (++calibPhaseFrames_ >= kCalibSettleFrames) {
            calibPhase_ = CalibPhase::Collect;
            calibPhaseFrames_ = 0;
        }
        return;
    }

    // Collect：眼相位只收眼，头相位只收头
    if (calibIndex_ < kCalibSteps) {
        if (eyeOk) calibEyeSamples_[calibIndex_].push_back(eye);
    } else {
        if (headOk) calibHeadSamples_[calibIndex_ - kCalibSteps].push_back(head);
    }

    if (++calibPhaseFrames_ < kCalibCollectFrames) return;

    // 当前点完成，进入下一点
    ++calibIndex_;
    calibPhaseFrames_ = 0;
    if (calibIndex_ == kCalibSteps) {
        // 进入头相位前冻结中立位，否则中立位会跟着头动，量程被吃掉
        calibFreezeRef_ = true;
    }
    if (calibIndex_ >= 2 * kCalibSteps) {
        finishCalibration();
        calibPhase_ = CalibPhase::Idle;
        calibIndex_ = 0;
        calibFinished_ = true;
        calibFreezeRef_ = false;
    } else {
        calibPhase_ = CalibPhase::Settle;
    }
}

void GazeTracker::finishCalibration()
{
    CalibData nd = calib_;   // 从旧值开始：某个通道失败时保留旧标定
    calibEyeOk_ = false;
    calibHeadOk_ = false;

    // ---- 眼通道 ----
    cv::Point2f eyeMed[kCalibSteps];
    bool eyeEnough = true;
    for (int i = 0; i < kCalibSteps; ++i) {
        if ((int)calibEyeSamples_[i].size() < kCalibMinSamples) { eyeEnough = false; break; }
        eyeMed[i] = medianPoint(calibEyeSamples_[i]);
    }
    if (eyeEnough) {
        float sx = std::max(std::fabs(eyeMed[1].x - eyeMed[0].x),
                            std::fabs(eyeMed[2].x - eyeMed[0].x));
        float upY = std::fabs(eyeMed[3].y - eyeMed[0].y);
        float downY = std::fabs(eyeMed[4].y - eyeMed[0].y);
        float sy = std::max(upY, downY);
        if (sx >= kMinEyeScale || sy >= kMinEyeScale) {
            nd.eyeValid  = true;
            nd.eyeCenter = eyeMed[0];
            nd.eyeScale  = cv::Point2f(std::max(sx, kMinEyeScale),
                                       std::max(sy, kMinEyeScale));
            // 上/下分别归一化，避免只向下动作很大时把上排的映射压小
            nd.eyeScaleUpY   = std::max(upY, kMinEyeScale);
            nd.eyeScaleDownY = std::max(downY, kMinEyeScale);
            calibEyeOk_ = true;
        }
    }

    // ---- 头通道 ----
    cv::Point2f headMed[kCalibSteps];
    bool headEnough = true;
    for (int i = 0; i < kCalibSteps; ++i) {
        if ((int)calibHeadSamples_[i].size() < kCalibMinSamples) { headEnough = false; break; }
        headMed[i] = medianPoint(calibHeadSamples_[i]);
    }
    if (headEnough) {
        float sx = std::max(std::fabs(headMed[1].x - headMed[0].x),
                            std::fabs(headMed[2].x - headMed[0].x));
        float upY = std::fabs(headMed[3].y - headMed[0].y);
        float downY = std::fabs(headMed[4].y - headMed[0].y);
        float sy = std::max(upY, downY);
        if (sx >= kMinHeadScale && sy >= kMinHeadScale) {
            nd.headValid  = true;
            nd.headCenter = headMed[0];
            nd.headScale  = cv::Point2f(std::max(sx, kMinHeadScale),
                                        std::max(sy, kMinHeadScale));
            nd.headScaleUpY   = std::max(upY, kMinHeadScale);
            nd.headScaleDownY = std::max(downY, kMinHeadScale);
            calibHeadOk_ = true;
        }
    }

    calib_ = nd;
    smoothGaze_ = cv::Point2f(0.f, 0.f);
    smoothHead_ = cv::Point2f(0.f, 0.f);
    lastCtl_ = cv::Point2f(0.f, 0.f);

    // 头部参考框：取标定中心点期间脸框的中位数（失败时保留旧参考框）
    if (!guideSamples_.empty()) {
        std::vector<int> xs, ys, ws, hs;
        xs.reserve(guideSamples_.size()); ys.reserve(guideSamples_.size());
        ws.reserve(guideSamples_.size()); hs.reserve(guideSamples_.size());
        for (const auto& g : guideSamples_) {
            xs.push_back(g.x); ys.push_back(g.y);
            ws.push_back(g.width); hs.push_back(g.height);
        }
        auto med = [](std::vector<int>& a) {
            std::sort(a.begin(), a.end());
            return a[a.size() / 2];
        };
        cv::Rect fg(med(xs), med(ys), med(ws), med(hs));
        if (fg.width > 0 && fg.height > 0) {
            calib_.faceGuide = fg;
            calib_.hasFaceGuide = true;
        }
        guideSamples_.clear();
    }
}

bool GazeTracker::saveCalibration(const std::string& path) const
{
    if (!calib_.eyeValid && !calib_.headValid) return false;
    cv::FileStorage fs(path, cv::FileStorage::WRITE);
    if (!fs.isOpened()) return false;
    fs << "eyeValid"   << (int)calib_.eyeValid;
    fs << "headValid"  << (int)calib_.headValid;
    fs << "eyeCenter"  << calib_.eyeCenter;
    fs << "eyeScale"   << calib_.eyeScale;
    fs << "eyeScaleUpY"   << calib_.eyeScaleUpY;
    fs << "eyeScaleDownY" << calib_.eyeScaleDownY;
    fs << "headCenter" << calib_.headCenter;
    fs << "headScale"  << calib_.headScale;
    fs << "headScaleUpY"   << calib_.headScaleUpY;
    fs << "headScaleDownY" << calib_.headScaleDownY;
    if (calib_.hasFaceGuide) {
        fs << "guideX" << calib_.faceGuide.x
           << "guideY" << calib_.faceGuide.y
           << "guideW" << calib_.faceGuide.width
           << "guideH" << calib_.faceGuide.height;
    }
    return true;
}

bool GazeTracker::loadCalibration(const std::string& path)
{
    cv::FileStorage fs(path, cv::FileStorage::READ);
    if (!fs.isOpened()) return false;
    CalibData d;
    int ev = 0, hv = 0;
    fs["eyeValid"]  >> ev;
    fs["headValid"] >> hv;
    d.eyeValid  = (ev != 0);
    d.headValid = (hv != 0);
    fs["eyeCenter"]  >> d.eyeCenter;
    fs["eyeScale"]   >> d.eyeScale;
    fs["headCenter"] >> d.headCenter;
    fs["headScale"]  >> d.headScale;
    try {
        if (!fs["eyeScaleUpY"].empty())   fs["eyeScaleUpY"]   >> d.eyeScaleUpY;
        if (!fs["eyeScaleDownY"].empty()) fs["eyeScaleDownY"] >> d.eyeScaleDownY;
        if (!fs["headScaleUpY"].empty())   fs["headScaleUpY"]   >> d.headScaleUpY;
        if (!fs["headScaleDownY"].empty()) fs["headScaleDownY"] >> d.headScaleDownY;
    } catch (const cv::Exception&) {
        // 旧标定文件没有方向量程，下面回退到 eyeScale.y / headScale.y
    }
    if (d.eyeScaleUpY   < kMinEyeScale) d.eyeScaleUpY   = d.eyeScale.y;
    if (d.eyeScaleDownY < kMinEyeScale) d.eyeScaleDownY = d.eyeScale.y;
    if (d.headScaleUpY   < kMinHeadScale) d.headScaleUpY   = d.headScale.y;
    if (d.headScaleDownY < kMinHeadScale) d.headScaleDownY = d.headScale.y;
    try {
        int gx = 0, gy = 0, gw = 0, gh = 0;
        fs["guideX"] >> gx; fs["guideY"] >> gy;
        fs["guideW"] >> gw; fs["guideH"] >> gh;
        if (gw > 0 && gh > 0) {
            d.faceGuide = cv::Rect(gx, gy, gw, gh);
            d.hasFaceGuide = true;
        }
    } catch (const cv::Exception&) {
        // 旧版标定文件没有头部参考框，忽略
    }
    if (d.eyeValid && (d.eyeScale.x < kMinEyeScale || d.eyeScale.y < kMinEyeScale))
        d.eyeValid = false;
    if (d.headValid && (d.headScale.x < kMinHeadScale || d.headScale.y < kMinHeadScale))
        d.headValid = false;
    if (!d.eyeValid && !d.headValid) return false;
    calib_ = d;
    return true;
}

bool GazeTracker::findPupil(const cv::Mat& gray, const cv::Rect& eyeRoi, cv::Point2f& pupilOut)
{
    cv::Rect roi = eyeRoi & cv::Rect(0, 0, gray.cols, gray.rows);
    if (roi.width < 8 || roi.height < 8) return false;

    // 整个眼框 + 内切椭圆掩码：
    //   1) 不裁掉上方 20% —— 眼球上转时瞳孔正好进入那一条，裁掉后 y 方向就没有信号；
    //   2) 椭圆外的四角（眼角、睫毛、镜框）不参与，这些是静态暗块；
    //   3) 中心用距离变换峰值 + 霍夫圆精修，避免闭眼/镜框把质心拖住。
    cv::Mat eye = gray(roi);
    cv::Mat blur;
    cv::GaussianBlur(eye, blur, cv::Size(5, 5), 0);

    cv::Mat bin;
    cv::threshold(blur, bin, 0, 255, cv::THRESH_BINARY_INV | cv::THRESH_OTSU);

    cv::Mat mask = cv::Mat::zeros(bin.size(), CV_8UC1);
    cv::ellipse(mask, cv::Point(bin.cols / 2, bin.rows / 2),
                cv::Size(std::max(1, bin.cols / 2 - 1), std::max(1, bin.rows / 2 - 1)),
                0, 0, 360, 255, cv::FILLED);
    cv::bitwise_and(bin, mask, bin);

    cv::Mat kernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(3, 3));
    cv::morphologyEx(bin, bin, cv::MORPH_OPEN, kernel);

    double darkRatio = cv::countNonZero(bin) / (double)(bin.rows * bin.cols);
    if (darkRatio < 0.02 || darkRatio > 0.6) return false;

    // 候选 1：距离变换峰值所在连通块质心
    cv::Mat dist;
    cv::distanceTransform(bin, dist, cv::DIST_L2, 5);
    double maxD = 0;
    cv::Point maxLoc;
    cv::minMaxLoc(dist, nullptr, &maxD, nullptr, &maxLoc);
    cv::Point2f dtCenter;
    bool dtOk = false;
    if (maxD >= 2.0) {
        cv::Mat core = (dist >= (float)(maxD * 0.8));
        cv::Mat labels;
        cv::connectedComponents(core, labels);
        int lbl = labels.at<int>(maxLoc);
        if (lbl > 0) {
            cv::Mat one = (labels == lbl);
            cv::Moments m = cv::moments(one, true);
            if (m.m00 >= 1.0) {
                dtCenter = cv::Point2f((float)(m.m10 / m.m00), (float)(m.m01 / m.m00));
                dtOk = true;
            }
        }
    }
    if (!dtOk) return false;

    // 候选 2：霍夫圆检测虹膜圆盘，只在 DT 中心附近接受，防镜框/反光假圆
    {
        double scale = std::max(1.0, 90.0 / std::max(1, roi.width));
        cv::Mat up;
        if (scale > 1.0) cv::resize(gray(roi), up, cv::Size(), scale, scale, cv::INTER_LINEAR);
        else up = gray(roi).clone();
        cv::GaussianBlur(up, up, cv::Size(3, 3), 0);
        std::vector<cv::Vec3f> circles;
        const float w = (float)up.cols;
        int minR = std::max(3, (int)(w * 0.10f));
        int maxR = std::max(minR + 2, (int)(w * 0.34f));
        cv::HoughCircles(up, circles, cv::HOUGH_GRADIENT, 1.2,
                         std::max(4.0f, w * 0.35f), 80, 18, minR, maxR);
        cv::Point2f best;
        float bestD = 1e9f;
        bool found = false;
        for (const auto& c : circles) {
            cv::Point2f center(c[0] / (float)scale, c[1] / (float)scale);
            float rad = c[2] / (float)scale;
            if (rad < roi.width * 0.12f || rad > roi.width * 0.32f) continue;
            float d = (float)std::sqrt((center.x - dtCenter.x) * (center.x - dtCenter.x) +
                                       (center.y - dtCenter.y) * (center.y - dtCenter.y));
            if (d < std::max(4.f, roi.width * 0.18f) && d < bestD) {
                bestD = d;
                best = center;
                found = true;
            }
        }
        if (found) {
            pupilOut = cv::Point2f(roi.x + best.x, roi.y + best.y);
            return true;
        }
    }

    pupilOut = cv::Point2f(roi.x + dtCenter.x, roi.y + dtCenter.y);
    return true;
}

// 头部通道：
//   平移项 = (脸框中心 - 中立位) / 脸宽   —— 信号强、噪声小，是主力
//   转角项 = -(眼中点相对脸框中心的偏移 - 结构偏置) / 脸宽
//           转头向右 -> 脸框（可见面部贴图的包围盒）相对眼睛整体右移 -> 取负后为正
// 两项各自自动量程后按 0.7 / 0.3 加权（转角项只有脸宽的百分之几，信噪比低于平移项）
cv::Point2f GazeTracker::estimateHead(const TrackResult& r, bool& poseFresh, cv::Point2f& rawOut)
{
    poseFresh = false;
    // 已标定或处于头相位标定时冻结中立位，保证头动幅度可测、可复用
    const bool freezeRef = calib_.headValid || calibFreezeRef_;
    const float fw = (float)std::max(1, r.faceBox.width);
    const float fh = (float)std::max(1, r.faceBox.height);
    const float cx = r.faceBox.x + r.faceBox.width * 0.5f;
    const float cy = r.faceBox.y + r.faceBox.height * 0.5f;

    // ---- 平移项 ----
    if (!headRefInit_) { headRef_ = {cx, cy}; headRefInit_ = true; headRefN_ = 0; }
    if (!freezeRef) {
        // 中立位：启动/按 C 后的前 2s 快速收敛到脸框均值（防第一帧误检框），
        // 之后半衰期约 10s —— 按住不动时几乎不跟（1s 凝视选格不受影响），
        // 松开头以后控制量会自动慢慢回中
        float refRate = (headRefN_++ < 60) ? 0.05f : 0.0035f;
        headRef_ = headRef_ * (1.f - refRate) + cv::Point2f(cx, cy) * refRate;
    }
    float tx = (cx - headRef_.x) / fw;
    float ty = (cy - headRef_.y) / fh;

    // ---- 转角项 ----
    float px = 0.f, py = 0.f;
    if (poseEnabled_ && r.eyes.size() >= 2) {
        // 取最宽的两只眼（假检出通常更小），并要求它们大致在同一水平线上
        const EyeInfo* best[2] = {nullptr, nullptr};
        for (const auto& e : r.eyes) {
            if (!best[0] || e.box.width > best[0]->box.width) { best[1] = best[0]; best[0] = &e; }
            else if (!best[1] || e.box.width > best[1]->box.width) { best[1] = &e; }
        }
        const float y0 = best[0]->box.y + best[0]->box.height * 0.5f;
        const float y1 = best[1]->box.y + best[1]->box.height * 0.5f;
        if (std::fabs(y0 - y1) < 0.35f * fh) {
            const float mx0 = best[0]->box.x + best[0]->box.width * 0.5f;
            const float mx1 = best[1]->box.x + best[1]->box.width * 0.5f;
            cv::Point2f rel((mx0 + mx1) * 0.5f - cx, (y0 + y1) * 0.5f - cy);
            rel.x /= fw; rel.y /= fh;

            if (!poseBiasInit_) { poseBias_ = rel; poseBiasInit_ = true; poseBiasN_ = 0; }
            if (!freezeRef) {
                // 同样先快速收敛（前 40 个有效样本），再按半衰期约 46s 慢速跟随：
                // 既跟得上距离/光照带来的框形变化，又不会把一次故意的转头当成"正前方"
                float rate = (poseBiasN_++ < 40) ? 0.05f : 0.0005f;
                poseBias_ = poseBias_ * (1.f - rate) + rel * rate;
            }

            // 镜像视图：转头向右 = 脸框相对眼睛右移 = rel.x 变小，取负号 -> 向右为正
            lastPose_ = cv::Point2f(-(rel.x - poseBias_.x), -(rel.y - poseBias_.y));
            framesNoPose_ = 0;
            poseFresh = true;
        }
    }
    if (!poseFresh && ++framesNoPose_ > 15)
        lastPose_ *= 0.85f;   // 长时间没姿态就慢慢回零，避免卡在旧方向上
    px = poseEnabled_ ? lastPose_.x : 0.f;
    py = poseEnabled_ ? lastPose_.y : 0.f;

    // 未量程的原始头动：标定和调试都看这一份
    cv::Point2f headRaw(kTransWeight * tx + kPoseWeight * px,
                        kTransWeight * ty + kPoseWeight * py);
    rawOut = headRaw;
    rawHead_ = headRaw;

    // 已标定：直接用标定中心/量程做线性映射
    if (calib_.headValid) {
        float hx = (headRaw.x - calib_.headCenter.x) / calib_.headScale.x;
        // 上/下方向使用各自的量程；旧标定文件没有方向量程时回退到 headScale.y
        float headUpY   = (calib_.headScaleUpY > 0.f) ? calib_.headScaleUpY : calib_.headScale.y;
        float headDownY = (calib_.headScaleDownY > 0.f) ? calib_.headScaleDownY : calib_.headScale.y;
        float headYScale = (headRaw.y < calib_.headCenter.y) ? headUpY : headDownY;
        float hy = (headRaw.y - calib_.headCenter.y) / headYScale;
        hx = std::max(-1.f, std::min(1.f, hx));
        hy = std::max(-1.f, std::min(1.f, hy));
        smoothHead_ = smoothHead_ * 0.55f + cv::Point2f(hx, hy) * 0.45f;
        return smoothHead_;
    }

    // 未标定：沿用自动量程
    tx = autoRange(tx, extTx_, 0.10f);
    ty = autoRange(ty, extTy_, 0.10f);
    px = autoRange(px, extPx_, 0.006f);
    py = autoRange(py, extPy_, 0.006f);

    cv::Point2f head(kTransWeight * tx + kPoseWeight * px,
                     kTransWeight * ty + kPoseWeight * py);
    smoothHead_ = smoothHead_ * 0.55f + head * 0.45f;
    return smoothHead_;
}

TrackResult GazeTracker::process(const cv::Mat& frame)
{
    TrackResult res;
    cv::Mat gray;
    cv::cvtColor(frame, gray, cv::COLOR_BGR2GRAY);
    cv::equalizeHist(gray, gray);

    // ---------- 任务2：人脸检测 ----------
    std::vector<cv::Rect> faces;
    faceCascade_.detectMultiScale(gray, faces, 1.1, 5, 0, cv::Size(80, 80));
    if (faces.empty()) {
        // 丢脸：保持上次输出，调用方靠 faceFound 决定是否选格
        res.gazeEye = smoothGaze_;
        res.gazeHead = smoothHead_;
        res.rawEye = rawEye_;
        res.rawHead = rawHead_;
        res.gaze = lastCtl_;
        return res;
    }

    res.faceFound = true;
    res.faceBox = faces[0]; // 只取最大/第一张脸

    // ---------- 任务3：人眼检测 ----------
    // 优先用可选的 dlib 68 点关键点：眼框由关键点直接给出，比 Haar 稳定；
    // 未编译 dlib、模型缺失或预测失败时回退 Haar。
    bool usedLandmarks = false;
#ifdef EYEGAZE_USE_DLIB
    if (landmarkOk_) {
        try {
            dlib::cv_image<unsigned char> dimg(gray);
            dlib::rectangle drect(res.faceBox.x, res.faceBox.y,
                                  res.faceBox.x + res.faceBox.width - 1,
                                  res.faceBox.y + res.faceBox.height - 1);
            dlib::full_object_detection shape = landmarkPredictor_(dimg, drect);
            if (shape.num_parts() == 68) {
                // 用关键点包围盒作为脸框（比 Haar 框稳定），头部通道与参考框都用它
                int minx = gray.cols, miny = gray.rows, maxx = 0, maxy = 0;
                for (int i = 0; i < 68; ++i) {
                    minx = std::min(minx, (int)shape.part(i).x());
                    maxx = std::max(maxx, (int)shape.part(i).x());
                    miny = std::min(miny, (int)shape.part(i).y());
                    maxy = std::max(maxy, (int)shape.part(i).y());
                }
                if (maxx > minx && maxy > miny)
                    res.faceBox = cv::Rect(minx, miny, maxx - minx + 1, maxy - miny + 1);

                for (int k = 0; k < 2; ++k) {
                    int base = 36 + k * 6;
                    int ex0 = gray.cols, ey0 = gray.rows, ex1 = 0, ey1 = 0;
                    for (int i = 0; i < 6; ++i) {
                        ex0 = std::min(ex0, (int)shape.part(base + i).x());
                        ex1 = std::max(ex1, (int)shape.part(base + i).x());
                        ey0 = std::min(ey0, (int)shape.part(base + i).y());
                        ey1 = std::max(ey1, (int)shape.part(base + i).y());
                    }
                    if (ex1 <= ex0 || ey1 <= ey0) continue;
                    int mw = std::max(2, (ex1 - ex0) / 8);
                    int mh = std::max(2, (ey1 - ey0) / 4);
                    cv::Rect box(ex0 - mw, ey0 - mh, (ex1 - ex0) + 2 * mw, (ey1 - ey0) + 2 * mh);
                    box &= cv::Rect(0, 0, gray.cols, gray.rows);
                    if (box.width < 8 || box.height < 8) continue;
                    // 参考中心用两眼角中点，尺度用眼角距的一半：
                    // 用眼睑包围盒中心时上眼睑会跟着眼球上下转，会抵消竖直信号。
                    cv::Point2f c0((float)shape.part(base + 0).x(), (float)shape.part(base + 0).y());
                    cv::Point2f c1((float)shape.part(base + 3).x(), (float)shape.part(base + 3).y());
                    float halfCorner = std::max(2.f, (float)cv::norm(c0 - c1) * 0.5f);
                    EyeInfo info;
                    info.box = box;
                    info.refCenter = (c0 + c1) * 0.5f;
                    info.halfSize = cv::Point2f(halfCorner, halfCorner);
                    info.hasPupil = findPupil(gray, info.box, info.pupil);
                    res.eyes.push_back(info);
                }
                usedLandmarks = true;
            }
        } catch (const std::exception&) {
            // 预测失败，回退 Haar
        }
    }
#endif

    if (!usedLandmarks) {
        // 眼睛一般在人脸的上半部分，缩小搜索范围可以提速+降误检
        cv::Rect upper(res.faceBox.x, res.faceBox.y,
                       res.faceBox.width, res.faceBox.height * 55 / 100);
        upper &= cv::Rect(0, 0, gray.cols, gray.rows);

        std::vector<cv::Rect> eyes;
        eyeCascade_.detectMultiScale(gray(upper), eyes, 1.1, 4, 0,
                                     cv::Size(res.faceBox.width / 12, res.faceBox.height / 14));
        for (auto& e : eyes) {
            EyeInfo info;
            info.box = e + cv::Point(upper.x, upper.y);
            info.refCenter = cv::Point2f(info.box.x + info.box.width * 0.5f,
                                         info.box.y + info.box.height * 0.5f);
            info.halfSize = cv::Point2f(info.box.width * 0.5f, info.box.height * 0.5f);
            info.hasPupil = findPupil(gray, info.box, info.pupil);
            res.eyes.push_back(info);
        }
    }

    // ---------- 任务4a：眼通道（瞳孔相对参考中心 ≈ 眼球相对头的转角） ----------
    float gx = 0, gy = 0; int n = 0;
    for (auto& e : res.eyes) {
        if (!e.hasPupil || e.box.width < 8) continue;
        float nx = (e.pupil.x - e.refCenter.x) / std::max(1.f, e.halfSize.x);
        float ny = (e.pupil.y - e.refCenter.y) / std::max(1.f, e.halfSize.y);
        gx += nx; gy += ny; ++n;
    }

    if (n > 0) {
        framesLostEyes_ = 0;
        cv::Point2f raw(gx / n, gy / n);
        raw.x = std::max(-1.f, std::min(1.f, raw.x));
        raw.y = std::max(-1.f, std::min(1.f, raw.y));
        rawEye_ = raw;   // 标定/调试用的未扣偏置原始值

        if (calib_.eyeValid) {
            // 已标定：raw - 标定中心，再除以标定量程
            float ex = (raw.x - calib_.eyeCenter.x) / calib_.eyeScale.x;
            // 上/下方向使用各自的量程；旧标定文件没有方向量程时回退到 eyeScale.y
            float eyeUpY   = (calib_.eyeScaleUpY > 0.f) ? calib_.eyeScaleUpY : calib_.eyeScale.y;
            float eyeDownY = (calib_.eyeScaleDownY > 0.f) ? calib_.eyeScaleDownY : calib_.eyeScale.y;
            float eyeYScale = (raw.y < calib_.eyeCenter.y) ? eyeUpY : eyeDownY;
            float ey = (raw.y - calib_.eyeCenter.y) / eyeYScale;
            ex = std::max(-1.f, std::min(1.f, ex));
            ey = std::max(-1.f, std::min(1.f, ey));
            smoothGaze_ = smoothGaze_ * 0.6f + cv::Point2f(ex, ey) * 0.4f;
        } else {
            // 未标定：沿用“结构零位 + 自动量程”
            // 结构零位：瞳孔在眼框里天生不在正中（眼下睑占掉一截，y 偏置能到 -0.25 左右），
            // 不扣掉的话控制量会长期压在最上面一行、盯哪都选 1/2/3。
            if (!eyeBiasInit_) { eyeBias_ = raw; eyeBiasInit_ = true; eyeBiasN_ = 0; }
            // 前 60 个有效样本用 0.05 的大步长收敛到均值（启动时的单帧误检不作数），
            // 之后转成半衰期约 46s 的慢速跟随
            float rate = (eyeBiasN_++ < 60) ? 0.05f : 0.0005f;
            eyeBias_ = eyeBias_ * (1.f - rate) + raw * rate;
            raw -= eyeBias_;

            // 自动量程 + 指数滑动平均：当前值占 40%，历史占 60%，压掉单帧瞳孔抖动
            float ex = autoRange(raw.x, extX_, 0.12f, 0.9f);
            float ey = autoRange(raw.y, extY_, 0.12f, 0.9f);
            smoothGaze_ = smoothGaze_ * 0.6f + cv::Point2f(ex, ey) * 0.4f;
        }
    } else {
        // 眼睛偶尔丢检：短时间保持上次视线，超过 15 帧才慢慢回到中心
        if (++framesLostEyes_ > 15)
            smoothGaze_ *= 0.85f;
    }
    res.rawEye = rawEye_;
    res.gazeEye = smoothGaze_;

    // ---------- 任务4b：头通道 ----------
    bool poseFresh = false;
    cv::Point2f headRaw(0.f, 0.f);
    res.gazeHead = estimateHead(res, poseFresh, headRaw);
    res.poseFresh = poseFresh;
    res.rawHead = headRaw;

    // ---------- 引导式标定采集：眼/头原始值都算完之后推进 ----------
    // 看中心点 5（眼相位第一个点）时顺带记录脸框，作为头部参考框
    if (isCalibrating() && !calibHeadPhase() && calibIndex_ == 0 && res.faceFound)
        guideSamples_.push_back(res.faceBox);
    updateCalibration(rawEye_, headRaw, n > 0, true);

    // ---------- 任务4c：融合 ----------
    // 小角度下世界坐标视线 ≈ 头姿角 + 眼球角，所以两条通道直接加权求和：
    // 两个分量同向运动（正常"看向哪就转到哪"）时量程与纯眼睛基本一致；
    // 固定注视点同时动头（眼球反向补偿）时两者抵消，十字仍停在目标上。
    cv::Point2f ctl;
    switch (mode_) {
    case ControlMode::EyeOnly:  ctl = res.gazeEye;  break;
    case ControlMode::HeadOnly: ctl = res.gazeHead; break;
    case ControlMode::Fused:
    default:
        ctl = cv::Point2f(kEyeWeight * res.gazeEye.x  + kHeadWeight * res.gazeHead.x,
                          kEyeWeight * res.gazeEye.y  + kHeadWeight * res.gazeHead.y);
        break;
    }
    // 上排 1/2/3 更容易触发：只放大向上分量，水平与下排不放大
    if (ctl.y < 0.f) ctl.y *= kUpGain;
    ctl.x = std::max(-1.f, std::min(1.f, ctl.x));
    ctl.y = std::max(-1.f, std::min(1.f, ctl.y));
    lastCtl_ = ctl;
    res.gaze = ctl;
    return res;
}
