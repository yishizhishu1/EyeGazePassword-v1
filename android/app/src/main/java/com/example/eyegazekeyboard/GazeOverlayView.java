package com.example.eyegazekeyboard;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.util.AttributeSet;
import android.view.View;

/**
 * 全屏覆盖层：九宫格、驻留进度、5 点标定目标、视线十字都用 Android Canvas
 * 直接画在屏幕坐标上，和摄像头画面是否裁剪/缩放无关。
 *
 * 这样九宫格占据的是真个屏幕，而不是摄像头帧里的一小块，避免“未占满屏幕导致视线错位”。
 */
public class GazeOverlayView extends View {
    private volatile boolean calibrating = false;
    private volatile int calibR = -1, calibC = -1;
    private volatile boolean hot = false;
    private volatile int hotR = -1, hotC = -1;
    private volatile float progress = 0f;
    private volatile float gazeX = 0f, gazeY = 0f;
    private volatile boolean hasCalib = false;

    private final Paint fillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint borderPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint targetPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint barPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint crossPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final float density;

    public GazeOverlayView(Context context, AttributeSet attrs) {
        super(context, attrs);
        density = getResources().getDisplayMetrics().density;
        setWillNotDraw(false);
        setClickable(false);
        setFocusable(false);
        borderPaint.setStyle(Paint.Style.STROKE);
        textPaint.setTextAlign(Paint.Align.CENTER);
        targetPaint.setStyle(Paint.Style.FILL);
        barPaint.setStyle(Paint.Style.FILL);
        crossPaint.setStyle(Paint.Style.STROKE);
        crossPaint.setStrokeWidth(Math.max(2f, 2f * density));
    }

    public void setState(boolean calibrating, int calibR, int calibC,
                         boolean hot, int hotR, int hotC, float progress,
                         float gazeX, float gazeY, boolean hasCalib) {
        this.calibrating = calibrating;
        this.calibR = calibR;
        this.calibC = calibC;
        this.hot = hot;
        this.hotR = hotR;
        this.hotC = hotC;
        this.progress = progress;
        this.gazeX = gazeX;
        this.gazeY = gazeY;
        this.hasCalib = hasCalib;
        postInvalidate();
    }

    @Override
    protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        int w = getWidth();
        int h = getHeight();
        if (w <= 0 || h <= 0) return;

        // 九宫格尽量占满屏幕：左右各留 4%，上留 10%，下留 20%（底部按钮区）
        float left = w * 0.04f;
        float right = w * 0.96f;
        float top = h * 0.10f;
        float bottom = h * 0.80f;
        float cw = (right - left) / 3f;
        float ch = (bottom - top) / 3f;
        float stroke = Math.max(2f, 2f * density);

        float progress = Math.max(0f, Math.min(1f, this.progress));
        for (int r = 0; r < 3; r++) {
            for (int c = 0; c < 3; c++) {
                RectF cell = new RectF(left + c * cw, top + r * ch,
                        left + (c + 1) * cw, top + (r + 1) * ch);
                boolean isHot = hot && r == hotR && c == hotC;

                fillPaint.setColor(isHot ? Color.argb(120, 0, 150, 0)
                        : Color.argb(60, 30, 30, 30));
                canvas.drawRect(cell, fillPaint);

                borderPaint.setColor(isHot ? Color.rgb(0, 230, 0)
                        : Color.argb(190, 140, 140, 140));
                borderPaint.setStrokeWidth(stroke);
                canvas.drawRect(cell, borderPaint);

                String label = String.valueOf(r * 3 + c + 1);
                textPaint.setTextSize(Math.min(cw, ch) * 0.55f);
                textPaint.setColor(isHot ? Color.rgb(0, 255, 0) : Color.rgb(240, 240, 240));
                Paint.FontMetrics fm = textPaint.getFontMetrics();
                float baseline = cell.centerY() - (fm.ascent + fm.descent) / 2f;
                canvas.drawText(label, cell.centerX(), baseline, textPaint);

                if (isHot) {
                    float barH = Math.max(4f, ch * 0.06f);
                    barPaint.setColor(Color.rgb(0, 255, 255));
                    canvas.drawRect(cell.left + 2 * density, cell.top + 2 * density,
                            cell.left + 2 * density + (cell.width() - 4 * density) * progress,
                            cell.top + 2 * density + barH, barPaint);
                }
            }
        }

        // 标定目标点
        boolean cal = calibrating;
        int cr = calibR, cc = calibC;
        if (cal && cr >= 0 && cr < 3 && cc >= 0 && cc < 3) {
            RectF cell = new RectF(left + cc * cw, top + cr * ch,
                    left + (cc + 1) * cw, top + (cr + 1) * ch);
            borderPaint.setColor(Color.rgb(255, 235, 0));
            borderPaint.setStrokeWidth(Math.max(4f, 4f * density));
            canvas.drawRect(cell, borderPaint);

            float rad = Math.min(cw, ch) * 0.16f;
            targetPaint.setColor(Color.rgb(255, 235, 0));
            canvas.drawCircle(cell.centerX(), cell.centerY(), rad, targetPaint);
            targetPaint.setColor(Color.rgb(255, 255, 255));
            canvas.drawCircle(cell.centerX(), cell.centerY(), rad * 0.35f, targetPaint);
            borderPaint.setColor(Color.rgb(255, 220, 0));
            borderPaint.setStrokeWidth(Math.max(2f, 2f * density));
            canvas.drawCircle(cell.centerX(), cell.centerY(), rad + 6 * density, borderPaint);
        }

        // 视线十字（标定完成且不在标定中）
        if (hasCalib && !cal) {
            float cx = (left + right) / 2f;
            float cy = (top + bottom) / 2f;
            float px = cx + gazeX * (right - left) / 2f * 0.9f;
            float py = cy + gazeY * (bottom - top) / 2f * 0.9f;
            px = Math.max(left, Math.min(right, px));
            py = Math.max(top, Math.min(bottom, py));
            crossPaint.setColor(Color.rgb(0, 255, 0));
            canvas.drawLine(cx, cy, px, py, crossPaint);
            canvas.drawCircle(px, py, 5 * density, crossPaint);
        }
    }
}
