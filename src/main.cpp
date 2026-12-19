// EyeGazePassword - 课设 demo 主程序
// 功能：摄像头采集 / 人脸检测 / 人眼检测 / 九宫格视线追踪 / 头+眼融合控制 / 密码输入
// 按键：ESC或Q退出，R重新输入密码，M切换模式，H切换控制模式(融合/眼睛/头部)，
//       C重置头部中立位，P开关头部转角项
// 菜单：文件-退出；模式-切换/重置/控制模式；帮助-关于
#include <opencv2/opencv.hpp>
#include <iostream>
#include <string>
#include <cmath>
#include <cstdio>
#include <fstream>
#include "GazeTracker.h"
#include "PasswordGate.h"
#include "VoiceGuide.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX   // 防止 windows.h 的 min/max 宏吃掉 std::min/std::max
#endif
#include <windows.h>

// ---------------- Win32 菜单（给 OpenCV 窗口挂真正的菜单栏） ----------------
// OpenCV 自带窗口过程不认识菜单命令，所以子类化它：收到 WM_COMMAND 时
// 记下命令码，主循环每帧读取执行（同一 UI 线程，安全）。
static bool g_menuQuit = false;
static int  g_menuCmd = 0;   // 1=重置密码  2=切换密码模式  3=切换控制模式  4=重置头部中立位
static WNDPROC g_origWndProc = nullptr;

enum MenuId {
    IDM_EXIT     = 1001,
    IDM_RESET    = 1002,
    IDM_MODE     = 1003,
    IDM_ABOUT    = 1004,
    IDM_CONTROL  = 1005,
    IDM_RECENTER = 1006,
    IDM_CALIB    = 1007,
    IDM_CLEARCAL = 1008,
    IDM_VOICE    = 1009,
};

static LRESULT CALLBACK MenuWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_COMMAND) {
        switch (LOWORD(wParam)) {
        case IDM_EXIT:     g_menuQuit = true; break;
        case IDM_RESET:    g_menuCmd  = 1;    break;
        case IDM_MODE:     g_menuCmd  = 2;    break;
        case IDM_CONTROL:  g_menuCmd  = 3;    break;
        case IDM_RECENTER: g_menuCmd  = 4;    break;
        case IDM_CALIB:    g_menuCmd  = 5;    break;
        case IDM_CLEARCAL: g_menuCmd  = 6;    break;
        case IDM_VOICE:    g_menuCmd  = 7;    break;
        case IDM_ABOUT:
            MessageBoxW(hWnd,
                L"EyeGazePassword 课设 Demo\n\n"
                L"注视九宫格数字约 1 秒即选中。\n"
                L"K 键开始引导式标定：先眼 5 点，再头 5 点；全程有语音提示，结果自动保存。\n"
                L"C 键重取零位，X 键清除标定回到自动量程，V 键开关语音指导。\n"
                L"默认是「头+眼融合」控制：转头/移头和转眼都能选格；\n"
                L"H 键切换 融合 / 只用眼睛 / 只用头部。\n"
                L"演示密码 1234（M 键或菜单切换密码模式）。",
                L"关于", MB_OK | MB_ICONINFORMATION);
            break;
        }
        return 0;
    }
    return CallWindowProcW(g_origWndProc, hWnd, msg, wParam, lParam);
}

static void installMenu(const std::string& title)
{
    HWND hWnd = FindWindowW(NULL, std::wstring(title.begin(), title.end()).c_str());
    if (!hWnd) return;

    HMENU hBar   = CreateMenu();
    HMENU hFile  = CreatePopupMenu();   // 文件
    HMENU hMode  = CreatePopupMenu();   // 模式
    HMENU hHelp  = CreatePopupMenu();   // 帮助

    AppendMenuW(hFile, MF_STRING, IDM_EXIT,     L"退出(&X)\tAlt+F4");
    AppendMenuW(hMode, MF_STRING, IDM_MODE,     L"切换 视线/密码 模式(&M)");
    AppendMenuW(hMode, MF_STRING, IDM_CONTROL,  L"切换控制模式 融合/眼睛/头部(&H)");
    AppendMenuW(hMode, MF_STRING, IDM_RECENTER, L"重置零位/中立位(&C)");
    AppendMenuW(hMode, MF_STRING, IDM_CALIB,    L"开始眼/头引导式标定(&K)");
    AppendMenuW(hMode, MF_STRING, IDM_CLEARCAL, L"清除标定，回到自动量程(&X)");
    AppendMenuW(hMode, MF_STRING, IDM_RESET,    L"重置密码(&R)");
    AppendMenuW(hHelp, MF_STRING, IDM_VOICE,    L"语音指导开关(&V)");
    AppendMenuW(hHelp, MF_STRING, IDM_ABOUT,    L"关于(&A)...");

    AppendMenuW(hBar, MF_POPUP, (UINT_PTR)hFile, L"文件(&F)");
    AppendMenuW(hBar, MF_POPUP, (UINT_PTR)hMode, L"模式(&M)");
    AppendMenuW(hBar, MF_POPUP, (UINT_PTR)hHelp, L"帮助(&H)");

    SetMenu(hWnd, hBar);
    // 子类化：替换窗口过程，接管菜单命令，其余消息仍交回 OpenCV
    g_origWndProc = (WNDPROC)SetWindowLongPtrW(hWnd, GWLP_WNDPROC, (LONG_PTR)MenuWndProc);
    DrawMenuBar(hWnd);
}
#endif // _WIN32

// ---------------- 九宫格参数 ----------------
// 3x3 宫格半透明覆盖在视频画面正中央：
//   看正前稍偏 = 5，看左上 = 1 ... 方向与屏幕位置一致（所见即所得）
static const int kGridN = 3;
struct GridUI {
    cv::Rect cells[3][3];
    cv::Rect area;          // 整个宫格区域
};

