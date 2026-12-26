package com.oplus.splitscreen;

import android.content.Context;
import android.content.Intent;
import android.graphics.Rect;
import android.os.Bundle;
import java.util.Collections;
import java.util.List;

/**
 * Stub implementation for ColorOS/OxygenOS split-screen APIs used by system apps
 * such as com.coloros.ocrscanner (EmptyBridgeActivity). On AOSP there is no
 * OplusSplitScreenManager backend service, so queries safely report non-split state.
 */
public class OplusSplitScreenManager {

    public static final int STATE_INVALID = 1000;
    public static final int STATE_SUPPORT = 1001;
    public static final int STATE_SNAPSHOT = 1002;
    public static final int STATE_SINGLE_HAND = 1003;
    public static final int STATE_BLACK_LIST = 1004;
    public static final int STATE_CHILDREN_MODE = 1005;
    public static final int STATE_APP_NOT_SUPPORT = 1006;
    public static final int STATE_FORCE_FULLSCREEN = 1007;
    public static final int STATE_FORBID_SPECIAL_APP = 1008;

    private static volatile OplusSplitScreenManager sInstance;

    private OplusSplitScreenManager() {}

    public static OplusSplitScreenManager getInstance() {
        if (sInstance == null) {
            synchronized (OplusSplitScreenManager.class) {
                if (sInstance == null) {
                    sInstance = new OplusSplitScreenManager();
                }
            }
        }
        return sInstance;
    }

    public boolean isInSplitScreenMode() {
        return false;
    }

    public int getSplitScreenState(Intent intent) {
        return STATE_INVALID;
    }

    public int getTopAppSplitScreenState() {
        return STATE_INVALID;
    }

    public boolean dismissSplitScreenMode(int type) {
        return false;
    }

    public Bundle getSplitScreenStatus(String event) {
        return null;
    }

    public Rect getMinimizedBounds(int dockedSide) {
        return new Rect();
    }

    public boolean splitScreenForTopApp(int type) {
        return false;
    }

    public boolean splitScreenForRecentTasks(int taskId) {
        return false;
    }

    public boolean splitScreenForApplication(Context context, Intent intent, int position) {
        return false;
    }

    public boolean hasLargeScreenFeature() {
        return false;
    }

    public boolean hasColorSplitFeature() {
        return false;
    }

    public boolean hasFolderFeature() {
        return false;
    }

    public boolean isFolderInnerScreen() {
        return false;
    }

    public boolean isFoldDevice() {
        return false;
    }

    public boolean isTabletDevice() {
        return false;
    }

    public List<String> getRecentUsedApp(
            int maxNum, long period, boolean supportSplitScreen, List<String> exclude) {
        return Collections.emptyList();
    }
}
