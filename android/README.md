# 眼神密码 Android 演示版（任务 6）

这是一个**打开应用先显示汉语使用说明**、再进入前置摄像头九宫格选数字的安卓演示 App。
它实现了指导书 5.2 建议的最小功能裁剪：

- **全屏摄像头预览**（`FillJavaCameraView` 用中心裁剪铺满屏幕，隐藏系统栏并延伸到挖孔区），
  人脸框 / 眼睛框 / 瞳孔红点（任务 1~3）；
- **屏幕坐标九宫格**（`GazeOverlayView` 直接画在整屏上，不再限制在摄像头帧的小区域里），
  约 0.9 秒凝视选中（任务 4）；
- 5 点标定（中心、左、右、上、下）；
- 密码模式：选 1、2、3、4 输入演示密码 `1234`，正确 `ACCESS GRANTED`、错误 `WRONG PASSWORD`（任务 5）。

## 与桌面端的关系

安卓端用 Java + OpenCV Android SDK 重新实现了精简版的
`GazeTracker`（Haar 找脸/眼睛、椭圆掩码找瞳孔、眼+头融合、5 点标定），
以及 `PasswordGate` 的 4 位密码逻辑，界面用 Android 原生控件 + 独立的 `GazeOverlayView` 在屏幕坐标上绘制九宫格。
桌面端的 `src/GazeTracker.cpp` 仍是 C++ 版；安卓端**没有**复用同一份 C++ 源码，
因此指导书里“与桌面端共用同一份 GazeTracker 源码”的额外加分项没有拿。
这样做是为了让工程能直接用 Gradle 构建、不引入 NDK/CMake 构建链；报告里可以如实写这条取舍。

## 构建环境

- JDK 17（例如 Temurin 17）
- Android SDK：platform `android-34`、build-tools `34.0.0`、platform-tools
- 本机 `ANDROID_HOME` 指向 Android SDK 根目录
- OpenCV 从 Maven Central 拉取 `org.opencv:opencv:4.9.0`（不需要手工下载 OpenCV Android SDK）

命令行构建（Windows）：

```bat
set JAVA_HOME=D:\android-tools\jdk\jdk-17.0.21.1+2
set ANDROID_HOME=D:\android-sdk
gradlew.bat assembleDebug
```

生成的 APK：

```
app\build\outputs\apk\debug\app-debug.apk
```

安装到手机（打开 USB 调试并连接）：

```bat
adb install -r app\build\outputs\apk\debug\app-debug.apk
```

也可以把 APK 复制到手机后点击安装（需要允许“安装未知来源应用”）。

## 使用说明（App 启动后也会先显示中文说明）

1. 启动 App，先看到“使用说明”，点击 **开始使用**，允许相机权限。
2. 把手机竖屏放在面前，让脸和眼睛清楚进入画面（建议光线充足、摘掉反光强烈的眼镜）。
   如果提示“正在自动匹配画面方向”，保持正对手机一两秒即可；App 会根据前置摄像头方向自动转正。
3. 点击底部 **开始标定**，依次注视黄色圆点：
   中心 → 左 → 右 → 上 → 下，每个点保持约 1.5 秒。
   （标定时头可以轻轻跟着圆点动；如果移动幅度太小会提示重标。）
4. 标定完成后，看九宫格中的数字约 0.9 秒即可选中；
   左上角会显示 `eyes=2 pupil=2` 之类的检测数量。
5. 点 **切换模式** 进入“密码输入”模式，依次选 `1、2、3、4`；
   正确显示 `ACCESS GRANTED`，错误显示 `WRONG PASSWORD`，点 **重输** 清空。
6. **取零位**：注视正前方中心，把当前视线重新设为零点；
   **说明**：再次打开中文使用说明。

> 演示密码固定为 `1234`，仅用于课程展示，不是安全实现。
> 视频仅在手机本地处理，不上传网络。

## 已知限制

- 这是课程演示版，5 点标定 + 中心/量程映射，不是高精度眼动仪；
- 不包含 Android 端的持久化标定文件，每次重新打开 App 需要重新点一次“开始标定”；
- 前置摄像头/竖屏固定；不同手机的前置摄像头角度、光照会影响准确度；
- 为了工程简单，没有实现 dlib 关键点或眨眼检测。