static void layoutGrid(GridUI& g, const cv::Rect& area)
{
    g.area = area;
    int w = area.width / kGridN, h = area.height / kGridN;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            g.cells[r][c] = cv::Rect(area.x + c * w, area.y + r * h, w, h);
}

// 由视线偏移 (-1..1) 推出宫格行列
// idle：正中央很小的"待机区"，避免发呆时在 5 附近抖动
// dead：左右/下排分界线，大于它才到左右/下列
// topDead：上排分界线，比 dead 小，让 1/2/3 更容易触发
static bool gazeToCell(const cv::Point2f& gaze, int& r, int& c,
                       float dead = 0.35f, float idle = 0.15f,
                       float topDead = 0.30f)
{
    if (std::fabs(gaze.x) < idle && std::fabs(gaze.y) < idle) return false;
    c = gaze.x < -dead ? 0 : (gaze.x > dead ? 2 : 1);
    r = gaze.y < -topDead ? 0 : (gaze.y > dead ? 2 : 1);
    return true;
}

// 画宫格（半透明覆盖在视频上）；progress 为当前聚焦格的驻留进度 0..1
static void drawGrid(cv::Mat& canvas, GridUI& g, int curR, int curC, bool hot, float progress)
{
    static const char* labels[3][3] = { {"1","2","3"}, {"4","5","6"}, {"7","8","9"} };
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) {
            bool isHot = hot && r == curR && c == curC;

            // 半透明底色：人脸和检测框仍透得出来
            cv::Rect cr = g.cells[r][c];
            cv::Mat roi = canvas(cr);
            cv::Mat lay(roi.size(), CV_8UC3,
                        isHot ? cv::Scalar(0, 150, 0) : cv::Scalar(50, 50, 50));
            cv::addWeighted(lay, isHot ? 0.55 : 0.40, roi, isHot ? 0.45 : 0.60, 0, roi);
            cv::rectangle(canvas, cr, isHot ? cv::Scalar(0, 220, 0) : cv::Scalar(90, 90, 90), 2);

            // 凝视进度条
            if (isHot) {
                float p = std::max(0.f, std::min(1.f, progress));
                cv::rectangle(canvas,
                    cv::Rect(cr.x + 2, cr.y + 2, (int)((cr.width - 4) * p), 6),
                    cv::Scalar(0, 255, 255), cv::FILLED);
            }
            int baseline = 0;
            cv::Size ts = cv::getTextSize(labels[r][c], cv::FONT_HERSHEY_SIMPLEX, 1.6, 3, &baseline);
            cv::Point org(cr.x + (cr.width - ts.width) / 2,
                          cr.y + (cr.height + ts.height) / 2);
            cv::putText(canvas, labels[r][c], org, cv::FONT_HERSHEY_SIMPLEX, 1.6,
                        isHot ? cv::Scalar(0, 255, 0) : cv::Scalar(230, 230, 230),
                        3, cv::LINE_AA);
        }
    }
}

// ---------------- 凝视选中（时间驱动，与帧率无关） ----------------
static const double DWELL_MS    = 900.0;   // 凝视约 0.9 秒选中
static const double GRACE_MS    = 450.0;   // 眨眼/短暂丢检的宽限（期内暂停进度不清零）
static const double COOLDOWN_MS = 200.0;   // 选中后的冷却

static double nowMs()
{
    return cv::getTickCount() * 1000.0 / cv::getTickFrequency();
}

struct DwellState {
    int focusR = -1, focusC = -1;
    double focusMs = 0.0;
    int candR = -1, candC = -1, candN = 0;
    double graceMs = 0.0;
    double cooldownMs = 0.0;
    int holdR = -1, holdC = -1;    // 选中后需先移开视线才可再次选中
    double lastMs = 0.0;
};

// 头部参考框：标定时录下的脸框（没有标定时用画面中央默认框）
static void drawHeadGuide(cv::Mat& canvas, const cv::Rect& guideFrame, const TrackResult& tr)
{
    cv::Scalar color(160, 160, 160);
    const char* label = "HEAD POSITION";
    if (tr.faceFound) {
        cv::Point fc(tr.faceBox.x + tr.faceBox.width / 2, tr.faceBox.y + tr.faceBox.height / 2);
        bool inside = fc.x >= guideFrame.x && fc.x <= guideFrame.x + guideFrame.width &&
                      fc.y >= guideFrame.y && fc.y <= guideFrame.y + guideFrame.height;
        float rw = (float)tr.faceBox.width / (float)std::max(1, guideFrame.width);
        float rh = (float)tr.faceBox.height / (float)std::max(1, guideFrame.height);
        bool sizeOk = rw > 0.65f && rw < 1.45f && rh > 0.65f && rh < 1.45f;
        if (inside && sizeOk) { color = cv::Scalar(0, 220, 0); label = "HEAD OK"; }
        else {
            color = cv::Scalar(0, 165, 255);
            label = inside ? "MOVE CLOSER / FARTHER" : "MOVE HEAD INTO FRAME";
        }
    } else {
        color = cv::Scalar(120, 120, 120);
    }
    const int dash = 12, gap = 7, th = 2;
    for (int x = guideFrame.x; x < guideFrame.x + guideFrame.width; x += dash + gap) {
        int x2 = std::min(x + dash, guideFrame.x + guideFrame.width);
        cv::line(canvas, cv::Point(x, guideFrame.y), cv::Point(x2, guideFrame.y), color, th);
        cv::line(canvas, cv::Point(x, guideFrame.y + guideFrame.height),
                 cv::Point(x2, guideFrame.y + guideFrame.height), color, th);
    }
    for (int y = guideFrame.y; y < guideFrame.y + guideFrame.height; y += dash + gap) {
        int y2 = std::min(y + dash, guideFrame.y + guideFrame.height);
        cv::line(canvas, cv::Point(guideFrame.x, y), cv::Point(guideFrame.x, y2), color, th);
        cv::line(canvas, cv::Point(guideFrame.x + guideFrame.width, y),
                 cv::Point(guideFrame.x + guideFrame.width, y2), color, th);
    }
    cv::putText(canvas, label,
                cv::Point(guideFrame.x + 2, std::max(20, guideFrame.y - 8)),
                cv::FONT_HERSHEY_SIMPLEX, 0.55, color, th, cv::LINE_AA);
}

