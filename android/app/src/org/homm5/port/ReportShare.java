package org.homm5.port;

import android.app.ActivityManager;
import android.content.ClipData;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.net.Uri;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Environment;
import android.provider.Settings;
import android.util.DisplayMetrics;
import android.view.WindowManager;
import java.io.File;
import java.io.IOException;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Map;

/** The launcher's "Send report": builds the ZIP (SessionReport) in the app's cache and opens Android's share
 *  sheet with it. Nothing leaves the device before the player picks an app there. */
public final class ReportShare {
    private ReportShare() {}

    /** On a worker thread. games: edition -> its game folder (or null); facts: the launcher's own lines. */
    public static File create(Context context, Map<String, File> games, String facts) throws IOException {
        File folder = ReportProvider.folder(context);
        if (!folder.isDirectory() && !folder.mkdirs()) throw new IOException("no cache folder");
        File[] old = folder.listFiles();
        if (old != null) for (File file : old) file.delete();
        File base = new File(Environment.getExternalStorageDirectory(), "HeroesV");
        ReportCleaner cleaner = new ReportCleaner();
        Map<String, File> userdata = new LinkedHashMap<>();
        for (String id : Games.IDS) {
            userdata.put(id, new File(base, Games.userdata(id)));
            if (games.get(id) != null) cleaner.folder(games.get(id).getPath(), "<game-" + id + ">");
        }
        for (String key : new String[] {"device_name", "bluetooth_name"}) {
            try {
                String name = Settings.Global.getString(context.getContentResolver(), key);
                if (name != null && !modelName(name)) cleaner.name(name);
            } catch (RuntimeException ignored) {}
        }
        try { cleaner.name(Settings.Secure.getString(context.getContentResolver(), Settings.Secure.ANDROID_ID)); } catch (RuntimeException ignored) {}
        File out = new File(folder, "heroes-v-report-" + new SimpleDateFormat("yyyyMMdd-HHmm", Locale.ROOT).format(new Date()) + ".zip");
        SessionReport.write(out, userdata, device(context, base, games) + facts, cleaner);
        return out;
    }

    /** Many phones are called by their model until the owner renames them: that name says nothing about a person. */
    private static boolean modelName(String name) {
        String model = " " + Build.MANUFACTURER + " " + Build.MODEL + " " + Build.BRAND + " " + Build.MODEL + " " + Build.DEVICE + " " + Build.PRODUCT + " ";
        return model.toLowerCase(Locale.ROOT).contains(" " + name.trim().toLowerCase(Locale.ROOT) + " ");
    }

    public static Intent share(Context context, File report) {
        Uri uri = ReportProvider.uri(context, report);
        Intent send = new Intent(Intent.ACTION_SEND).setType("application/zip").putExtra(Intent.EXTRA_STREAM, uri)
            .putExtra(Intent.EXTRA_SUBJECT, "Heroes V " + version(context)).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        send.setClipData(ClipData.newRawUri(report.getName(), uri));
        return Intent.createChooser(send, null).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
    }

    private static String version(Context context) {
        try {
            PackageInfo info = context.getPackageManager().getPackageInfo(context.getPackageName(), 0);
            return info.versionName + " (" + (Build.VERSION.SDK_INT >= 28 ? info.getLongVersionCode() : info.versionCode) + ")";
        } catch (android.content.pm.PackageManager.NameNotFoundException e) { return "?"; }
    }

    /** Facts of the model and its state. No serial number, Android ID, account or device name. */
    @SuppressWarnings("deprecation")
    private static String device(Context context, File base, Map<String, File> games) {
        ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
        ((ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE)).getMemoryInfo(memory);
        DisplayMetrics metrics = new DisplayMetrics();
        android.view.Display display = ((WindowManager) context.getSystemService(Context.WINDOW_SERVICE)).getDefaultDisplay();
        display.getRealMetrics(metrics);
        BatteryManager battery = (BatteryManager) context.getSystemService(Context.BATTERY_SERVICE);
        StringBuilder text = new StringBuilder("app=" + version(context) + "\nmodel=" + Build.MANUFACTURER + " " + Build.MODEL + " (" + Build.DEVICE
            + ")\nsoc=" + (Build.VERSION.SDK_INT >= 31 ? Build.SOC_MANUFACTURER + " " + Build.SOC_MODEL : Build.HARDWARE)
            + "\nandroid=" + Build.VERSION.RELEASE + " sdk=" + Build.VERSION.SDK_INT + " build=" + Build.VERSION.INCREMENTAL
            + "\nram_mb=" + (memory.totalMem >> 20) + " free=" + (memory.availMem >> 20) + " low=" + memory.lowMemory
            + "\nstorage_free_mb=" + (base.getUsableSpace() >> 20)
            + "\nscreen=" + metrics.widthPixels + "x" + metrics.heightPixels + "@" + Math.round(display.getRefreshRate())
            + "\nbattery=" + (battery != null ? battery.getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY) : -1)
            + "%\nlanguage=" + Locale.getDefault().toLanguageTag() + "\nswitches=" + SessionLog.switches(base) + "\n");
        for (String id : Games.IDS) {
            File game = games.get(id);
            text.append('[').append(id).append("] installed=").append(game != null && Games.installed(game, id) ? 1 : 0);
            if (game != null) text.append(" mods=").append(SessionLog.names(Games.child(game, "UserMODs"), ".h5u", true))
                .append(" archives=").append(SessionLog.names(Games.child(game, "data"), ".pak", true))
                .append(" maps=").append(SessionLog.names(Games.child(game, "Maps"), ".h5m", false));
            text.append(" switches=").append(SessionLog.switches(new File(base, Games.userdata(id)))).append('\n');
        }
        return text.toString();
    }
}
