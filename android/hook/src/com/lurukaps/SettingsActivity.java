package com.lurukaps;

import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.os.Bundle;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.CompoundButton;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;

public final class SettingsActivity extends Activity {
    private static final String ACTION_CONFIG = "com.lurukaps.ACTION_CONFIG";
    private static final String GAME_PACKAGE = "com.manjuu.promilia";
    private static final String PREFS = "lurukaps_panel";
    private static final String KEY_ANTI_BLUR = "anti_blur";
    private static final String KEY_DORM_HIDE = "dorm_hide";
    private static final String GAME_CONFIG =
            "/storage/emulated/0/Android/data/com.manjuu.promilia/files/lurukaps_panel.cfg";
    private SharedPreferences prefs;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        prefs = getSharedPreferences(PREFS, MODE_PRIVATE);

        ScrollView scroll = new ScrollView(this);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        int pad = dp(20);
        root.setPadding(pad, pad, pad, pad);
        root.setBackgroundColor(Color.rgb(244, 246, 250));
        scroll.addView(root, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        TextView title = new TextView(this);
        title.setText("蓝原hook");
        title.setTextSize(26);
        title.setTextColor(Color.rgb(25, 28, 35));
        root.addView(title);

        TextView sub = new TextView(this);
        sub.setText("《蓝色星原：旅谣》本地服务与显示控制面板");
        sub.setTextSize(13);
        sub.setTextColor(Color.rgb(100, 108, 120));
        sub.setPadding(0, dp(4), 0, dp(18));
        root.addView(sub);

        addSwitch(root, "反虚化", "相机层 9 的淡出值固定为 1.0，关闭镜头淡出",
                KEY_ANTI_BLUR, true);
        addSwitch(root, "宿舍衣物隐藏", "隐藏小玉、米砂、千代宿舍模型的服装部件，只保留身体和头部",
                KEY_DORM_HIDE, true);

        Button send = new Button(this);
        send.setText("发送到游戏");
        send.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                sendConfigToGame();
            }
        });
        LinearLayout.LayoutParams buttonParams = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        buttonParams.topMargin = dp(16);
        root.addView(send, buttonParams);

        TextView footer = new TextView(this);
        footer.setText("开关修改后自动发送到正在运行的游戏，并写入游戏配置文件；首次写入会请求 KernelSU 的 root 权限。");
        footer.setTextSize(12);
        footer.setTextColor(Color.rgb(110, 116, 128));
        footer.setPadding(0, dp(12), 0, 0);
        root.addView(footer);

        setContentView(scroll);
        sendConfigToGame();
    }

    private int dp(int value) {
        return (int) (value * getResources().getDisplayMetrics().density + 0.5f);
    }

    private void addSwitch(LinearLayout parent, String title, String summary,
                           final String key, boolean defaultValue) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setBackgroundColor(Color.WHITE);
        row.setPadding(dp(16), dp(14), dp(12), dp(14));

        LinearLayout text = new LinearLayout(this);
        text.setOrientation(LinearLayout.VERTICAL);
        text.setLayoutParams(new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        TextView label = new TextView(this);
        label.setText(title);
        label.setTextSize(17);
        label.setTextColor(Color.rgb(25, 28, 35));
        text.addView(label);

        TextView description = new TextView(this);
        description.setText(summary);
        description.setTextSize(12);
        description.setTextColor(Color.rgb(110, 116, 128));
        text.addView(description);

        Switch toggle = new Switch(this);
        toggle.setChecked(prefs.getBoolean(key, defaultValue));
        toggle.setOnCheckedChangeListener(new CompoundButton.OnCheckedChangeListener() {
            @Override
            public void onCheckedChanged(CompoundButton buttonView, boolean isChecked) {
                prefs.edit().putBoolean(key, isChecked).apply();
                boolean antiBlur = prefs.getBoolean(KEY_ANTI_BLUR, true);
                boolean dormHide = prefs.getBoolean(KEY_DORM_HIDE, true);
                writeConfigViaRoot(antiBlur, dormHide);
            }
        });

        row.addView(text);
        row.addView(toggle);

        LinearLayout.LayoutParams rowParams = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rowParams.bottomMargin = dp(12);
        parent.addView(row, rowParams);
    }

    private void sendConfigToGame() {
        Intent intent = new Intent(ACTION_CONFIG);
        intent.setPackage(GAME_PACKAGE);
        intent.putExtra(KEY_ANTI_BLUR, prefs.getBoolean(KEY_ANTI_BLUR, true));
        intent.putExtra(KEY_DORM_HIDE, prefs.getBoolean(KEY_DORM_HIDE, true));
        try {
            sendBroadcast(intent);
        } catch (Throwable ignored) {
        }
    }

    private void writeConfigViaRoot(final boolean antiBlur, final boolean dormHide) {
        new Thread(new Runnable() {
            @Override
            public void run() {
                final boolean ok = writeGameConfig(antiBlur, dormHide);
                sendConfigToGame();
                if (!ok) {
                    runOnUiThread(new Runnable() {
                        @Override
                        public void run() {
                            Toast.makeText(SettingsActivity.this,
                                    "写入游戏配置失败，请检查 KernelSU 的 root 授权",
                                    Toast.LENGTH_SHORT).show();
                        }
                    });
                }
            }
        }, "LurukaPS-panel-write").start();
    }

    private static boolean writeGameConfig(boolean antiBlur, boolean dormHide) {
        String cmd = "(echo anti_blur=" + (antiBlur ? "1" : "0") + "; echo dorm_hide="
                + (dormHide ? "1" : "0") + ") > " + GAME_CONFIG + "; chmod 644 " + GAME_CONFIG;
        String[] suPaths = {"/system/bin/su", "/debug_ramdisk/su", "/system/xbin/su", "su"};
        for (String su : suPaths) {
            try {
                Process p = new ProcessBuilder(su, "-c", cmd).redirectErrorStream(true).start();
                java.io.InputStream in = p.getInputStream();
                byte[] buf = new byte[256];
                while (in.read(buf) != -1) {
                }
                in.close();
                if (p.waitFor() == 0) return true;
            } catch (Throwable ignored) {
            }
        }
        return false;
    }
}