// 控制模式显示名 / 循环切换
static const char* ctrlName(ControlMode m)
{
    switch (m) {
    case ControlMode::EyeOnly:  return "EYE ONLY";
    case ControlMode::HeadOnly: return "HEAD ONLY";
    default:                    return "FUSED";
    }
}
static ControlMode nextCtrl(ControlMode m)
{
    return (ControlMode)(((int)m + 1) % 3);
}

// 头部量程太小（标定时几乎没动头）时，线性映射会把极小的 rawHead 放大到 ±1，
// 融合后控制量会被头部通道拖到角落（例如居中却选中 7）。此时自动退回只用眼睛。
static bool headScaleUsable(const CalibData& cd)
{
    const float kMinUsableHead = 0.03f;
    return cd.headValid && std::min(cd.headScale.x, cd.headScale.y) >= kMinUsableHead;
}

static void chooseSafeControlMode(GazeTracker& tracker, bool announce)
{
    const CalibData& cd = tracker.calibration();
    if (!headScaleUsable(cd) && cd.eyeValid) {
        if (tracker.controlMode() != ControlMode::EyeOnly) {
            tracker.setControlMode(ControlMode::EyeOnly);
            if (announce)
                std::cout << "[CTRL] head calibration too small (hScale=(" << cd.headScale.x
                          << "," << cd.headScale.y << ")); using EYE ONLY to avoid saturation. "
                          << "Press H to override, or redo K with larger head movement.\n";
        }
    } else if (!cd.eyeValid && cd.headValid) {
        if (tracker.controlMode() != ControlMode::HeadOnly) {
            tracker.setControlMode(ControlMode::HeadOnly);
            if (announce)
                std::cout << "[CTRL] eye calibration invalid; using HEAD ONLY\n";
        }
    }
}

// 在摄像头上画检测框、视线十字，以及头/眼/融合三个方向向量
// （向量从脸框中心出发：绿=眼睛，橙=头部，品红=融合结果）
static void drawOverlay(cv::Mat& frame, const TrackResult& tr)
{
    if (!tr.faceFound) {
        cv::putText(frame, "No face", cv::Point(10, 30),
                    cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 255), 2);
        return;
    }
    cv::rectangle(frame, tr.faceBox, cv::Scalar(0, 255, 255), 2);
    int pupils = 0;
    for (auto& e : tr.eyes) {
        cv::rectangle(frame, e.box, cv::Scalar(255, 0, 0), 1);
        if (e.hasPupil) {
            cv::circle(frame, e.pupil, 3, cv::Scalar(0, 0, 255), cv::FILLED);
            pupils++;
        }
    }
    // 调试信息：期望 eyes=2 pupil=2，不足时说明眼睛没检到/瞳孔没找到
    cv::putText(frame, "eyes=" + std::to_string(tr.eyes.size()) +
                       "  pupil=" + std::to_string(pupils),
                cv::Point(10, 58), cv::FONT_HERSHEY_SIMPLEX, 0.6,
                pupils >= 2 ? cv::Scalar(0, 255, 0) : cv::Scalar(0, 165, 255), 2);

    // 头 / 眼 / 融合 三个方向向量（脸框中心为原点）
    cv::Point fc(tr.faceBox.x + tr.faceBox.width / 2,
                 tr.faceBox.y + tr.faceBox.height / 2);
    auto arrow = [&](const cv::Point2f& g, const cv::Scalar& c, int thick) {
        cv::Point tip = fc + cv::Point((int)(g.x * 0.45f * tr.faceBox.width),
                                       (int)(g.y * 0.45f * tr.faceBox.height));
        cv::line(frame, fc, tip, c, thick, cv::LINE_AA);
        cv::circle(frame, tip, 4, c, cv::FILLED);
    };
    arrow(tr.gazeEye,  cv::Scalar(0, 255, 0), 2);     // 绿：眼睛
    arrow(tr.gazeHead, cv::Scalar(0, 165, 255), 2);   // 橙：头部
    arrow(tr.gaze,     cv::Scalar(255, 0, 255), 1);   // 品红：融合

    // 用一个小十字显示当前控制量（画在画面中心附近）
    cv::Point center(frame.cols / 2, frame.rows / 2);
    cv::Point tip = center + cv::Point((int)(tr.gaze.x * 80), (int)(tr.gaze.y * 80));
    cv::line(frame, center, tip, cv::Scalar(0, 255, 0), 2);
    cv::circle(frame, tip, 6, cv::Scalar(0, 255, 0), 2);
}

// 标定状态简称（用于调试行）
static const char* calibStateName(const GazeTracker& t)
{
    if (t.hasEyeCalibration() && t.hasHeadCalibration()) return "EYE+HEAD";
    if (t.hasEyeCalibration()) return "EYE";
    if (t.hasHeadCalibration()) return "HEAD";
    return "AUTO";
}

