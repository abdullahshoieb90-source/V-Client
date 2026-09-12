package org.vclient.launcher.core.mods.inbuilt.overlay;

import org.vclient.launcher.R;
import org.vclient.launcher.core.mods.inbuilt.model.ModIds;

public class ModIconHelper {
    public static int getModIcon(String modId) {
        return switch (modId) {
            case ModIds.QUICK_DROP -> R.drawable.ic_quick_drop;
            case ModIds.CAMERA_PERSPECTIVE -> R.drawable.ic_camera;
            case ModIds.TOGGLE_HUD -> R.drawable.ic_toggle_hud_normal;
            case ModIds.ZOOM -> R.drawable.ic_zoom_normal;
            case ModIds.FPS_DISPLAY -> R.drawable.ic_fps;
            case ModIds.CPS_DISPLAY -> R.drawable.ic_cps;
            case ModIds.HOTBAR_SLOT -> R.drawable.ic_hotbar_slot;
            default -> R.drawable.ic_settings;
        };
    }
}
