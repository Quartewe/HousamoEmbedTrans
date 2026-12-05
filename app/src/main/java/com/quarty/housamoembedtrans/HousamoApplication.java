package com.quarty.housamoembedtrans;

import android.app.Activity;
import android.app.Application;
import android.content.Context;
import android.content.ComponentName;
import android.content.Intent;
import android.os.Bundle;
import android.widget.Toast;

import com.quarty.housamoembedtrans.bridge.HetBridgeContract;
import com.quarty.housamoembedtrans.logging.Log;
import com.quarty.housamoembedtrans.translation.TranslationService;

import com.quarty.housamoembedtrans.ui.UiThemePreference;

/** Starts private logging before providers, then applies UI preferences. */
public final class HousamoApplication extends Application {
    @Override
    protected void attachBaseContext(Context base) {
        super.attachBaseContext(base);
        Log.initialize(this);
    }

    @Override
    public void onCreate() {
        super.onCreate();
        UiThemePreference.apply(this);
        registerActivityLifecycleCallbacks(new ActivityLifecycleCallbacks() {
            private int startedActivities;
            private boolean changingConfiguration;

            @Override public void onActivityStarted(Activity activity) {
                boolean opening = startedActivities++ == 0 && !changingConfiguration;
                changingConfiguration = false;
                if (opening) startTranslationService();
            }

            @Override public void onActivityStopped(Activity activity) {
                startedActivities--;
                changingConfiguration = activity.isChangingConfigurations();
            }

            @Override public void onActivityCreated(Activity activity, Bundle state) { }
            @Override public void onActivityResumed(Activity activity) { }
            @Override public void onActivityPaused(Activity activity) { }
            @Override public void onActivitySaveInstanceState(Activity activity, Bundle state) { }
            @Override public void onActivityDestroyed(Activity activity) { }
        });
    }

    /** Runs only when a HET Activity enters the foreground, never on Provider creation. */
    private void startTranslationService() {
        Intent intent = new Intent(HetBridgeContract.ACTION_START_TRANSLATION_SERVICE)
            .putExtra(TranslationService.EXTRA_ROOT_FOREGROUND_ENTRY, true)
            .setComponent(new ComponentName(
                this, TranslationService.class));
        try {
            ComponentName started = startForegroundService(intent);
            if (started == null) {
                throw new IllegalStateException("Service start was not accepted");
            }
            Log.i("HET.Application", "Foreground entry requested translation service START");
        } catch (RuntimeException error) {
            Log.e("HET.Application", "Could not start translation service", error);
            Toast.makeText(this, R.string.service_start_failed, Toast.LENGTH_LONG).show();
        }
    }
}