// 标定覆盖层：目标格、注视圆点、采集进度与提示
static void drawCalibration(cv::Mat& canvas, const GridUI& grid, const GazeTracker& t)
{
    int r = 1, c = 1;
    t.calibTargetCell(r, c);
    cv::Rect cr = grid.cells[r][c];
    cv::Point center(cr.x + cr.width / 2, cr.y + cr.height / 2);

    cv::rectangle(canvas, cr, cv::Scalar(0, 220, 220), 3);
    int radius = 16 + (t.calibPreparing() ? 4 : 0);
    cv::circle(canvas, center, radius, cv::Scalar(0, 255, 255), cv::FILLED, cv::LINE_AA);
    cv::circle(canvas, center, radius + 12, cv::Scalar(0, 200, 200), 2, cv::LINE_AA);

    float p = t.calibProgress();
    if (p > 0.001f) {
        cv::ellipse(canvas, center, cv::Size(radius + 24, radius + 24), 0.0,
                    -90.0, -90.0 + 360.0 * p, cv::Scalar(0, 255, 0), 5, cv::LINE_AA);
    }

    std::string msg = std::string("CALIBRATION ") + (t.calibHeadPhase() ? "HEAD " : "EYE ")
                    + std::to_string(t.calibStep() + 1) + "/" + std::to_string(t.calibTotal());
    if (t.calibPreparing())      msg += "  -  get ready, look at the dot";
    else if (t.calibHeadPhase()) msg += "  -  turn head toward the dot";
    else                         msg += "  -  keep head still, look at the dot";

    cv::putText(canvas, msg, cv::Point(10, canvas.rows - 40),
                cv::FONT_HERSHEY_SIMPLEX, 0.6, cv::Scalar(0, 255, 255), 2, cv::LINE_AA);
    cv::putText(canvas, "ESC = cancel calibration", cv::Point(10, canvas.rows - 12),
                cv::FONT_HERSHEY_SIMPLEX, 0.55, cv::Scalar(220, 220, 220), 1, cv::LINE_AA);
}

// 语音提示：每一步的注视方向；中文优先，无中文语音时说英文
static void speakCalibStep(VoiceGuide& voice, const GazeTracker& t)
{
    int step = t.calibStep() + 1;
    if (!t.calibHeadPhase()) {
        switch (step) {
        case 1: voice.say(L"眼动标定，第一点。请保持头部不动，注视屏幕中央的圆点。",
                          L"Eye calibration, point one. Keep your head still and look at the center dot."); break;
        case 2: voice.say(L"第二点，请向左看。", L"Point two, look left."); break;
        case 3: voice.say(L"第三点，请向右看。", L"Point three, look right."); break;
        case 4: voice.say(L"第四点，请向上看。", L"Point four, look up."); break;
        case 5: voice.say(L"第五点，请向下看。", L"Point five, look down."); break;
        default: break;
        }
    } else {
        switch (step) {
        case 1: voice.say(L"眼动标定完成。现在做头部标定，请用头部跟随圆点，眼睛继续看着圆点。第一点，回到中央。",
                          L"Eye calibration complete. Head calibration: follow the dot with your head. Point one, back to the center."); break;
        case 2: voice.say(L"第二点，头部向左转。", L"Point two, turn your head left."); break;
        case 3: voice.say(L"第三点，头部向右转。", L"Point three, turn your head right."); break;
        case 4: voice.say(L"第四点，头向上抬。", L"Point four, tilt your head up."); break;
        case 5: voice.say(L"第五点，头向下低。", L"Point five, tilt your head down."); break;
        default: break;
        }
    }
}

// 找级联分类器目录：优先程序目录 data/haarcascades，其次环境变量 OPENCV_DIR
static std::string findCascadeDir()
{
    const char* candidates[] = {
        "data/haarcascades",
        "../data/haarcascades",
        "../../data/haarcascades",
        "EyeGazePassword/data/haarcascades",
    };
    for (auto p : candidates) {
        cv::FileStorage fs(std::string(p) + "/haarcascade_frontalface_alt2.xml", cv::FileStorage::READ);
        if (fs.isOpened()) return p;
    }
    const char* opencvDir = getenv("OPENCV_DIR");
    if (opencvDir)
        return std::string(opencvDir) + "/etc/haarcascades";
    return "";
}

// 没指定 --camera 时，逐个试摄像头，挑第一个"画面不黑"的
// （笔记本 0 号常是红外/虚拟摄像头，取到的帧接近全黑）
static int autoPickCamera()
{
    for (int i = 0; i < 4; i++) {
        cv::VideoCapture c(i);
        if (!c.isOpened()) continue;
        cv::Mat f;
        for (int k = 0; k < 10; k++) c >> f;   // 丢掉前几帧再判断
        if (f.empty()) continue;
        cv::Scalar m = cv::mean(f);
        double avg = (m[0] + m[1] + m[2]) / 3.0;
        std::cout << "[INFO] camera " << i << " mean=" << avg
                  << (avg > 30 ? "  <- use" : "  (dark, skip)") << "\n";
        if (avg > 30) return i;
    }
    std::cout << "[WARN] no bright camera found, fallback to 0\n";
    return 0;
}

