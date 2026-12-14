package com.quarty.housamoembedtrans.storage.config;

import com.quarty.housamoembedtrans.scene.sync.SceneSyncSettings;

import org.json.JSONObject;

/**
 * Pure user-setting rules shared by the app store and the game startup snapshot.
 * Keep this class independent of ConfigStore: the game uses these rules without
 * loading app-only file management and dictionary validation.
 */
public final class StartupSettings {
    private StartupSettings() {}

    public static void normalizeStoryControlSettings(JSONObject settings) throws Exception {
        if (!settings.has("ShowStoryAutoButton")) settings.put("ShowStoryAutoButton", true);
        requireBoolean(settings, "ShowStoryAutoButton", "UserSettings");
        if (!settings.has("ShowStoryTextModeButton")) settings.put("ShowStoryTextModeButton", true);
        requireBoolean(settings, "ShowStoryTextModeButton", "UserSettings");
        integerSetting(settings, "StoryAutoSpeedPercent", 50, 0, 100, "UserSettings");

        if (!settings.has("StoryLayout")) settings.put("StoryLayout", new JSONObject());
        JSONObject layout = settings.getJSONObject("StoryLayout");
        String path = "UserSettings.StoryLayout";
        for (String key : new String[] {"AdjustWindowHeight", "AutoAdjustHeight",
                "AllowLetterSpacingReduction", "AllowLineSpacingReduction"}) {
            if (!layout.has(key)) layout.put(key, true);
            requireBoolean(layout, key, path);
        }
        integerSetting(layout, "MinFontSizePercent", 80, 60, 100, path);
        integerSetting(layout, "MaxExtraLines", 2, 1, 3, path);
        integerSetting(layout, "FixedExtraLines", 1, 1, 3, path);
    }

    private static void integerSetting(JSONObject target, String key, int defaultValue,
            int min, int max, String path) throws Exception {
        if (!target.has(key)) target.put(key, defaultValue);
        Object raw = target.get(key);
        if (raw instanceof Number) {
            double value = ((Number) raw).doubleValue();
            if (value >= min && value <= max && value == Math.rint(value)) return;
        }
        throw new IllegalArgumentException(path + "." + key + " must be an integer from " + min + " to " + max);
    }

    public static boolean isRubyTranslationEnabled(JSONObject userSettings) throws Exception {
        if (userSettings.has("EnableRubyTranslation")
            && !(userSettings.get("EnableRubyTranslation") instanceof Boolean)) {
            throw new IllegalArgumentException(
                "UserSettings.EnableRubyTranslation must be a boolean"
            );
        }
        return userSettings.optBoolean("EnableRubyTranslation", false);
    }

    /** Merges the old PageRec task switch into parse-only mode exactly once. */
    public static void migratePageRecSettings(JSONObject config) throws Exception {
        JSONObject userSettings = config.getJSONObject("UserSettings");
        boolean legacyVersion = "1.0".equals(config.optString("Version", "1.0").trim());
        boolean hasLegacySwitch = userSettings.has("EnablePageRecTasks");
        if (hasLegacySwitch && !(userSettings.get("EnablePageRecTasks") instanceof Boolean)) {
            throw new IllegalArgumentException("UserSettings.EnablePageRecTasks must be a boolean");
        }
        if (userSettings.has("EnableParseOnlyDebug")
            && !(userSettings.get("EnableParseOnlyDebug") instanceof Boolean)) {
            throw new IllegalArgumentException("UserSettings.EnableParseOnlyDebug must be a boolean");
        }
        if ((legacyVersion || hasLegacySwitch)
            && userSettings.getBoolean("EnablePageRecDebug")
            && !userSettings.optBoolean("EnablePageRecTasks", false)) {
            userSettings.put("EnableParseOnlyDebug", true);
        }
        userSettings.remove("EnablePageRecTasks");
        if (legacyVersion) {
            config.put("Version", "1.1");
        }
    }

    /**
     * Applies the Scene Sync defaults in-place while rejecting malformed
     * values.  Unknown UserSettings members remain untouched.
     */
    public static void normalizeSceneSyncSettings(JSONObject userSettings)
        throws Exception {
        if (userSettings == null) {
            throw new IllegalArgumentException("UserSettings must be an object");
        }

        if (!userSettings.has("SceneWorkerCount")) {
            userSettings.put(
                "SceneWorkerCount",
                SceneSyncSettings.DEFAULT_SCENE_WORKER_COUNT
            );
        } else {
            userSettings.put(
                "SceneWorkerCount",
                SceneSyncSettings.normalizeWorkerCount(
                    userSettings.get("SceneWorkerCount")
                )
            );
        }

        JSONObject sceneSync;
        if (!userSettings.has("SceneSync")) {
            sceneSync = new JSONObject();
            userSettings.put("SceneSync", sceneSync);
        } else {
            Object rawSceneSync = userSettings.get("SceneSync");
            if (!(rawSceneSync instanceof JSONObject)) {
                throw new IllegalArgumentException(
                    "UserSettings.SceneSync must be an object"
                );
            }
            sceneSync = (JSONObject) rawSceneSync;
        }

        if (!sceneSync.has("AutoSyncOnNewTranslation")) {
            sceneSync.put("AutoSyncOnNewTranslation", true);
        }
        requireBoolean(sceneSync, "AutoSyncOnNewTranslation", "UserSettings.SceneSync");

        if (!sceneSync.has("ConflictResolutionMode")) {
            sceneSync.put(
                "ConflictResolutionMode",
                SceneSyncSettings.DEFAULT_CONFLICT_RESOLUTION_MODE
            );
        } else {
            sceneSync.put(
                "ConflictResolutionMode",
                SceneSyncSettings.normalizeConflictResolutionMode(
                    sceneSync.get("ConflictResolutionMode")
                )
            );
        }
    }

    /** Returns the validated worker count from a startup settings snapshot. */
    public static int getSceneWorkerCount(JSONObject userSettings)
        throws Exception {
        return userSettings != null && userSettings.has("SceneWorkerCount")
            ? SceneSyncSettings.normalizeWorkerCount(
                userSettings.get("SceneWorkerCount")
            )
            : SceneSyncSettings.DEFAULT_SCENE_WORKER_COUNT;
    }

    static boolean requireBoolean(
        JSONObject object,
        String key,
        String path
    ) throws Exception {
        Object value = object.get(key);
        if (!(value instanceof Boolean)) {
            throw new IllegalArgumentException(
                path + "." + key + " must be a boolean"
            );
        }
        return (Boolean) value;
    }

}
