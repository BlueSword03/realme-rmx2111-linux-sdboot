package dev.rmx2111.bootswitch;

import android.app.AlertDialog;
import android.content.Intent;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;
import android.widget.Toast;

import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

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
                    t.setState(Tile.STATE_INACTIVE);
                    setTileSubtitle(t, "需要 Root/部署");
                } else {
                    String cur = kv.getOrDefault("CURRENT_BOOT", "unknown");
                    String lin = kv.getOrDefault("LINUX_IMG_STATUS", "missing");
                    if ("linux".equals(cur)) {
                        t.setState(Tile.STATE_ACTIVE);
                        setTileSubtitle(t, "已刷入待重启");
                    } else if ("ok".equals(lin)) {
                        t.setState(Tile.STATE_INACTIVE);
                        setTileSubtitle(t, "Debian Phosh");
                    } else {
                        t.setState(Tile.STATE_INACTIVE);
                        setTileSubtitle(t, "镜像未就绪");
                    }
                }
                t.updateTile();
            });
        });
    }

    private void setTileSubtitle(Tile t, String sub) {
        if (Build.VERSION.SDK_INT >= 29) {
            t.setSubtitle(sub);
        }
    }

    private void showConfirmDialog() {
        AlertDialog dialog = new AlertDialog.Builder(
                this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
                .setTitle("切换到 Debian Linux")
                .setMessage("将校验并写入 32 MiB Linux Boot 镜像，回读 SHA256 验证通过后自动重启进入 Phosh 桌面。")
                .setNegativeButton("取消", null)
                .setNeutralButton("打开主界面", (d, w) -> openMainActivity())
                .setPositiveButton("刷入并重启", (d, w) -> startFlashAndReboot())
                .create();
        showDialog(dialog);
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
            t.setState(Tile.STATE_ACTIVE);
            setTileSubtitle(t, "校验刷写中...");
            t.updateTile();
        }
        Toast.makeText(this, "正在校验并刷入 Linux Boot，请勿断电...", Toast.LENGTH_LONG).show();

        executor.execute(() -> {
            RootExec.Result r = RootExec.runScript("to-linux", null);
            uiHandler.post(() -> {
                running = false;
                if (r.exitCode != 0) {
                    Toast.makeText(this, "切换失败（未重启）：" + lastLine(r.output), Toast.LENGTH_LONG).show();
                    updateTileFromStatus();
                } else {
                    Tile t2 = getQsTile();
                    if (t2 != null) {
                        setTileSubtitle(t2, "正在重启...");
                        t2.updateTile();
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
