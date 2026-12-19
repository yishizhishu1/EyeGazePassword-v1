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
    private int frameRotation = 0;   // 应用层把画面顺时针旋转的度数（0/90/180/270）
    private int cacheOutW = -1, cacheOutH = -1;

    public FillJavaCameraView(Context context, AttributeSet attrs) {
        super(context, attrs);
    }

    public void setFrameRotation(int rotation) {
        frameRotation = ((rotation % 360) + 360) % 360;
    }

    @Override
    protected void deliverAndDrawFrame(CameraBridgeViewBase.CvCameraViewFrame frame) {
        if (mFrameWidth > 0 && mFrameHeight > 0 && getWidth() > 0 && getHeight() > 0) {
            // 旋转 90/270 后，显示帧的宽高与摄像头预览尺寸互换
            int outW = (frameRotation == 90 || frameRotation == 270) ? mFrameHeight : mFrameWidth;
            int outH = (frameRotation == 90 || frameRotation == 270) ? mFrameWidth : mFrameHeight;

            // OpenCV 默认按 mFrameWidth x mFrameHeight 分配缓存 Bitmap；
            // 我们返回的是旋转后的 Mat，需让缓存 Bitmap 的宽高也匹配，否则 Utils.matToBitmap 会断言失败。
            if (outW != cacheOutW || outH != cacheOutH) {
                int oldW = mFrameWidth, oldH = mFrameHeight;
                mFrameWidth = outW;
                mFrameHeight = outH;
                AllocateCache();
                mFrameWidth = oldW;
                mFrameHeight = oldH;
                cacheOutW = outW;
                cacheOutH = outH;
            }
            mScale = Math.max(getWidth() / (float) outW, getHeight() / (float) outH);
        }
        super.deliverAndDrawFrame(frame);
    }
}
