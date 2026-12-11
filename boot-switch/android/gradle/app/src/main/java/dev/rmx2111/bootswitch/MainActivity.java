package dev.rmx2111.bootswitch;

import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.LayoutInflater;
import android.view.View;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import androidx.appcompat.app.AppCompatActivity;
import androidx.core.content.ContextCompat;

import com.google.android.material.button.MaterialButton;
import com.google.android.material.card.MaterialCardView;
import com.google.android.material.color.MaterialColors;
import com.google.android.material.dialog.MaterialAlertDialogBuilder;

import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * 主界面：Material Design 3。
 *
 * <ul>
 *   <li>深/浅色跟随系统（Theme.Material3.DayNight），Android 12+ 动态取色；</li>
 *   <li>状态胶囊用 MD3 容器色角色（primary / tertiary / secondary / error container）；</li>
 *   <li>按钮分为 Filled / Tonal / Outlined 三个层级，全部为胶囊形状；</li>
 *   <li>确认与错误提示统一使用 MaterialAlertDialog。</li>
 * </ul>
 */
public class MainActivity extends AppCompatActivity {

    private final ExecutorService executor = Executors.newSingleThreadExecutor();
    private final Handler uiHandler = new Handler(Looper.getMainLooper());

    private MaterialCardView badgeCard;
    private ImageView badgeIcon;
    private TextView badgeTitle;
    private TextView badgeSub;
    private TextView logView;
    private ScrollView logScroll;

    private TextView rowBootDev;
    private TextView rowCurrentSha;
    private TextView rowLinuxImg;
    private TextView rowAndroidImg;
    private TextView rowSd;

    private MaterialButton btnSwitchLinux;
    private MaterialButton btnRefresh;
    private MaterialButton btnBackup;
    private MaterialButton btnFlashOnly;
    private MaterialButton btnRestoreAndroid;

    private volatile boolean busy = false;
    private String currentBootOs = "custom";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        SystemBars.apply(this);
        setContentView(R.layout.activity_main);

        badgeCard = findViewById(R.id.card_badge);
        badgeIcon = findViewById(R.id.badge_icon);
        badgeTitle = findViewById(R.id.bs_badge);
        badgeSub = findViewById(R.id.bs_badge_sub);
        logView = findViewById(R.id.log);
        logScroll = findViewById(R.id.log_scroll);

        LinearLayout rows = findViewById(R.id.rows);
        rowBootDev = addInfoRow(rows, R.string.label_boot_part);
        rowCurrentSha = addInfoRow(rows, R.string.label_current_sha);
        rowLinuxImg = addInfoRow(rows, R.string.label_linux_img);
        rowAndroidImg = addInfoRow(rows, R.string.label_android_img);
        rowSd = addInfoRow(rows, R.string.label_sd);

        btnSwitchLinux = findViewById(R.id.btn_switch_linux);
        btnRefresh = findViewById(R.id.btn_refresh);
        btnBackup = findViewById(R.id.btn_backup);
        btnFlashOnly = findViewById(R.id.btn_flash_only);
        btnRestoreAndroid = findViewById(R.id.btn_restore_android);

        btnSwitchLinux.setOnClickListener(v -> confirmAndRun(
                R.string.dlg_switch_title, R.string.dlg_switch_msg, "to-linux"));
        btnRefresh.setOnClickListener(v -> refreshStatus());
        btnBackup.setOnClickListener(v -> confirmAndRun(
                R.string.dlg_backup_title, R.string.dlg_backup_msg, "backup-android"));
        btnFlashOnly.setOnClickListener(v -> confirmAndRun(
                R.string.dlg_flash_only_title, R.string.dlg_flash_only_msg, "to-linux --no-reboot"));
        btnRestoreAndroid.setOnClickListener(v -> confirmAndRun(
                R.string.dlg_to_android_title, R.string.dlg_to_android_msg, "to-android --no-reboot"));

