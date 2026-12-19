package com.example.eyegazekeyboard;

/** 4 位演示密码缓冲与校验（与桌面端 PasswordGate 行为一致）。 */
public class PasswordGate {
    public static final int LEN = 4;
    public static final String DEMO_PASSWORD = "1234";

    private final StringBuilder entered = new StringBuilder();
    private int state = 0;   // 0=输入中, 1=正确, 2=错误

    public String entered() { return entered.toString(); }
    public int state() { return state; }
    public boolean isFull() { return entered.length() >= LEN; }

    public void inputDigit(char digit) {
        if (entered.length() >= LEN) return;
        entered.append(digit);
        if (entered.length() == LEN) {
            state = entered.toString().equals(DEMO_PASSWORD) ? 1 : 2;
        }
    }

    public void clear() {
        entered.setLength(0);
        state = 0;
    }
}
