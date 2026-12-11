package dev.rmx2111.bootswitch;

import android.app.Activity;
import android.os.Build;
import android.view.View;
import android.view.Window;

import androidx.core.view.WindowCompat;

import com.google.android.material.color.MaterialColors;

/**
 * 系统栏外观：让状态栏 / 导航栏透明并跟随主题深浅色切换图标颜色。
 *
 * <p>Material3 DayNight 主题本身不设置 {@code windowLightStatusBar}，
 * 若不处理，浅色模式下会出现「白底白字」。这里按当前主题的 {@code colorSurface} 亮度自动选择
 * 深色或浅色状态栏图标，同时把系统栏底色设为透明，露出 NestedScrollView 背后的 surface 色。
 */
final class SystemBars {

    private SystemBars() {}

    static void apply(Activity activity) {
        // 关闭系统自动添加的 fitsSystemWindows 行为，避免内容被推离状态栏
        WindowCompat.setDecorFitsSystemWindows(activity.getWindow(), true);
        Window window = activity.getWindow();
        View decor = window.getDecorView();

        // 系统栏底色 = 页面 surface 色，与内容区连成一片
        int surface = MaterialColors.getColor(decor, com.google.android.material.R.attr.colorSurface);
        window.setStatusBarColor(surface);
        window.setNavigationBarColor(surface);

        boolean darkSurface = MaterialColors.isColorLight(
                MaterialColors.getColor(decor, com.google.android.material.R.attr.colorSurface));

        int flags = decor.getSystemUiVisibility();
        if (Build.VERSION.SDK_INT >= 23) {
            if (darkSurface) {
                flags |= View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR;
            } else {
                flags &= ~View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR;
            }
        }
        if (Build.VERSION.SDK_INT >= 26) {
            if (darkSurface) {
                flags |= View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR;
            } else {
                flags &= ~View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR;
            }
        }
        decor.setSystemUiVisibility(flags);
    }
}