        logView.setText("");
        refreshStatus();
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        executor.shutdownNow();
    }

    // ---------------------------------------------------------------- UI

    private TextView addInfoRow(LinearLayout parent, int labelRes) {
        View row = LayoutInflater.from(this).inflate(R.layout.item_info_row, parent, false);
        TextView label = row.findViewById(R.id.label);
        TextView value = row.findViewById(R.id.value);
        label.setText(labelRes);
        parent.addView(row);
        return value;
    }

    private void setBusy(boolean isBusy) {
        busy = isBusy;
        for (MaterialButton b : new MaterialButton[]{
                btnSwitchLinux, btnRefresh, btnBackup, btnFlashOnly, btnRestoreAndroid}) {
            b.setEnabled(!isBusy);
        }
    }

    private void appendLog(String line) {
        uiHandler.post(() -> {
            if (logView.length() > 0) logView.append("\n");
            logView.append(line);
            logScroll.post(() -> logScroll.fullScroll(View.FOCUS_DOWN));
        });
    }

    // ---------------------------------------------------------------- 状态

    private void refreshStatus() {
        if (busy) return;
        setBusy(true);
        appendLog("$ boot-switch.sh status --kv");
        executor.execute(() -> {
            RootExec.Result r = RootExec.runScript("status --kv", null);
            Map<String, String> kv = RootExec.parseKeyValues(r.output);
            uiHandler.post(() -> {
                if (r.exitCode != 0 || kv.isEmpty()) {
                    setBadge(Badge.ERROR);
                    appendLog(getString(R.string.badge_error_hint));
                    if (!r.output.trim().isEmpty()) appendLog(r.output.trim());
                } else {
                    applyStatus(kv);
                }
                setBusy(false);
            });
        });
    }

    private void applyStatus(Map<String, String> kv) {
        currentBootOs = kv.getOrDefault("CURRENT_BOOT", "custom");
        String bootDev = kv.getOrDefault("BOOT_DEV", "?");
        String curSha = kv.getOrDefault("CURRENT_SHA256", "");
        String linSt = kv.getOrDefault("LINUX_IMG_STATUS", "missing");
        String andSt = kv.getOrDefault("ANDROID_IMG_STATUS", "missing");
        String sdHw = kv.getOrDefault("SD_HW", "absent");
        String sdFs = kv.getOrDefault("SD_ROOTFS", "unknown");

        rowBootDev.setText(bootDev + "  ·  " + getString(R.string.boot_bytes_short));
        rowCurrentSha.setText(RootExec.shortSha(curSha));
        setImageStatus(rowLinuxImg, linSt);
        setImageStatus(rowAndroidImg, andSt);

        boolean sdOk = "present".equals(sdHw) && !"missing".equals(sdFs);
        rowSd.setText((sdOk ? "✔ " : "✘ ")
                + getString("present".equals(sdHw) ? R.string.sd_present : R.string.sd_absent)
                + " · " + sdFs);
        rowSd.setTextColor(MaterialColors.getColor(rowSd,
                sdOk ? com.google.android.material.R.attr.colorTertiary
                        : com.google.android.material.R.attr.colorError));

        if ("android".equals(currentBootOs)) {
            setBadge(Badge.ANDROID);
        } else if ("linux".equals(currentBootOs)) {
            setBadge(Badge.LINUX);
        } else {
            setBadge(Badge.CUSTOM);
        }
        appendLog(getString(R.string.log_status_ok, currentBootOs, linSt, sdHw, sdFs));
    }

    private void setImageStatus(TextView v, String status) {
        boolean ok = "ok".equals(status);
        v.setText("ok".equals(status) ? getString(R.string.img_ok_short)
                : "missing".equals(status) ? getString(R.string.img_missing)
                : getString(R.string.img_invalid));
        v.setTextColor(MaterialColors.getColor(v,
                ok ? com.google.android.material.R.attr.colorTertiary
                        : com.google.android.material.R.attr.colorError));
    }

    /**
     * 状态胶囊的四种形态：容器色 + 文字色 + 图标 + 副标题。
     *
     * <p>文案刻意不写死具体发行版（Debian / Phosh）或 Root 管理器（Magisk）：
     * 本工具切换的是 32 MiB 的 boot 分区镜像，镜像里装什么都由镜像本身决定，
     * 换成 Alpine / postmarketOS / Ubuntu Touch 或别的 Root 方案时 UI 都不用改。
     */
    private enum Badge {
        ANDROID(R.string.badge_android, R.string.badge_sub_android, R.drawable.ic_android,
                com.google.android.material.R.attr.colorPrimaryContainer,
                com.google.android.material.R.attr.colorOnPrimaryContainer),
        LINUX(R.string.badge_linux, R.string.badge_sub_linux, R.drawable.ic_terminal,
                com.google.android.material.R.attr.colorTertiaryContainer,
                com.google.android.material.R.attr.colorOnTertiaryContainer),
        CUSTOM(R.string.badge_custom, R.string.badge_sub_custom, R.drawable.ic_warning,
                com.google.android.material.R.attr.colorSecondaryContainer,
                com.google.android.material.R.attr.colorOnSecondaryContainer),
        ERROR(R.string.badge_error, R.string.badge_sub_error, R.drawable.ic_error,
                com.google.android.material.R.attr.colorErrorContainer,
                com.google.android.material.R.attr.colorOnErrorContainer);

        final int titleRes;
        final int subRes;
        final int iconRes;
        final int containerAttr;
        final int onContainerAttr;

        Badge(int titleRes, int subRes, int iconRes, int containerAttr, int onContainerAttr) {
            this.titleRes = titleRes;
            this.subRes = subRes;
            this.iconRes = iconRes;
            this.containerAttr = containerAttr;
            this.onContainerAttr = onContainerAttr;
        }
    }

    private void setBadge(Badge b) {
        int container = MaterialColors.getColor(badgeCard, b.containerAttr);
        int onContainer = MaterialColors.getColor(badgeCard, b.onContainerAttr);
        badgeCard.setCardBackgroundColor(container);
        badgeTitle.setText(b.titleRes);
        badgeTitle.setTextColor(onContainer);
        badgeSub.setText(b.subRes);
        badgeSub.setTextColor(onContainer);
        badgeIcon.setImageDrawable(ContextCompat.getDrawable(this, b.iconRes));
        badgeIcon.setColorFilter(onContainer);
    }

    // ---------------------------------------------------------------- 操作

    private void confirmAndRun(int titleRes, int msgRes, String args) {
        new MaterialAlertDialogBuilder(this)
                .setTitle(titleRes)
                .setMessage(msgRes)
                .setNegativeButton(R.string.dlg_cancel, null)
                .setPositiveButton(R.string.dlg_confirm, (d, w) -> runAction(args))
                .show();
    }

    private void runAction(String args) {
        if (busy) return;
        setBusy(true);
        appendLog("\n$ boot-switch.sh " + args);
        executor.execute(() -> {
            RootExec.Result r = RootExec.runScript(args, this::appendLog);
            uiHandler.post(() -> {
                appendLog(getString(R.string.log_exit_code, r.exitCode));
                setBusy(false);
                if (r.exitCode == 0) {
                    if (args.contains("--no-reboot") || args.equals("backup-android")) {
                        refreshStatus();
                    }
                } else {
                    if (!r.output.trim().isEmpty()) appendLog(r.output.trim());
                    new MaterialAlertDialogBuilder(this)
                            .setTitle(R.string.dlg_fail_title)
                            .setMessage(getString(R.string.dlg_fail_msg, r.exitCode))
                            .setPositiveButton(R.string.dlg_ok, null)
                            .show();
                }
            });
        });
    }
}