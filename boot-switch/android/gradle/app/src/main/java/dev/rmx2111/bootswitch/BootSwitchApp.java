package dev.rmx2111.bootswitch;

import android.app.Application;

import com.google.android.material.color.DynamicColors;

/**
 * 应用入口：在 Android 12+ 上启用 Material You 动态取色（从系统壁纸派生整套 MD3 色板）。
 *
 * <p>{@link DynamicColors#applyToActivitiesIfAvailable} 在 API 34+（系统支持动态色）时把
 * {@code ThemeOverlay.Material3.DynamicColors.DayNight} 叠加到每个 Activity 的主题上；在更低版本或
 * 系统未启用动态色时安全地什么都不做，回退到 {@code Theme.BootSwitch} 里定义的品牌色。
 */
public final class BootSwitchApp extends Application {

    @Override
    public void onCreate() {
        super.onCreate();
        DynamicColors.applyToActivitiesIfAvailable(this);
    }
}