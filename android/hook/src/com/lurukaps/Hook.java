package com.lurukaps;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ApplicationInfo;
import de.robv.android.xposed.IXposedHookLoadPackage;
import de.robv.android.xposed.XC_MethodHook;
import de.robv.android.xposed.XposedBridge;
import de.robv.android.xposed.XposedHelpers;
import de.robv.android.xposed.callbacks.XC_LoadPackage.LoadPackageParam;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.lang.reflect.Method;

public final class Hook implements IXposedHookLoadPackage {
    private static final String ACTION_CONFIG = "com.lurukaps.ACTION_CONFIG";
    private static final String CONFIG_FILE = "lurukaps_panel.cfg";
    // Pristine original game APK (byte-identical to the pre-patch package), readable by the app.
    private static final String ORIG_APK =
            "/storage/emulated/0/Android/data/com.manjuu.promilia/files/orig.apk";
    private static volatile boolean sApkRedirectLogged;

    private static volatile Object sActivity;
    private static volatile Object sApplication;
    private static volatile boolean sPanelBridgeInstalled;
    private static volatile BroadcastReceiver sConfigReceiver;
    private static boolean sAppliedAntiBlur = true;
    private static boolean sAppliedDormHide = true;
    private static boolean sConfigInitialized;
    private static volatile long sLastBroadcastAt = 0L;

    private static native void nativeSetConfig(boolean antiBlur, boolean dormHide);

    private static Object fallbackContext() {
        if (sActivity != null) return sActivity;
        if (sApplication != null) return sApplication;
        try {
            Class<?> at = Class.forName("android.app.ActivityThread");
            Object app = at.getMethod("currentApplication").invoke(null);
            if (app != null) {
                sApplication = app;
                return app;
            }
        } catch (Throwable ignored) {
        }
        return null;
    }

    private static synchronized void applyConfig(boolean antiBlur, boolean dormHide, String source) {
        if (sConfigInitialized && antiBlur == sAppliedAntiBlur && dormHide == sAppliedDormHide) return;
        sAppliedAntiBlur = antiBlur;
        sAppliedDormHide = dormHide;
        sConfigInitialized = true;
        try {
            nativeSetConfig(antiBlur, dormHide);
            XposedBridge.log("LurukaPS: panel config anti_blur=" + antiBlur
                    + " dorm_hide=" + dormHide + " (" + source + ")");
        } catch (Throwable t) {
            XposedBridge.log("LurukaPS: native panel config failed: " + t);
        }
    }

    private static File configFile(Context ctx) {
        File dir = ctx.getExternalFilesDir(null);
        if (dir == null) dir = ctx.getFilesDir();
        return new File(dir, CONFIG_FILE);
    }

    private static void ensureConfigFile(Context ctx) {
        File file = configFile(ctx);
        if (file.exists()) return;
        try {
            FileOutputStream out = new FileOutputStream(file);
            out.write("anti_blur=1\ndorm_hide=1\n".getBytes("UTF-8"));
            out.close();
            XposedBridge.log("LurukaPS: panel config file created: " + file);
        } catch (Throwable t) {
            XposedBridge.log("LurukaPS: panel config create failed: " + t);
        }
    }

    private static String readFileText(File file) {
        try {
            FileInputStream in = new FileInputStream(file);
            int size = (int) Math.min(file.length(), 4096L);
            byte[] buf = new byte[size];
            int len = 0;
            while (len < size) {
                int n = in.read(buf, len, size - len);
                if (n < 0) break;
                len += n;
            }
            in.close();
            return new String(buf, 0, len, "UTF-8");
        } catch (Throwable t) {
            return null;
        }
    }

    private static Integer parseConfigFlag(String text, String key) {
        if (text == null) return null;
        String prefix = key + "=";
        for (String line : text.split("\\r?\\n")) {
            line = line.trim();
            if (!line.startsWith(prefix)) continue;
            String value = line.substring(prefix.length()).trim();
            if ("1".equals(value) || "true".equalsIgnoreCase(value)) return 1;
            if ("0".equals(value) || "false".equalsIgnoreCase(value)) return 0;
            return null;
        }
        return null;
    }