int main(int argc, char** argv)
{
    int camIndex = 0;
    bool camSpecified = false;
    std::string videoPath;
    int maxFrames = 0;          // 0 = 不限制；便于离线视频快速验证
    bool autoCalib = false;     // --calibrate：启动即进入引导式标定
    bool loopVideo = false;     // --loop：循环播放视频，便于无摄像头验证标定
    bool noGui = false;         // --no-gui：不创建窗口/不渲染（CI 冒烟测试、纯算法验证用）
    bool windowed = false;      // --windowed：窗口模式（默认全屏）
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--camera" && i + 1 < argc)      { camIndex = std::atoi(argv[++i]); camSpecified = true; }
        else if (a == "--video" && i + 1 < argc)  { videoPath = argv[++i]; }
        else if (a == "--frames" && i + 1 < argc) { maxFrames = std::atoi(argv[++i]); }
        else if (a == "--calibrate")              { autoCalib = true; }
        else if (a == "--loop")                   { loopVideo = true; }
        else if (a == "--no-gui")                 { noGui = true; }
        else if (a == "--windowed")               { windowed = true; }
    }

    GazeTracker tracker;
    std::string cascadeDir = findCascadeDir();
    if (cascadeDir.empty() || !tracker.load(cascadeDir)) {
        std::cerr << "[ERROR] cannot load haarcascades. Put xml files under data/haarcascades\n";
        return 1;
    }
    std::cout << "[INFO] cascades loaded from: " << cascadeDir << "\n";

    // 引导式标定：优先加载已有标定文件，没有则使用自动量程
    std::string calibPath = "data/calibration.yml";
    bool calibLoaded = false;
    const char* calibCandidates[] = {
        "data/calibration.yml",
        "../data/calibration.yml",
        "../../data/calibration.yml",
    };
    for (auto p : calibCandidates) {
        std::ifstream f(p);
        if (!f.good()) continue;   // 先判断文件是否存在，避免 OpenCV 刷一堆打开失败日志
        if (tracker.loadCalibration(p)) { calibPath = p; calibLoaded = true; break; }
    }
    if (calibLoaded) {
        const CalibData& cd = tracker.calibration();
        std::cout << "[CALIB] loaded " << calibPath
                  << " (eye=" << (cd.eyeValid ? "on" : "off")
                  << ", head=" << (cd.headValid ? "on" : "off") << ")\n";
    } else {
        std::cout << "[CALIB] no calibration.yml yet; using auto-range. Press K to calibrate.\n";
    }
    // 已加载的标定若头部量程过小，直接退回 EYE ONLY，避免头部通道饱和把视线拖偏
    if (calibLoaded) chooseSafeControlMode(tracker, true);

    // ---------- 任务1：摄像头采集 ----------
    cv::VideoCapture cap;
    if (!videoPath.empty()) {
        cap.open(videoPath);
    } else {
        if (!camSpecified) camIndex = autoPickCamera();   // 自动挑正常摄像头
        cap.open(camIndex);
        if (cap.isOpened()) {
            // 尽量用高分辨率：眼框像素更多，标定与瞳孔定位更稳
            cap.set(cv::CAP_PROP_FRAME_WIDTH, 1280);
            cap.set(cv::CAP_PROP_FRAME_HEIGHT, 720);
        }
    }
    if (!cap.isOpened()) {
        std::cerr << "[ERROR] cannot open camera/video. Try: --camera 1  or  --video test.mp4\n";
        return 1;
    }
    std::cout << "[INFO] using " << (videoPath.empty() ? "camera " : "video ")
              << (videoPath.empty() ? std::to_string(camIndex) : videoPath) << "\n";

    const std::string winMain = "EyeGazePassword";
#ifdef _WIN32
    const int screenW = GetSystemMetrics(SM_CXSCREEN);
    const int screenH = GetSystemMetrics(SM_CYSCREEN);
#else
    const int screenW = 1920, screenH = 1080;
