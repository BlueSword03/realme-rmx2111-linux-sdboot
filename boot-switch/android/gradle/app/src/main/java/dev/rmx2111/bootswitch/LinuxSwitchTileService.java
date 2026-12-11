package dev.rmx2111.bootswitch;

import android.content.Intent;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;
import android.widget.Toast;

import com.google.android.material.color.MaterialColors;
import com.google.android.material.dialog.MaterialAlertDialogBuilder;

import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * 下拉快捷磁贴：一键切换到 boot 分区里的另一套系统。
 *
 * <p>磁贴状态通过 {@code status --kv} 的 {@code CURRENT_BOOT} / {@code LINUX_IMG_STATUS} 驱动；
 * 点击后在通知栏内用 MD3 对话框二次确认，确认后才真正刷写并重启。
 */
public class LinuxSwitchTileService extends TileService {
    private final ExecutorService executor = Executors.newSingleThreadExecutor();
    private final Handler uiHandler = new Handler(Looper.getMainLooper());
    private volatile boolean running = false;

    @Override
    public void onStartListening() {
        super.onStartListening();
        updateTileFromStatus();
    }

    @Override
    public void onClick() {
        super.onClick();
        if (running) return;
        unlockAndRun(this::showConfirmDialog);
    }

    private void updateTileFromStatus() {
        Tile tile = getQsTile();
        if (tile == null) return;
        executor.execute(() -> {
            RootExec.Result r = RootExec.runScript("status --kv", null);
            Map<String, String> kv = RootExec.parseKeyValues(r.output);
            uiHandler.post(() -> {
                Tile t = getQsTile();
                if (t == null) return;
                if (r.exitCode != 0 || kv.isEmpty()) {
                    applyTile(t, Tile.STATE_UNAVAILABLE, getString(R.string.tile_sub_need_root));
                } else {
                    String cur = kv.getOrDefault("CURRENT_BOOT", "unknown");
                    String lin = kv.getOrDefault("LINUX_IMG_STATUS", "missing");
                    if ("linux".equals(cur)) {
                        applyTile(t, Tile.STATE_ACTIVE, getString(R.string.tile_sub_deployed));
                    } else if ("ok".equals(lin)) {
                        applyTile(t, Tile.STATE_INACTIVE, getString(R.string.tile_sub_ready));
                    } else {
                        applyTile(t, Tile.STATE_INACTIVE, getString(R.string.tile_sub_not_ready));
                    }
                }
            });
        });
    }

    private void applyTile(Tile t, int state, String subtitle) {
        t.setState(state);
        if (Build.VERSION.SDK_INT >= 29) {
            t.setSubtitle(subtitle);
        }
        t.updateTile();
    }

    private void showConfirmDialog() {
        new MaterialAlertDialogBuilder(this, com.google.android.material.R.style.ThemeOverlay_Material3_MaterialAlertDialog)
                .setTitle(R.string.dlg_tile_title)
                .setMessage(R.string.dlg_tile_msg)
                .setNegativeButton(R.string.dlg_cancel, null)
                .setNeutralButton(R.string.dlg_open_app, (d, w) -> openMainActivity())
                .setPositiveButton(R.string.dlg_flash_reboot, (d, w) -> startFlashAndReboot())
                .show();
    }

    @SuppressWarnings("deprecation")
    private void openMainActivity() {
        Intent intent = new Intent(this, MainActivity.class);
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        startActivityAndCollapse(intent);
    }

    private void startFlashAndReboot() {
        if (running) return;
        running = true;
        Tile t = getQsTile();
        if (t != null) {
            applyTile(t, Tile.STATE_ACTIVE, getString(R.string.tile_sub_flashing));
        }
        Toast.makeText(this, R.string.tile_toast_flashing, Toast.LENGTH_LONG).show();

        executor.execute(() -> {
            RootExec.Result r = RootExec.runScript("to-linux", null);
            uiHandler.post(() -> {
                running = false;
                if (r.exitCode != 0) {
                    Toast.makeText(this,
                            getString(R.string.tile_toast_failed, lastLine(r.output)),
                            Toast.LENGTH_LONG).show();
                    updateTileFromStatus();
                } else {
                    Tile t2 = getQsTile();
                    if (t2 != null) {
                        applyTile(t2, Tile.STATE_ACTIVE, getString(R.string.tile_sub_rebooting));
                    }
                }
            });
        });
    }

    private String lastLine(String text) {
        if (text == null || text.isEmpty()) return "unknown error";
        String[] lines = text.trim().split("\n");
        return lines[lines.length - 1];
    }

    @Override
    public void onDestroy() {
        super.onDestroy();
        executor.shutdownNow();
    }
}