    private static void pollPanelConfig(Context ctx) {
        File file = configFile(ctx);
        boolean loggedError = false;
        while (true) {
            try {
                if (System.currentTimeMillis() - sLastBroadcastAt < 2000L) {
                    Thread.sleep(300L);
                    continue;
                }
                String text = readFileText(file);
                Integer antiBlur = parseConfigFlag(text, "anti_blur");
                Integer dormHide = parseConfigFlag(text, "dorm_hide");
                if (antiBlur != null && dormHide != null) {
                    applyConfig(antiBlur != 0, dormHide != 0, "file");
                    loggedError = false;
                } else if (!loggedError) {
                    loggedError = true;
                    XposedBridge.log("LurukaPS: panel config incomplete: " + file);
                }
            } catch (Throwable t) {
                if (!loggedError) {
                    loggedError = true;
                    XposedBridge.log("LurukaPS: panel config read failed: " + t);
                }
            }
            try {
                Thread.sleep(1500L);
            } catch (InterruptedException e) {
                return;
            }
        }
    }

    private static void installPanelBridge(Context ctx) {
        if (ctx == null || sPanelBridgeInstalled) return;
        synchronized (Hook.class) {
            if (sPanelBridgeInstalled) return;
            sPanelBridgeInstalled = true;
            try {
                final Context app = ctx.getApplicationContext() != null
                        ? ctx.getApplicationContext() : ctx;
                ensureConfigFile(app);
                BroadcastReceiver receiver = new BroadcastReceiver() {
                    @Override
                    public void onReceive(Context context, Intent intent) {
                        if (intent == null || !ACTION_CONFIG.equals(intent.getAction())) return;
                        sLastBroadcastAt = System.currentTimeMillis();
                        applyConfig(intent.getBooleanExtra("anti_blur", true),
                                intent.getBooleanExtra("dorm_hide", true), "broadcast");
                    }
                };
                sConfigReceiver = receiver;
                IntentFilter filter = new IntentFilter(ACTION_CONFIG);
                boolean registered = false;
                try {
                    Method m = Context.class.getMethod("registerReceiver",
                            BroadcastReceiver.class, IntentFilter.class, int.class);
                    m.invoke(app, receiver, filter, Integer.valueOf(2)); // RECEIVER_EXPORTED
                    registered = true;
                } catch (Throwable ignored) {
                }
                if (!registered) {
                    try {
                        app.registerReceiver(receiver, filter);
                    } catch (Throwable t) {
                        XposedBridge.log("LurukaPS: panel receiver failed: " + t);
                    }
                }
                Thread thread = new Thread(new Runnable() {
                    @Override
                    public void run() {
                        pollPanelConfig(app);
                    }
                }, "LurukaPS-panel-config");
                thread.setDaemon(true);
                thread.start();
                XposedBridge.log("LurukaPS: panel bridge installed");
            } catch (Throwable t) {
                XposedBridge.log("LurukaPS: panel bridge failed: " + t);
            }
        }
    }

    private static void redirectApkInfo(ApplicationInfo info) {
        if (info == null) return;
        try {
            if (ORIG_APK.equals(info.sourceDir)) return;
            if (!new File(ORIG_APK).isFile()) {
                if (!sApkRedirectLogged) {
                    sApkRedirectLogged = true;
                    XposedBridge.log("LurukaPS: orig APK missing at " + ORIG_APK);
                }
                return;
            }
            XposedHelpers.setObjectField(info, "sourceDir", ORIG_APK);
            XposedHelpers.setObjectField(info, "publicSourceDir", ORIG_APK);
            if (!sApkRedirectLogged) {
                sApkRedirectLogged = true;
                XposedBridge.log("LurukaPS: sourceDir redirected to " + ORIG_APK);
            }
        } catch (Throwable t) {
            XposedBridge.log("LurukaPS: redirect sourceDir failed: " + t);
        }
    }

