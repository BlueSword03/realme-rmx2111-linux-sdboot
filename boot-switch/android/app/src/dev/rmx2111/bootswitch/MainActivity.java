package dev.rmx2111.bootswitch;

import android.app.Activity;
import android.app.AlertDialog;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public class MainActivity extends Activity {
    private static final int BG_DARK = 0xFF0D1117;
    private static final int CARD_BG = 0xFF161B22;
    private static final int BORDER_CLR = 0xFF30363D;
    private static final int TEXT_MAIN = 0xFFE6EDF3;
    private static final int TEXT_SUB = 0xFF8B949E;
    private static final int GREEN = 0xFF238636;
    private static final int BLUE = 0xFF1F6FEB;
    private static final int ORANGE = 0xFFD29922;
    private static final int RED = 0xFFDA3633;
    private static final int BTN_MUTED = 0xFF21262D;

    private final ExecutorService executor = Executors.newSingleThreadExecutor();
    private final Handler uiHandler = new Handler(Looper.getMainLooper());

    private TextView badgeView;
    private TextView infoBootDev;
    private TextView infoCurrentSha;
    private TextView infoLinuxImg;
    private TextView infoAndroidImg;
    private TextView infoSdCard;
    private TextView logView;
    private ScrollView logScroll;

    private Button btnSwitchLinux;
    private Button btnFlashOnly;
    private Button btnRestoreAndroid;
    private Button btnRefresh;
    private Button btnBackup;

    private volatile boolean busy = false;
    private String currentBootOs = "unknown";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(buildUi());
        refreshStatus();
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        executor.shutdownNow();
    }

    private int dp(int v) {
        return Math.round(TypedValue.applyDimension(
                TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()));
    }

    private GradientDrawable roundBg(int fillColor, int strokeColor, int radiusDp) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(fillColor);
        gd.setCornerRadius(dp(radiusDp));
        if (strokeColor != 0) {
            gd.setStroke(dp(1), strokeColor);
        }
        return gd;
    }

    private View buildUi() {
        ScrollView rootScroll = new ScrollView(this);
        rootScroll.setFillViewport(true);
        rootScroll.setBackgroundColor(BG_DARK);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(18), dp(20), dp(18), dp(24));
        rootScroll.addView(root, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        // Header
        TextView title = new TextView(this);
        title.setText("RMX2111 双系统切换");
        title.setTextColor(TEXT_MAIN);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 24);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        root.addView(title);

        TextView subtitle = new TextView(this);
        subtitle.setText("Android 13 (KVM)  <->  Debian 12 (Phosh SD-Boot)");
        subtitle.setTextColor(TEXT_SUB);
        subtitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        LinearLayout.LayoutParams subLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        subLp.topMargin = dp(4);
        subLp.bottomMargin = dp(14);
        root.addView(subtitle, subLp);

        // Status badge
        badgeView = new TextView(this);
        badgeView.setText("正在通过 Root 读取 boot 分区状态...");
        badgeView.setTextColor(Color.WHITE);
        badgeView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        badgeView.setTypeface(Typeface.DEFAULT_BOLD);
        badgeView.setGravity(Gravity.CENTER);
        badgeView.setPadding(dp(12), dp(10), dp(12), dp(10));
        badgeView.setBackground(roundBg(BTN_MUTED, BORDER_CLR, 10));
        LinearLayout.LayoutParams badgeLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        badgeLp.bottomMargin = dp(14);
        root.addView(badgeView, badgeLp);

        // Info card
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(14), dp(12), dp(14), dp(12));
        card.setBackground(roundBg(CARD_BG, BORDER_CLR, 12));
        LinearLayout.LayoutParams cardLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        cardLp.bottomMargin = dp(16);
        root.addView(card, cardLp);

        infoBootDev = addInfoRow(card, "Boot 分区", "检查中...");
        infoCurrentSha = addInfoRow(card, "当前 Boot SHA256", "检查中...");
        infoLinuxImg = addInfoRow(card, "Linux 内核镜像", "检查中...");
        infoAndroidImg = addInfoRow(card, "Android 备份镜像", "检查中...");
        infoSdCard = addInfoRow(card, "SD 卡与 rootfs", "检查中...");

        // Primary Switch Button
        btnSwitchLinux = makeButton("重启切换到 Debian Linux (Phosh)", GREEN, 56, 16);
        btnSwitchLinux.setOnClickListener(v -> confirmAndRun(
                "切换到 Debian Linux",
                "即将校验并写入 32 MiB Linux Boot 镜像到 boot 分区，回读 SHA256 校验通过后自动重启进入 Debian Phosh。\n\n确定继续吗？",
                "to-linux"));
        LinearLayout.LayoutParams primaryLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        primaryLp.bottomMargin = dp(10);
        root.addView(btnSwitchLinux, primaryLp);

        // Secondary action row 1: Refresh + Backup
        LinearLayout row1 = new LinearLayout(this);
        row1.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams rowLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rowLp.bottomMargin = dp(10);
        root.addView(row1, rowLp);

        btnRefresh = makeButton("刷新并校验", BLUE, 46, 14);
        btnRefresh.setOnClickListener(v -> refreshStatus());
        LinearLayout.LayoutParams halfLeft = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        halfLeft.rightMargin = dp(6);
        row1.addView(btnRefresh, halfLeft);

        btnBackup = makeButton("备份当前 Android Boot", BTN_MUTED, 46, 14);
        btnBackup.setOnClickListener(v -> confirmAndRun(
                "备份当前 Android Boot",
                "将当前手机 boot 分区完整导出到 /data/local/boot-switch/boot_android.img 并更新 SHA256SUMS。\n（适合更新 Magisk 后同步备份）",
                "backup-android"));
        LinearLayout.LayoutParams halfRight = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        halfRight.leftMargin = dp(6);
        row1.addView(btnBackup, halfRight);

        // Secondary action row 2: Flash without reboot + Restore Android
        LinearLayout row2 = new LinearLayout(this);
        row2.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams row2Lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        row2Lp.bottomMargin = dp(14);
        root.addView(row2, row2Lp);

        btnFlashOnly = makeButton("仅刷写 Linux（不重启）", BTN_MUTED, 44, 13);
        btnFlashOnly.setOnClickListener(v -> confirmAndRun(
                "仅刷写 Linux Boot（不重启）",
                "写入 Linux Boot 并回读校验，但不自动重启，留待你手动重启或测试回滚。",
                "to-linux --no-reboot"));
        row2.addView(btnFlashOnly, halfLeft);

        btnRestoreAndroid = makeButton("写回 Android Boot", BTN_MUTED, 44, 13);
        btnRestoreAndroid.setOnClickListener(v -> confirmAndRun(
                "写回 Android Boot（不重启）",
                "将备份的 boot_android.img 写回 boot 分区并回读校验，不自动重启。",
                "to-android --no-reboot"));
        row2.addView(btnRestoreAndroid, halfRight);

        // Log console header
        TextView logLabel = new TextView(this);
        logLabel.setText("执行日志");
        logLabel.setTextColor(TEXT_SUB);
        logLabel.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        LinearLayout.LayoutParams llp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        llp.bottomMargin = dp(6);
        root.addView(logLabel, llp);

        logScroll = new ScrollView(this);
        logScroll.setBackground(roundBg(0xFF090C10, BORDER_CLR, 10));
        logScroll.setPadding(dp(10), dp(10), dp(10), dp(10));
        LinearLayout.LayoutParams scrollLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(220));
        root.addView(logScroll, scrollLp);

        logView = new TextView(this);
        logView.setTextColor(0xFF9ECBFF);
        logView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        logView.setTypeface(Typeface.MONOSPACE);
        logView.setText("等待状态检查...\n");
        logScroll.addView(logView, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        return rootScroll;
    }

    private TextView addInfoRow(LinearLayout parent, String label, String initial) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setPadding(0, dp(5), 0, dp(5));

        TextView k = new TextView(this);
        k.setText(label);
        k.setTextColor(TEXT_SUB);
        k.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        LinearLayout.LayoutParams klp = new LinearLayout.LayoutParams(
                dp(128), ViewGroup.LayoutParams.WRAP_CONTENT);
        row.addView(k, klp);

        TextView v = new TextView(this);
        v.setText(initial);
        v.setTextColor(TEXT_MAIN);
        v.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        v.setTypeface(Typeface.MONOSPACE);
        LinearLayout.LayoutParams vlp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        row.addView(v, vlp);

        parent.addView(row);
        return v;
    }

    private Button makeButton(String text, int bgColor, int minHeightDp, int textSp) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setTextColor(Color.WHITE);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, textSp);
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setMinHeight(dp(minHeightDp));
        b.setPadding(dp(12), dp(8), dp(12), dp(8));
        b.setBackground(roundBg(bgColor, BORDER_CLR, 10));
        return b;
    }

    private void setBusy(boolean isBusy) {
        busy = isBusy;
        uiHandler.post(() -> {
            btnSwitchLinux.setEnabled(!isBusy);
            btnRefresh.setEnabled(!isBusy);
            btnBackup.setEnabled(!isBusy);
            btnFlashOnly.setEnabled(!isBusy);
            btnRestoreAndroid.setEnabled(!isBusy);
            float alpha = isBusy ? 0.55f : 1.0f;
            btnSwitchLinux.setAlpha(alpha);
            btnRefresh.setAlpha(alpha);
            btnBackup.setAlpha(alpha);
            btnFlashOnly.setAlpha(alpha);
            btnRestoreAndroid.setAlpha(alpha);
        });
    }

    private void appendLog(String line) {
        uiHandler.post(() -> {
            logView.append(line + "\n");
            logScroll.post(() -> logScroll.fullScroll(View.FOCUS_DOWN));
        });
    }

    private void refreshStatus() {
        if (busy) return;
        setBusy(true);
        appendLog("$ boot-switch.sh status --kv");
        executor.execute(() -> {
            RootExec.Result r = RootExec.runScript("status --kv", null);
            Map<String, String> kv = RootExec.parseKeyValues(r.output);
            uiHandler.post(() -> {
                if (r.exitCode != 0 || kv.isEmpty()) {
                    badgeView.setText("Root / 脚本检查失败（请确认 Magisk 授权与部署）");
                    badgeView.setBackground(roundBg(RED, BORDER_CLR, 10));
                    appendLog(r.output);
                } else {
                    currentBootOs = kv.getOrDefault("CURRENT_BOOT", "custom");
                    String bootDev = kv.getOrDefault("BOOT_DEV", "?");
                    String curSha = kv.getOrDefault("CURRENT_SHA256", "");
                    String linSt = kv.getOrDefault("LINUX_IMG_STATUS", "missing");
                    String andSt = kv.getOrDefault("ANDROID_IMG_STATUS", "missing");
                    String sdHw = kv.getOrDefault("SD_HW", "absent");
                    String sdFs = kv.getOrDefault("SD_ROOTFS", "unknown");

                    infoBootDev.setText(bootDev + " (32 MiB)");
                    infoCurrentSha.setText(RootExec.shortSha(curSha));
                    infoLinuxImg.setText(formatImgStatus(linSt));
                    infoLinuxImg.setTextColor("ok".equals(linSt) ? 0xFF3FB950 : 0xFFF85149);
                    infoAndroidImg.setText(formatImgStatus(andSt));
                    infoAndroidImg.setTextColor("ok".equals(andSt) ? 0xFF3FB950 : 0xFFD29922);
                    infoSdCard.setText("卡:" + sdHw + " / rootfs:" + sdFs);
                    infoSdCard.setTextColor("present".equals(sdHw) && !"missing".equals(sdFs)
                            ? 0xFF3FB950 : 0xFFF85149);

                    if ("android".equals(currentBootOs)) {
                        badgeView.setText("当前 Boot 分区: Android 13（就绪，可切换至 Linux）");
                        badgeView.setBackground(roundBg(BLUE, BORDER_CLR, 10));
                    } else if ("linux".equals(currentBootOs)) {
                        badgeView.setText("当前 Boot 分区已写入 Debian Linux（重启即进 Linux）");
                        badgeView.setBackground(roundBg(GREEN, BORDER_CLR, 10));
                    } else {
                        badgeView.setText("当前 Boot 分区: 自定义 / 已更新内核（建议先备份）");
                        badgeView.setBackground(roundBg(ORANGE, BORDER_CLR, 10));
                    }
                    appendLog("[ok] current_boot=" + currentBootOs + " linux_img=" + linSt + " sd=" + sdHw + "/" + sdFs);
                }
                setBusy(false);
            });
        });
    }

    private String formatImgStatus(String st) {
        if ("ok".equals(st)) return "SHA256 校验通过";
        if ("missing".equals(st)) return "未部署 (missing)";
        return "校验异常 (" + st + ")";
    }

    private void confirmAndRun(String title, String message, String args) {
        if (busy) return;
        new AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
                .setTitle(title)
                .setMessage(message)
                .setNegativeButton("取消", null)
                .setPositiveButton("确定执行", (d, w) -> runAction(args))
                .show();
    }

    private void runAction(String args) {
        if (busy) return;
        setBusy(true);
        appendLog("\n$ boot-switch.sh " + args);
        executor.execute(() -> {
            RootExec.Result r = RootExec.runScript(args, this::appendLog);
            uiHandler.post(() -> {
                appendLog("==> exitCode=" + r.exitCode);
                setBusy(false);
                if (r.exitCode == 0 && (args.contains("--no-reboot") || args.equals("backup-android"))) {
                    refreshStatus();
                } else if (r.exitCode != 0) {
                    new AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
                            .setTitle("操作失败（未重启）")
                            .setMessage("退出码: " + r.exitCode + "\n请查看下方执行日志。")
                            .setPositiveButton("知道了", null)
                            .show();
                }
            });
        });
    }
}
