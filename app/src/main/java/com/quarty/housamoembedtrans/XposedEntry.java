package com.quarty.housamoembedtrans;

import android.app.Application;
import android.content.Context;

import com.quarty.housamoembedtrans.bridge.HetBridgeContract;

import java.io.File;

import dalvik.system.PathClassLoader;

import de.robv.android.xposed.IXposedHookLoadPackage;
import de.robv.android.xposed.IXposedHookZygoteInit;
import de.robv.android.xposed.XC_MethodHook;
import de.robv.android.xposed.XposedHelpers;
import de.robv.android.xposed.callbacks.XC_LoadPackage.LoadPackageParam;

/** Framework adapter; the shared game runtime has no Xposed dependency. */
public final class XposedEntry implements IXposedHookLoadPackage, IXposedHookZygoteInit {
    private String modulePath;
    private boolean installed;

    @Override public void initZygote(StartupParam startupParam) {
        modulePath = startupParam.modulePath;
    }

    @Override public void handleLoadPackage(LoadPackageParam param) {
        if (installed || !HetBridgeContract.TARGET_PACKAGE.equals(param.packageName)
            || !HetBridgeContract.TARGET_PACKAGE.equals(param.processName)) return;
        installed = true;
        XposedHelpers.findAndHookMethod(Application.class, "attach", Context.class,
            new XC_MethodHook() {
                @Override protected void afterHookedMethod(MethodHookParam hook) throws Throwable {
                    if (!hook.hasThrowable()) {
                        // Both APK variants extract their ARM64 game libraries here.
                        // LSP's loader searches the APK, where our libraries are compressed.
                        // The runtime needs this directory for Java loads and native dlopen.
                        File libraries = new File(new File(modulePath).getParentFile(), "lib/arm64");
                        ClassLoader runtimeLoader = new PathClassLoader(modulePath,
                            libraries.getAbsolutePath(), ClassLoader.getSystemClassLoader());
                        // Use the system parent so MainHook belongs to the runtime loader,
                        // just as it does for Root, rather than LSP's module loader.
                        runtimeLoader.loadClass("com.quarty.housamoembedtrans.MainHook")
                            .getMethod("start", Application.class, String.class, String.class, boolean.class)
                            .invoke(null, (Application) hook.thisObject, modulePath, "lsp", false);
                    }
                }
            });
    }
}