    private static void installApkRedirectHooks(LoadPackageParam lpparam) {
        redirectApkInfo(lpparam.appInfo);
        XC_MethodHook redirect = new XC_MethodHook() {
            @Override
            protected void afterHookedMethod(MethodHookParam param) {
                if (param.getResult() instanceof ApplicationInfo) {
                    redirectApkInfo((ApplicationInfo) param.getResult());
                }
            }
        };
        XC_MethodHook pathRedirect = new XC_MethodHook() {
            @Override
            protected void afterHookedMethod(MethodHookParam param) {
                if (new File(ORIG_APK).isFile()) param.setResult(ORIG_APK);
            }
        };
        try {
            XposedHelpers.findAndHookMethod("android.app.ContextWrapper", lpparam.classLoader,
                    "getApplicationInfo", redirect);
        } catch (Throwable t) {
            XposedBridge.log("LurukaPS: ContextWrapper.getApplicationInfo hook failed: " + t);
        }
        try {
            XposedHelpers.findAndHookMethod("android.app.ContextImpl", lpparam.classLoader,
                    "getApplicationInfo", redirect);
        } catch (Throwable t) {
            XposedBridge.log("LurukaPS: ContextImpl.getApplicationInfo hook failed: " + t);
        }
        try {
            XposedHelpers.findAndHookMethod("android.content.ContextWrapper", lpparam.classLoader,
                    "getPackageCodePath", pathRedirect);
            XposedHelpers.findAndHookMethod("android.content.ContextWrapper", lpparam.classLoader,
                    "getPackageResourcePath", pathRedirect);
        } catch (Throwable t) {
            XposedBridge.log("LurukaPS: ContextWrapper path hooks failed: " + t);
        }
        try {
            XposedHelpers.findAndHookMethod("android.app.ContextImpl", lpparam.classLoader,
                    "getPackageCodePath", pathRedirect);
            XposedHelpers.findAndHookMethod("android.app.ContextImpl", lpparam.classLoader,
                    "getPackageResourcePath", pathRedirect);
        } catch (Throwable t) {
            XposedBridge.log("LurukaPS: ContextImpl path hooks failed: " + t);
        }
    }

    private static String findModuleApk(LoadPackageParam lpparam) {
        try {
            String dataDir = lpparam.appInfo != null ? lpparam.appInfo.dataDir : null;
            if (dataDir == null) return null;
            File dir = new File(dataDir, "cache/lspatch/com.lurukaps");
            File[] files = dir.listFiles();
            if (files == null) return null;
            File newest = null;
            for (File f : files) {
                if (f.isFile() && f.getName().endsWith(".apk")
                        && (newest == null || f.lastModified() > newest.lastModified())) newest = f;
            }
            return newest != null ? newest.getAbsolutePath() : null;
        } catch (Throwable t) {
            XposedBridge.log("LurukaPS: module apk lookup failed: " + t);
            return null;
        }
    }

    private static void prepareNativeAssets(LoadPackageParam lpparam) {
        String mod = findModuleApk(lpparam);
        if (mod == null) {
            XposedBridge.log("LurukaPS: module apk not found; native will use package apk");
        } else {
            try {
                android.system.Os.setenv("LURUKAPS_APK_OVERRIDE", mod, true);
                XposedBridge.log("LurukaPS: module asset apk = " + mod);
            } catch (Throwable t) {
                XposedBridge.log("LurukaPS: setenv LURUKAPS_APK_OVERRIDE failed: " + t);
            }
        }
        try {
            String orig = lpparam.appInfo != null ? lpparam.appInfo.sourceDir : null;
            String nativeDir = lpparam.appInfo != null ? lpparam.appInfo.nativeLibraryDir : null;
            String outer = null;
            if (nativeDir != null) {
                File libDir = new File(nativeDir);
                File p1 = libDir.getParentFile();
                File p2 = p1 != null ? p1.getParentFile() : null;
                if (p2 != null) outer = new File(p2, "base.apk").getAbsolutePath();
            }
            if (outer != null && new File(outer).isFile() && orig != null && new File(orig).isFile()) {
                android.system.Os.setenv("LURUKAPS_REDIRECT_FROM", outer, true);
                android.system.Os.setenv("LURUKAPS_REDIRECT_TO", orig, true);
                XposedBridge.log("LurukaPS: apk redirect " + outer + " -> " + orig);
            } else {
                XposedBridge.log("LurukaPS: apk redirect env skipped outer=" + outer + " orig=" + orig);
            }
        } catch (Throwable t) {
            XposedBridge.log("LurukaPS: setenv redirect failed: " + t);
        }
    }

