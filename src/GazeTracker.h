#pragma once
#include <opencv2/opencv.hpp>
#ifdef EYEGAZE_USE_DLIB
#include <dlib/opencv.h>
#include <dlib/image_processing.h>
#endif

// 单只眼睛的检测结果（相对人脸框的坐标）
struct EyeInfo {
    cv::Rect box;        // 眼睛在整幅图像中的矩形
    cv::Point2f pupil;   // 瞳孔中心（整幅图像坐标）
    cv::Point2f refCenter{0.f, 0.f};  // 归一化参考中心（关键点=两眼角中点；Haar=眼框中心）
    cv::Point2f halfSize{1.f, 1.f};   // 归一化尺度（关键点=眼角距一半；Haar=眼框半宽高）
    bool hasPupil = false;
};

// 控制模式：融合（头+眼）/ 只用眼睛 / 只用头部
enum class ControlMode { Fused = 0, EyeOnly = 1, HeadOnly = 2 };

// 引导式标定结果：把原始通道值线性映射到 [-1,1]
// 每个通道独立有效，某个通道标定失败时可以保留旧值或退回自动量程
struct CalibData {
    bool eyeValid = false;
    bool headValid = false;
    cv::Point2f eyeCenter{0.f, 0.f};
    cv::Point2f eyeScale{0.2f, 0.2f};
    cv::Point2f headCenter{0.f, 0.f};
    cv::Point2f headScale{0.1f, 0.1f};
    // 竖直方向的上/下量程分开保存：向下幅度更大时不能把向上映射压小，
    // 否则上排 1/2/3 会明显比下排难触发。旧标定文件没有这两个字段时回退 eyeScale.y。
    float eyeScaleUpY = 0.f;
    float eyeScaleDownY = 0.f;
    float headScaleUpY = 0.f;
    float headScaleDownY = 0.f;
    // 标定时（看中心点 5 时）记录的脸框，运行时画成头部参考框
    cv::Rect faceGuide{0, 0, 0, 0};
    bool hasFaceGuide = false;
};

// 一帧的检测结果
struct TrackResult {
    bool faceFound = false;
    cv::Rect faceBox;
    std::vector<EyeInfo> eyes;
    cv::Point2f gazeEye  = {0.f, 0.f};  // 眼睛分量，[-1,1]
    cv::Point2f gazeHead = {0.f, 0.f};  // 头部分量，[-1,1]
    cv::Point2f rawEye   = {0.f, 0.f};  // 未扣结构偏置的原始眼动（标定/调试）
    cv::Point2f rawHead  = {0.f, 0.f};  // 未做自动量程的原始头动
    bool poseFresh = false;             // 本帧姿态项是新测的（false=丢检保持）
    // 当前模式下的控制量，范围 [-1,1]，(0,0) 表示待机区 —— 九宫格只消费这一个
    cv::Point2f gaze = {0.f, 0.f};
};

// 【任务2/3/4】人脸检测 + 人眼检测 + 视线估计（眼睛 + 头部双通道融合）
//
// 视线在人体上的真实分解是 world ≈ head + eye（小角度下头姿角与眼球角直接相加），
// 所以这里把两条通道分别估出来再融合：
//   眼通道：瞳孔在眼框中的相对位置（眼球相对头的转角）
//   头通道：脸框相对中立位的位移（头的平移）+ 眼中点在脸框内的相对位置（头的转角）
// 两条通道都按"镜像所见即所得"约定：向右/向下为正。
class GazeTracker {
public:
    // 融合权重：两者相关运动时约等于把眼睛量程原样保留，单独用某一通道时仍够得着边缘格
    static constexpr float kEyeWeight  = 0.55f;
    static constexpr float kHeadWeight = 0.55f;

    // 头通道内部：平移是主力（信噪比高），转角项只有脸宽的百分之几，只当辅助
    static constexpr float kTransWeight = 0.70f;
    static constexpr float kPoseWeight  = 0.30f;

    // 上排 1/2/3 敏感度：只对向上（负 y）分量加增益，水平轴、下排保持不变
    static constexpr float kUpGain = 1.25f;

    // cascadeDir: haarcascade xml 文件所在目录
    bool load(const std::string& cascadeDir);

    // 输入 BGR 帧，输出检测结果
    TrackResult process(const cv::Mat& frame);

    void setControlMode(ControlMode m) { mode_ = m; }
    ControlMode controlMode() const { return mode_; }

    // 把当前姿态设为中立位/零位（按键 C 触发）：脸位置、眼中点结构偏置、瞳孔零位一起重取
    void resetHeadReference() { headRefInit_ = false; poseBiasInit_ = false; eyeBiasInit_ = false; }

    void setPoseEnabled(bool on) { poseEnabled_ = on; }
    bool poseEnabled() const { return poseEnabled_; }

    // ---------- 引导式标定（先眼通道 5 点，再头通道 5 点） ----------
    void startCalibration();                 // 按键 K / 菜单
    void cancelCalibration();                // 标定中按 ESC
    bool isCalibrating() const { return calibPhase_ != CalibPhase::Idle; }
    bool calibrationValid() const { return calib_.eyeValid || calib_.headValid; }
    bool hasEyeCalibration() const { return calib_.eyeValid; }
    bool hasHeadCalibration() const { return calib_.headValid; }
    bool calibLastEyeOk() const { return calibEyeOk_; }
    bool calibLastHeadOk() const { return calibHeadOk_; }
    bool calibHeadPhase() const { return calibIndex_ >= kCalibSteps; }
    bool calibPreparing() const { return calibPhase_ == CalibPhase::Prepare; }
    int calibStep() const { return calibIndex_ % kCalibSteps; }
    int calibTotal() const { return kCalibSteps; }
    float calibProgress() const;             // 当前点采集进度 0..1
    void calibTargetCell(int& r, int& c) const;
    bool consumeCalibFinished();

