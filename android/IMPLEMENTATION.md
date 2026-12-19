# Android 端实现说明

## 界面

- `MainActivity`（竖屏，前置摄像头在屏幕上方中央，减少横屏时摄像头在侧边造成的视线偏移）：
  - `help_overlay`：启动时显示的中文使用说明（标题、可滚动说明、开始按钮）；
  - `FillJavaCameraView`：OpenCV 相机预览，重写 `deliverAndDrawFrame` 用 `max(宽比,高比)`
    做中心裁剪，让 4:3 摄像头画面铺满 20:9 屏幕（不再有黑边）；
  - `GazeOverlayView`：独立透明覆盖层，用 Android Canvas 在**屏幕坐标**上画九宫格、
    选中进度、标定目标黄点和视线十字，因此九宫格始终按整屏布局，不受预览裁剪影响；
  - 竖屏帧方向：Camera1 回调是传感器横向画面；读取前置 `CameraInfo.orientation` 和
    `Display.getRotation()`，按官方公式得到顺时针旋转角度（典型前置 orientation=270 → 顺时针 90°），
    旋转后再左右镜像；`FillJavaCameraView` 用旋转后的宽高计算 `max(宽比,高比)` 做中心裁剪；
  - 兜底：如果 CameraInfo 方向下连续找不到人脸，每 1.5 秒自动尝试下一个 90° 方向
    （最多额外 3 次），检测到人脸后锁定；四个方向都没找到则回到 CameraInfo 方向并停止探测，
    避免用户在画面外时预览一直旋转（正常手机第一帧就会锁定）；
  - 旋转后的 Mat 宽高与 `mFrameWidth/mFrameHeight` 互换，`FillJavaCameraView` 会临时交换尺寸
    并调用 `AllocateCache()` 重建缓存 Bitmap，避免 `Utils.matToBitmap` 尺寸断言失败；
  - 顶部 `TextView`：状态和检测数量（eyes/pupil）；
  - 底部按钮：开始标定、取零位、切换模式、重输、说明。
- 摄像头帧上只由 OpenCV 绘制人脸框（黄）、眼睛框（蓝）、瞳孔点（红）；九宫格等由覆盖层绘制。
- 启动/恢复时通过 `SYSTEM_UI_FLAG_IMMERSIVE_STICKY` 隐藏状态栏和导航栏，
  并用 `LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES` 让内容延伸到挖孔区，避免边缘黑边。

## 检测与视线（`GazeTracker.java`）

1. `cvtColor` + `equalizeHist` 得到灰度图；
2. Haar：`haarcascade_frontalface_alt2` 找脸；
3. 人脸框上半 55% 用 `haarcascade_eye_tree_eyeglasses`（回退 `haarcascade_eye`）找眼睛；
4. 每个眼框内：高斯模糊、OTSU 反相阈值、椭圆掩码、开运算，暗像素质心作为瞳孔；
5. 眼通道：瞳孔相对眼框中心的归一化偏移；
6. 头通道：脸框中心相对标定中立位的平移 0.7 + 眼中点相对脸框的转角代理 0.3；
7. 融合特征 = 0.55 × 眼 + 0.55 × 头；
8. 5 点标定后用中心/两轴量程映射到 `[-1,1]`，并处理左右/上下方向符号；
9. 凝视状态机：待机区（0.15）、**0.5 死区**（标定把左/右、上/下格中心映射到 ±1，格边界正好在 ±0.5，故与屏幕九宫格边界对齐）、连续 3 帧迟滞、0.9 秒驻留、眨眼/短暂丢检 450ms 宽限、选中后 200ms 冷却 + 需移开视线才能再次选中。

## 5 点标定（`MainActivity`）

- 目标顺序：中心、左、右、上、下；
- 每点：眼睛可见后先稳定约 0.6 秒，再采集约 1.5 秒；样本不足 10 帧或幅度太小会失败；
- 完成后计算中心与两轴量程，取左右/上下方向符号，写入 `GazeTracker`；
- 取零位：把当前融合特征作为新的中心，只平移不改量程；
- 标定只保存在本次运行中（重启 App 需要重新标定）。

## 密码（`PasswordGate.java`）

- 4 位缓冲，`1234` 为演示密码；
- 选满 4 位判断：正确 `ACCESS GRANTED`，错误 `WRONG PASSWORD`；
- `重输` 清空缓冲和状态。