    @Override
    public void handleLoadPackage(LoadPackageParam lpparam) {
        if (!"com.manjuu.promilia".equals(lpparam.packageName)) return;
        if (lpparam.processName != null && !lpparam.processName.equals(lpparam.packageName)) return;

        // LSPatch: make ACE read the pristine original APK instead of the patched shell APK.
        XposedBridge.log("LurukaPS: lpparam sourceDir="
                + (lpparam.appInfo != null ? lpparam.appInfo.sourceDir : "null")
                + " publicSourceDir="
                + (lpparam.appInfo != null ? lpparam.appInfo.publicSourceDir : "null")
                + " nativeLibraryDir="
                + (lpparam.appInfo != null ? lpparam.appInfo.nativeLibraryDir : "null"));
        installApkRedirectHooks(lpparam);

        // Cache the real Activity so hooks can substitute a null Context.
        try {
            Class<?> instr = XposedHelpers.findClass("android.app.Instrumentation", lpparam.classLoader);
            for (final Method m : instr.getDeclaredMethods()) {
                String n = m.getName();
                if (!("callActivityOnCreate".equals(n) || "callActivityOnResume".equals(n) || "callActivityOnStart".equals(n))) continue;
                XposedBridge.hookMethod(m, new XC_MethodHook() {
                    @Override
                    protected void beforeHookedMethod(MethodHookParam param) {
                        if (param.args.length > 0 && param.args[0] != null) {
                            sActivity = param.args[0];
                            if ("callActivityOnCreate".equals(n) && param.args[0] instanceof Context) {
                                installPanelBridge((Context) param.args[0]);
                            }
                        }
                    }
                });
            }
            XposedBridge.log("LurukaPS: Activity capture hooks installed");
        } catch (Throwable t) {
            XposedBridge.log("LurukaPS: Activity capture hooks failed: " + t);
        }

        // The game's SDK Java adapter throws NPE when a null Context is passed in.
        try {
            Class<?> ua = XposedHelpers.findClass("com.manjuu.unionsdk.engine.unity.UnityAdapter", lpparam.classLoader);
            int hooked = 0;
            for (final Method m : ua.getDeclaredMethods()) {
                Class<?>[] pt = m.getParameterTypes();
                if (pt.length == 0 || !"android.content.Context".equals(pt[0].getName())) continue;
                XposedBridge.hookMethod(m, new XC_MethodHook() {
                    @Override
                    protected void beforeHookedMethod(MethodHookParam param) {
                        if (param.args.length > 0 && param.args[0] == null) {
                            Object c = fallbackContext();
                            if (c != null) {
                                param.args[0] = c;
                                XposedBridge.log("LurukaPS: replaced null Context in UnityAdapter." + m.getName());
                            }
                        }
                    }
                });
                hooked++;
            }
            XposedBridge.log("LurukaPS: UnityAdapter Context hooks installed: " + hooked);
        } catch (Throwable t) {
            XposedBridge.log("LurukaPS: UnityAdapter hooks failed: " + t);
        }

        try {
            prepareNativeAssets(lpparam);
            String nativeDir = lpparam.appInfo != null ? lpparam.appInfo.nativeLibraryDir : null;
            File soFile = nativeDir != null ? new File(nativeDir, "liblurukahook.so") : null;
            if (soFile != null && soFile.isFile() && soFile.canRead()) {
                System.load(soFile.getAbsolutePath());
            } else {
                System.loadLibrary("lurukahook");
            }
            XposedBridge.log("LurukaPS: native hook library loaded in " + lpparam.packageName);
        } catch (Throwable t) {
            XposedBridge.log("LurukaPS: native load failed: " + t);
        }
    }
}