#endif
    bool fullscreen = !windowed;
    auto applyWindowMode = [&](bool fs) {
        if (noGui) return;
        if (fs) {
            cv::setWindowProperty(winMain, cv::WND_PROP_FULLSCREEN, cv::WINDOW_FULLSCREEN);
        } else {
            cv::setWindowProperty(winMain, cv::WND_PROP_FULLSCREEN, cv::WINDOW_NORMAL);
            cv::resizeWindow(winMain, 960, 720);
            cv::moveWindow(winMain, 80, 60);
        }
    };
    if (!noGui) {
        cv::namedWindow(winMain, cv::WINDOW_NORMAL);
#ifdef _WIN32
        installMenu(winMain);   // 挂菜单栏：文件/模式/帮助
#endif
        applyWindowMode(fullscreen);
        std::cout << "[INFO] display: " << (fullscreen ? "fullscreen" : "windowed")
                  << "  screen=" << screenW << "x" << screenH << "  (press F to toggle)\n";
    }

    // 语音指导：延迟到首帧检测完成后再初始化，避免影响 OpenCV 并行后端
    VoiceGuide voice;
    bool voiceInited = false;

    if (autoCalib) {
        tracker.startCalibration();
        std::cout << "[CALIB] auto-start via --calibrate\n";
    }

    GridUI grid;
    PasswordGate gate;
    bool passwordMode = false;
    int calibCooldown = 0;   // 标定结束后短暂禁止选格，避免残留视线误选
    int calibToast = 0;      // “标定完成”提示持续时间（帧）
    DwellState dwell;        // 时间驱动的凝视选中状态机
    dwell.lastMs = nowMs();

    cv::Mat frame;
    int frameNo = 0;
    while (true) {
        cap >> frame;
        if (frame.empty()) {
            if (loopVideo && !videoPath.empty()) {   // 离线验证：视频循环播放
                cap.open(videoPath);
                if (!cap.isOpened()) break;
                continue;
            }
            break;
        }
        if (maxFrames > 0 && frameNo >= maxFrames) break;
        ++frameNo;
        cv::flip(frame, frame, 1); // 镜像，符合照镜子习惯

        TrackResult tr = tracker.process(frame);

        // 首帧检测已完成（OpenCV 并行后端已初始化），此时再初始化 SAPI
        // （--no-gui 的 CI 冒烟测试不初始化语音，避免无人值守时播报）
        if (!noGui && !voiceInited) {
            voiceInited = true;
            bool voiceOk = voice.init();
            if (voiceOk) {
                std::cout << "[VOICE] SAPI ready (" << (voice.chineseVoice() ? "Chinese" : "English fallback")
                          << "); V toggles voice\n" << std::flush;
                if (!autoCalib && voice.enabled())
                    voice.say(L"语音指导已就绪。按 K 开始标定。", L"Voice guide ready. Press K to calibrate.");
            } else {
                std::cout << "[VOICE] SAPI unavailable; voice guide disabled\n" << std::flush;
            }
        }

        // 标定完成：打印中心/量程并落盘
        if (tracker.consumeCalibFinished()) {
            const CalibData& cd = tracker.calibration();
            std::cout << "[CALIB] finished: eye "
                      << (tracker.calibLastEyeOk() ? "OK" : "failed/kept")
                      << ", head " << (tracker.calibLastHeadOk() ? "OK" : "failed/kept") << "\n";
            if (cd.eyeValid) {
                std::cout << "  eye  center=(" << cd.eyeCenter.x << ", " << cd.eyeCenter.y
                          << ") scale=(" << cd.eyeScale.x << ", " << cd.eyeScale.y
                          << ") upY=" << cd.eyeScaleUpY << " downY=" << cd.eyeScaleDownY << "\n";
            }
            if (cd.headValid) {
                std::cout << "  head center=(" << cd.headCenter.x << ", " << cd.headCenter.y
                          << ") scale=(" << cd.headScale.x << ", " << cd.headScale.y
                          << ") upY=" << cd.headScaleUpY << " downY=" << cd.headScaleDownY << "\n";
            }
            if (tracker.calibrationValid()) {
                if (tracker.saveCalibration(calibPath))
                    std::cout << "[CALIB] saved " << calibPath << "\n";
                else
                    std::cout << "[CALIB] WARNING: cannot save " << calibPath << "\n";
            } else {
                std::cout << "[CALIB] no valid calibration; still using auto-range\n";
            }
            std::cout.flush();

            if (tracker.calibLastEyeOk() && tracker.calibLastHeadOk())
                voice.say(L"标定完成，眼动和头部标定均成功。请回到正前方。",
                          L"Calibration complete. Eye and head succeeded. Please return to the center.");
            else if (tracker.calibLastEyeOk())
                voice.say(L"标定完成，眼动成功，头部未成功。可以按 K 重做。",
                          L"Calibration complete. Eye succeeded, head failed. Press K to retry.");
            else if (tracker.calibLastHeadOk())
                voice.say(L"标定完成，头部成功，眼动未成功。可以按 K 重做。",
                          L"Calibration complete. Head succeeded, eye failed. Press K to retry.");
            else
                voice.say(L"标定失败，请调整坐姿和光线后按 K 重试。",
                          L"Calibration failed. Adjust your position and lighting, then press K to retry.");

            chooseSafeControlMode(tracker, true);
            calibCooldown = 40;
            calibToast = 75;
        }

        // 标定分步日志：方便无界面/远程调试时确认当前阶段
        static int lastCalibStepKey = -1;
        if (tracker.isCalibrating()) {
            int k = (tracker.calibHeadPhase() ? 100 : 0) + tracker.calibStep();
            if (k != lastCalibStepKey) {
                lastCalibStepKey = k;
                std::cout << "[CALIB] " << (tracker.calibHeadPhase() ? "HEAD " : "EYE ")
                          << (tracker.calibStep() + 1) << "/" << tracker.calibTotal()
                          << (tracker.calibPreparing() ? "  (get ready)" : "") << "\n"
                          << std::flush;
                speakCalibStep(voice, tracker);
            }
        } else {
            lastCalibStepKey = -1;
        }

        drawOverlay(frame, tr);

        // 单栏布局：九宫格半透明覆盖在视频正中央（底部留状态栏）
        cv::Mat canvas = frame.clone();
        int barH = 56;
        int gs = std::min(canvas.cols, canvas.rows - barH) * 85 / 100;
        layoutGrid(grid, cv::Rect((canvas.cols - gs) / 2,
                                  (canvas.rows - barH - gs) / 2, gs, gs));

        if (calibCooldown > 0) --calibCooldown;
        double tnow = nowMs();
        double dtms = std::min(200.0, std::max(0.0, tnow - dwell.lastMs));
        dwell.lastMs = tnow;

        bool anyPupil = false;
        for (const auto& e : tr.eyes) if (e.hasPupil) { anyPupil = true; break; }
        bool eyesLost = !anyPupil;

        int rawR = -1, rawC = -1;
        bool hasDir = false;
        if (!tracker.isCalibrating() && calibCooldown <= 0 && tr.faceFound && !eyesLost)
            hasDir = gazeToCell(tr.gaze, rawR, rawC);

        int curR = -1, curC = -1;
        bool hot = false;
        int picked = 0;

        if (tracker.isCalibrating()) {
            dwell = DwellState();
            dwell.lastMs = tnow;
        } else if (hasDir) {
            // 选中后必须先离开该格，避免视线还没移开就重复选中
            if (dwell.holdR >= 0 && (rawR != dwell.holdR || rawC != dwell.holdC))
                dwell.holdR = dwell.holdC = -1;
            bool holding = dwell.holdR >= 0;

            // 迟滞：新格需连续出现 3 帧才切换，避免格子边界处来回抖
            if (rawR == dwell.focusR && rawC == dwell.focusC) {
                dwell.candN = 0;
            } else {
                if (rawR == dwell.candR && rawC == dwell.candC) dwell.candN++;
                else { dwell.candR = rawR; dwell.candC = rawC; dwell.candN = 1; }
                if (dwell.focusR < 0 || dwell.candN >= 3) {
                    dwell.focusR = rawR; dwell.focusC = rawC;
                    dwell.focusMs = 0.0;
                    dwell.candN = 0;
                }
            }
            dwell.graceMs = 0.0;
            if (dwell.cooldownMs > 0.0)
                dwell.cooldownMs = std::max(0.0, dwell.cooldownMs - dtms);
            if (dwell.focusR == rawR && dwell.focusC == rawC) {
                if (!holding && dwell.cooldownMs <= 0.0) {
                    dwell.focusMs += dtms;
                    if (dwell.focusMs >= DWELL_MS) {
                        picked = dwell.focusR * 3 + dwell.focusC + 1;
                        dwell.holdR = dwell.focusR;
                        dwell.holdC = dwell.focusC;
                        dwell.focusMs = 0.0;
                        dwell.cooldownMs = COOLDOWN_MS;
                    }
                }
                curR = dwell.focusR; curC = dwell.focusC;
                hot = !holding;
            } else if (dwell.focusR >= 0) {
                curR = dwell.focusR; curC = dwell.focusC;
                hot = true;
            }
        } else if (eyesLost || !tr.faceFound || calibCooldown > 0) {
            // 眨眼 / 短暂丢检 / 标定冷却：宽限期内暂停进度（不清零），超时才清零
            dwell.graceMs += dtms;
            if (dwell.graceMs > GRACE_MS) {
                dwell.focusMs = 0.0;
                dwell.focusR = dwell.focusC = -1;
                dwell.candN = 0;
            }
            curR = dwell.focusR; curC = dwell.focusC;
            hot = dwell.focusR >= 0;
        } else {
            // 看向正前方待机区：进度缓慢回退
            dwell.graceMs = 0.0;
            dwell.focusMs = std::max(0.0, dwell.focusMs - dtms * 1.5);
            if (dwell.focusMs <= 0.0) {
                dwell.focusR = dwell.focusC = -1;
                dwell.candN = 0;
            }
            curR = dwell.focusR; curC = dwell.focusC;
            hot = dwell.focusR >= 0;
        }

        float progress = (dwell.focusMs > 0.0)
                             ? (float)std::min(1.0, dwell.focusMs / DWELL_MS)
                             : 0.f;

        // 调试：眼/头/融合三路数值。head 长期为 0 说明没检到脸或转角项被关掉；
        // ctl 长期在 (-0.15,0.15) 说明还停在待机区，要往格子方向看（或动动头）
        {
            char dbg[160];
            snprintf(dbg, sizeof(dbg), "eye=(%.2f,%.2f)  head=(%.2f,%.2f)  ctl=(%.2f,%.2f)%s",
                     tr.gazeEye.x, tr.gazeEye.y, tr.gazeHead.x, tr.gazeHead.y,
                     tr.gaze.x, tr.gaze.y, hot ? "  aiming" : "");
            cv::putText(canvas, dbg, cv::Point(10, 84),
                        cv::FONT_HERSHEY_SIMPLEX, 0.55, cv::Scalar(255, 255, 0), 1);
            snprintf(dbg, sizeof(dbg), "cell=(%d,%d)  Ctrl:%s  pose:%s",
                     curR, curC, ctrlName(tracker.controlMode()),
                     tracker.poseEnabled() ? (tr.poseFresh ? "on" : "hold") : "off");
            cv::putText(canvas, dbg, cv::Point(10, 106),
                        cv::FONT_HERSHEY_SIMPLEX, 0.55, cv::Scalar(255, 255, 0), 1);

            // 原始值与标定状态：调眼/头标定时看这一行
            snprintf(dbg, sizeof(dbg), "rawEye=(%.2f,%.2f) rawHead=(%.2f,%.2f) calib=%s voice=%s%s",
                     tr.rawEye.x, tr.rawEye.y, tr.rawHead.x, tr.rawHead.y,
                     calibStateName(tracker), voice.enabled() ? "ON" : "OFF",
                     tracker.isCalibrating() ? "  CALIBRATING" : "");
            cv::putText(canvas, dbg, cv::Point(10, 128),
                        cv::FONT_HERSHEY_SIMPLEX, 0.5, cv::Scalar(0, 220, 220), 1);
            const CalibData& cd = tracker.calibration();
            if (cd.eyeValid || cd.headValid) {
                snprintf(dbg, sizeof(dbg), "eScale=(%.2f,%.2f)  hScale=(%.2f,%.2f)",
                         cd.eyeScale.x, cd.eyeScale.y, cd.headScale.x, cd.headScale.y);
                cv::putText(canvas, dbg, cv::Point(10, 148),
                            cv::FONT_HERSHEY_SIMPLEX, 0.5, cv::Scalar(0, 220, 220), 1);
            }
        }

        drawGrid(canvas, grid, curR, curC, hot, progress);
        if (tracker.isCalibrating())
            drawCalibration(canvas, grid, tracker);

        // 头部参考框（标定时自动记录；没有标定就用画面中央默认框）
        {
            cv::Rect guideFrame;
            if (tracker.calibration().hasFaceGuide)
                guideFrame = tracker.calibration().faceGuide;
            else
                guideFrame = cv::Rect(frame.cols * 35 / 100, frame.rows * 22 / 100,
                                      frame.cols * 30 / 100, frame.rows * 56 / 100);
            drawHeadGuide(canvas, guideFrame, tr);
        }

        // ---------- 任务5：密码输入 ----------
        // 宫格数字 1~9 对应密码按键；演示密码为 1234
        if (picked > 0 && !tracker.isCalibrating()) {
            if (passwordMode) {
                gate.inputDigit((char)('0' + picked));
                std::cout << "[KEY] " << picked << "  password=" << gate.entered() << "\n";
            } else {
                std::cout << "[GAZE] looking at " << picked << "\n";
            }
        }

        // 底部状态栏（标定中由 drawCalibration 负责提示）
        if (!tracker.isCalibrating()) {
            if (calibToast > 0) {
                cv::putText(canvas, "CALIBRATION FINISHED - see console",
                            cv::Point(10, frame.rows - 40),
                            cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(0, 255, 0), 2);
                --calibToast;
            } else {
                std::string status = passwordMode ? "Mode: PASSWORD (demo pw = 1234)" : "Mode: GAZE DEMO";
                if (gate.state() == 1) status += "  >> ACCESS GRANTED";
                if (gate.state() == 2) status += "  >> WRONG PASSWORD";
                cv::putText(canvas, status, cv::Point(10, frame.rows - 40),
                            cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(255, 255, 255), 2);

                // 已输入的密码用 * 显示
                std::string mask(gate.entered().size(), '*');
                mask += std::string(PasswordGate::kLen - gate.entered().size(), '_');
                cv::putText(canvas, "PIN: " + mask, cv::Point(10, frame.rows - 12),
                            cv::FONT_HERSHEY_SIMPLEX, 0.9, cv::Scalar(0, 255, 255), 2);
            }
        }

        int key = -1;
        if (!noGui) {
            if (fullscreen) {
                cv::Mat shown;
                cv::resize(canvas, shown, cv::Size(screenW, screenH));
                cv::imshow(winMain, shown);
            } else {
                cv::imshow(winMain, canvas);
            }
            key = cv::waitKey(30);
        }

        auto toggleVoice = [&]() {
            voice.toggle();
            std::cout << "[VOICE] " << (voice.enabled() ? "ON" : "OFF") << "\n";
            if (voice.enabled())
                voice.say(L"语音指导已开启。", L"Voice guide on.");
        };

        // 处理菜单命令（菜单过程只记录，真正执行放这里）
#ifdef _WIN32
        if (g_menuQuit) break;
        if (g_menuCmd == 7) { toggleVoice(); g_menuCmd = 0; }
        if (g_menuCmd == 5) {                                    // 开始引导式标定
            if (!tracker.isCalibrating()) {
                tracker.startCalibration();
                std::cout << "[CALIB] started: 5 eye points, then 5 head points\n";
            }
            g_menuCmd = 0;
        }
        if (g_menuCmd == 6) {                                    // 清除标定
            tracker.clearCalibration();
            std::remove(calibPath.c_str());
            std::cout << "[CALIB] cleared; using auto-range\n";
            voice.say(L"已清除标定，恢复自动量程。", L"Calibration cleared. Using auto range.");
            g_menuCmd = 0;
        }
        if (!tracker.isCalibrating()) {
            if (g_menuCmd == 1) { gate.clear(); g_menuCmd = 0; }
            if (g_menuCmd == 2) { passwordMode = !passwordMode; gate.clear(); g_menuCmd = 0; }
            if (g_menuCmd == 3) {                                // 切换控制模式
                tracker.setControlMode(nextCtrl(tracker.controlMode()));
                std::cout << "[CTRL] " << ctrlName(tracker.controlMode()) << "\n";
                g_menuCmd = 0;
            }
            if (g_menuCmd == 4) {                                // 重取零位/中立位
                tracker.recenterCalibration();
                if (tracker.calibrationValid()) tracker.saveCalibration(calibPath);
                std::cout << "[CALIB] zero recentered\n";
                voice.say(L"已重新取零位。", L"Zero position recentered.");
                g_menuCmd = 0;
            }
        } else {
            g_menuCmd = 0;   // 标定中忽略其它菜单命令
        }
#endif

        if (tracker.isCalibrating()) {
            if (key == 27) {                                     // 标定中 ESC 只取消标定
                tracker.cancelCalibration();
                std::cout << "[CALIB] cancelled\n";
                voice.say(L"已取消标定。", L"Calibration cancelled.");
            }
            if (key == 'v' || key == 'V') toggleVoice();         // 标定中也可静音
            // 标定中忽略其它按键，避免误操作
        } else {
            if (key == 27 || key == 'q' || key == 'Q') break;    // ESC/Q 退出

            if (key == 'f' || key == 'F') {                      // 全屏 / 窗口切换
                fullscreen = !fullscreen;
                applyWindowMode(fullscreen);
                std::cout << "[INFO] display mode: " << (fullscreen ? "fullscreen" : "windowed") << "\n";
            }

            if (key == 'k' || key == 'K') {                      // 开始引导式标定
                tracker.startCalibration();
                std::cout << "[CALIB] started: 5 eye points, then 5 head points\n";
                std::cout << "[CALIB] EYE phase: keep head still, look at the dot\n";
            }
            if (key == 'x' || key == 'X') {                      // 清除标定
                tracker.clearCalibration();
                std::remove(calibPath.c_str());
                std::cout << "[CALIB] cleared; using auto-range\n";
                voice.say(L"已清除标定，恢复自动量程。", L"Calibration cleared. Using auto range.");
            }
            if (key == 'v' || key == 'V') toggleVoice();         // 语音指导开关
            if (key == 'r' || key == 'R') gate.clear();          // 重输
            if (key == 'm' || key == 'M') {                      // 切换 视线/密码 模式
                passwordMode = !passwordMode;
                gate.clear();
            }
            if (key == 'h' || key == 'H') {                      // 切换控制模式：融合/眼睛/头部
                tracker.setControlMode(nextCtrl(tracker.controlMode()));
                std::cout << "[CTRL] " << ctrlName(tracker.controlMode()) << "\n";
            }
            if (key == 'c' || key == 'C') {                      // 重取零位
                tracker.recenterCalibration();
                if (tracker.calibrationValid()) tracker.saveCalibration(calibPath);
                std::cout << "[CALIB] zero recentered\n";
                voice.say(L"已重新取零位。", L"Zero position recentered.");
            }
            if (key == 'p' || key == 'P') {                      // 头部转角项开关（调符号用）
                tracker.setPoseEnabled(!tracker.poseEnabled());
                std::cout << "[HEAD] pose term " << (tracker.poseEnabled() ? "ON" : "OFF") << "\n";
            }
            // 键盘数字路：与眼控同一入口，方便对比测试（仅密码模式）
            if (passwordMode && key >= '1' && key <= '9') {
                gate.inputDigit((char)key);
                std::cout << "[KEY-kbd] " << (char)key
                          << "  password=" << gate.entered() << "\n";
            }
        }
    }
    std::cout << "[INFO] processed " << frameNo << " frames\n";
    return 0;
}
