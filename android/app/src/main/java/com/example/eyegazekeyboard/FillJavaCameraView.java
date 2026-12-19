package com.example.eyegazekeyboard;

import android.content.Context;
import android.util.AttributeSet;

import org.opencv.android.CameraBridgeViewBase;
import org.opencv.android.JavaCameraView;

/**
 * OpenCV 默认的 JavaCameraView 用 min(宽比, 高比) 缩放预览，所以 4:3 摄像头画面
 * 在 20:9 手机上会上下/左右留黑边。这里改成 max(...) 做“中心裁剪填满屏幕”，
 * 让摄像头画面真正占满全屏（多余部分被拍不到/裁掉，但九宫格在单独的 OverlayView 上，
 * 目标位置以屏幕坐标为准）。
 */
public class FillJavaCameraView extends JavaCameraView {
    public FillJavaCameraView(Context context, AttributeSet attrs) {
        super(context, attrs);
    }

    @Override
    protected void deliverAndDrawFrame(CameraBridgeViewBase.CvCameraViewFrame frame) {
        if (mFrameWidth > 0 && mFrameHeight > 0 && getWidth() > 0 && getHeight() > 0) {
            mScale = Math.max(getWidth() / (float) mFrameWidth,
                    getHeight() / (float) mFrameHeight);
        }
        super.deliverAndDrawFrame(frame);
    }
}
