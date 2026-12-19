// 诊断工具：跑 GazeTracker，打印每帧的眼/头/融合三路控制量，
// 并复刻 main.cpp 的九宫格凝视选中逻辑，做离线端到端验证。
// 编译见 tools/build_probe.bat
// 用法: probe <视频|摄像头号> [级联目录] [最大帧数] [模式 fused|eye|head]
#include "../src/GazeTracker.h"
#include <iostream>
#include <iomanip>
#include <cstdlib>
#include <cmath>
#include <algorithm>
#include <cstring>

namespace {

struct Stats {
    double sum = 0, sum2 = 0, sumxy = 0, sumx2 = 0, sumy2 = 0;
    double lo = 1e9, hi = -1e9;
    int n = 0;
    void add(double v) { sum += v; sum2 += v * v; lo = std::min(lo, v); hi = std::max(hi, v); ++n; }
    void pair(double x, double y) { sumxy += x * y; sumx2 += x * x; sumy2 += y * y; }
    double mean() const { return n ? sum / n : 0; }
    double rms()  const { return n ? std::sqrt(sum2 / n) : 0; }
    double corr() const {
        double den = std::sqrt(std::max(1e-12, sumx2 * sumy2));
        return sumxy / den;
    }
};

// 与 main.cpp 一致：视线 -> 宫格
bool gazeToCell(const cv::Point2f& g, int& r, int& c, float dead = 0.35f, float idle = 0.15f,
                float topDead = 0.30f)
{
    if (std::fabs(g.x) < idle && std::fabs(g.y) < idle) return false;
    c = g.x < -dead ? 0 : (g.x > dead ? 2 : 1);
    r = g.y < -topDead ? 0 : (g.y > dead ? 2 : 1);
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    std::string video = argc > 1 ? argv[1] : "data/test.avi";
    std::string cascades = argc > 2 ? argv[2] : "data/haarcascades";
    int maxFrames = argc > 3 ? std::atoi(argv[3]) : -1;
    std::string mode = argc > 4 ? argv[4] : "fused";

    GazeTracker tr;
    if (!tr.load(cascades)) { std::cerr << "cascades fail\n"; return 1; }
    if (mode == "eye")        tr.setControlMode(ControlMode::EyeOnly);
    else if (mode == "head")  tr.setControlMode(ControlMode::HeadOnly);
    else                      tr.setControlMode(ControlMode::Fused);

    cv::VideoCapture cap;
    bool isNumber = !video.empty() && video.find_first_not_of("0123456789") == std::string::npos;
    if (isNumber) cap.open(std::atoi(video.c_str()));
    else           cap.open(video);
    if (!cap.isOpened()) { std::cerr << "open fail: " << video << "\n"; return 1; }

    std::cout << std::fixed << std::setprecision(3);
    std::cout << "frame,fw,fcx,fcy,nEye,eyeX,eyeY,headX,headY,ctlX,ctlY\n";

    Stats sx[3];   // 0=eye 1=head 2=ctl
    Stats sy[3];
    Stats cxy[3];  // 相关统计
    int eyeOnlyX = 0, eyeOnlyY = 0, headOnlyX = 0, headOnlyY = 0, bothX = 0;

    // 凝视选中仿真
    int prog[3][3] = {}, lastR = -1, lastC = -1, same = 0;
    std::string pickedLog;

    cv::Mat frame;
    int idx = 0, noFace = 0;
    while (cap.read(frame)) {
        if (maxFrames > 0 && idx >= maxFrames) break;
        cv::flip(frame, frame, 1);
        TrackResult r = tr.process(frame);
        idx++;
        if (!r.faceFound) { noFace++; std::cout << idx << ",,,,,,,,,,\n"; continue; }

        double fcx = r.faceBox.x + r.faceBox.width * 0.5;
        double fcy = r.faceBox.y + r.faceBox.height * 0.5;
        std::cout << idx << ',' << r.faceBox.width << ',' << fcx << ',' << fcy << ','
                  << r.eyes.size() << ','
                  << r.gazeEye.x << ',' << r.gazeEye.y << ','
                  << r.gazeHead.x << ',' << r.gazeHead.y << ','
                  << r.gaze.x << ',' << r.gaze.y << "\n";

        sx[0].add(r.gazeEye.x);  sy[0].add(r.gazeEye.y);
        sx[1].add(r.gazeHead.x); sy[1].add(r.gazeHead.y);
        sx[2].add(r.gaze.x);     sy[2].add(r.gaze.y);
        cxy[0].pair(r.gazeEye.x, r.gazeHead.x);
        cxy[1].pair(r.gazeEye.y, r.gazeHead.y);
        cxy[2].pair(r.gaze.x, r.gaze.y);

        if (std::fabs(r.gazeEye.x) > 0.35f) eyeOnlyX++;
        if (std::fabs(r.gazeHead.x) > 0.35f) headOnlyX++;
        if (std::fabs(r.gazeEye.x) > 0.35f && std::fabs(r.gazeHead.x) > 0.35f) bothX++;

        // ---- 复刻 main.cpp 的九宫格选中 ----
        int cr = -1, cc = -1;
        bool aiming = gazeToCell(r.gaze, cr, cc);
        if (aiming && cr == lastR && cc == lastC) same++;
        else { same = 0; lastR = cr; lastC = cc; }
        bool stable = aiming && same >= 3;
        for (int a = 0; a < 3; a++)
            for (int b = 0; b < 3; b++) {
                if (stable && a == cr && b == cc) {
                    if (++prog[a][b] >= 25) {
                        pickedLog += std::to_string(a * 3 + b + 1);
                        memset(prog, 0, sizeof(prog));
                    }
                } else prog[a][b] = 0;
            }
    }

    std::cerr << "frames=" << idx << " noFace=" << noFace << " picked=" << pickedLog << "\n";
    std::cerr << "mode=" << mode << "\n";
    const char* names[3] = { "eye ", "head", "ctl " };
    for (int i = 0; i < 3; i++) {
        std::cerr << names[i]
                  << "  X[min " << sx[i].lo << "  max " << sx[i].hi
                  << "  mean " << sx[i].mean() << "  rms " << sx[i].rms() << "]"
                  << "  Y[min " << sy[i].lo << "  max " << sy[i].hi
                  << "  mean " << sy[i].mean() << "  rms " << sy[i].rms() << "]\n";
    }
    std::cerr << "corr(eyeX,headX)=" << cxy[0].corr()
              << "  corr(eyeY,headY)=" << cxy[1].corr() << "\n";
    std::cerr << "frames |x|>0.35:  eye=" << eyeOnlyX << "  head=" << headOnlyX
              << "  both=" << bothX << "\n";
    return 0;
}