    void recenterCalibration();              // 按键 C：以当前姿态重取零位
    void clearCalibration();                 // 按键 X：回到自动量程
    bool loadCalibration(const std::string& path);
    bool saveCalibration(const std::string& path) const;
    const CalibData& calibration() const { return calib_; }

private:
    cv::CascadeClassifier faceCascade_;
    cv::CascadeClassifier eyeCascade_;
#ifdef EYEGAZE_USE_DLIB
    // 可选的 dlib 68 点关键点模型（加载失败或未编译时回退 Haar 找眼）
    dlib::shape_predictor landmarkPredictor_;
    bool landmarkOk_ = false;
#endif

    // 在眼睛 ROI 内找瞳孔（暗区质心）
    bool findPupil(const cv::Mat& gray, const cv::Rect& eyeRoi, cv::Point2f& pupilOut);

    // 头部方向：平移 + 转角两个子项，rawOut 返回未量程的原始头动（供标定用）
    cv::Point2f estimateHead(const TrackResult& r, bool& poseFresh, cv::Point2f& rawOut);

    // 自动量程：用历史极值把实际范围拉伸到 [-1,1]（简化版标定）
    static float autoRange(float v, float& ext, float floorVal, float gain = 1.f);

    // ---------- 引导式标定状态 ----------
    enum class CalibPhase { Idle, Prepare, Settle, Collect };
    static constexpr int kCalibSteps          = 5;
    static constexpr int kCalibPrepareFrames  = 30;
    static constexpr int kCalibSettleFrames   = 15;
    static constexpr int kCalibCollectFrames  = 40;
    static constexpr int kCalibMinSamples     = 15;
    static constexpr float kMinEyeScale       = 0.08f;
    // 头部标定至少要有 3% 脸宽的移动量；太小说明头部相位几乎没动头，
    // 线性映射会把噪声放大到 ±1（界面表现为 hScale≈0.01、head 长期饱和）
    static constexpr float kMinHeadScale      = 0.03f;

    CalibData calib_;
    CalibPhase calibPhase_ = CalibPhase::Idle;
    int calibIndex_ = 0;                 // 0..2*kCalibSteps-1
    int calibPhaseFrames_ = 0;
    bool calibFinished_ = false;
    bool calibEyeOk_ = false;            // 本次标定的眼通道是否成功
    bool calibHeadOk_ = false;           // 本次标定的头通道是否成功
    bool calibFreezeRef_ = false;        // 头相位期间冻结中立位，保证幅度可测
    cv::Point2f rawEye_{0.f, 0.f};
    cv::Point2f rawHead_{0.f, 0.f};
    std::vector<cv::Point2f> calibEyeSamples_[kCalibSteps];
    std::vector<cv::Point2f> calibHeadSamples_[kCalibSteps];
    std::vector<cv::Rect> guideSamples_;   // 标定中心点期间的脸框样本

    void updateCalibration(const cv::Point2f& eye, const cv::Point2f& head,
                           bool eyeOk, bool headOk);
    void finishCalibration();
    void resetUncalibratedRefs();   // 只重置未标定通道的零位，避免破坏已标定通道
    static float medianValue(std::vector<float>& v);
    static cv::Point2f medianPoint(std::vector<cv::Point2f>& v);

    // ---------- 眼通道状态 ----------
    cv::Point2f smoothGaze_{0.f, 0.f};   // 指数滑动平均后的视线
    cv::Point2f eyeBias_{0.f, 0.f};      // 瞳孔"正前方"零位（眼框几何导致的结构性偏置）
    bool eyeBiasInit_ = false;
    int eyeBiasN_ = 0;                   // 零位收敛期计数（前几个样本不作数）
    int framesLostEyes_ = 0;             // 连续没检到眼睛的帧数
    float extX_ = 0.30f;                 // x 轴历史极值（缓慢遗忘）
    float extY_ = 0.30f;                 // y 轴历史极值

    // ---------- 头通道状态 ----------
    ControlMode mode_ = ControlMode::Fused;
    bool poseEnabled_ = true;
    cv::Point2f headRef_{0.f, 0.f};      // 头部中立位（像素）
    bool headRefInit_ = false;
    int headRefN_ = 0;                   // 中立位收敛期计数
    cv::Point2f poseBias_{0.f, 0.f};     // 眼中点在脸框内的结构偏置
    bool poseBiasInit_ = false;
    int poseBiasN_ = 0;                  // 结构偏置收敛期计数
    cv::Point2f lastPose_{0.f, 0.f};     // 姿态项保持值（丢检时用）
    int framesNoPose_ = 0;
    cv::Point2f smoothHead_{0.f, 0.f};
    float extTx_ = 0.10f, extTy_ = 0.10f;   // 平移量程（脸宽的 10% 起步）
    float extPx_ = 0.006f, extPy_ = 0.006f; // 转角量程（脸宽的 0.6% 起步）

    // ---------- 输出 ----------
    cv::Point2f lastCtl_{0.f, 0.f};
};
