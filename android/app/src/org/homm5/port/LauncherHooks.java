package org.homm5.port;

import android.app.Activity;
import android.app.ActivityManager;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import java.io.File;
import java.util.LinkedHashMap;
import java.util.Map;
import org.homm5.port.launcher.Launch;
import org.homm5.port.launcher.PortHooks;

/** What the launcher base (port.json "app.hooks") needs from Heroes V: the settings of the port's own
 *  launcher before 0.4, taken over once so that an updated install starts without importing the games
 *  again. That launcher kept, in the SharedPreferences "launcher": each edition's game folder
 *  (Games.pathKey: "game", "game-vanilla", "game-hof"), the selected edition, the opening videos
 *  (one switch for all editions), Tribes of the East's New Creature Framework and its LAN peers.
 *  Player data in /sdcard/HeroesV/userdata* stays where it is; the games' own preferences
 *  (port_settings*: scales, startup work) belong to GameActivity and are not touched. Runs in the
 *  launcher's process and in the game's (Launch.attach), so it never touches the game's activity
 *  or native library. */
public final class LauncherHooks implements PortHooks {
    static final String EXTRA_HANDOVER = "homm5.launcherHandover";
    static final String EXTRA_MOD_CACHE_CUTOFF = "homm5.modCacheCutoff";
    @Override public void verifyInstallation(Context context, String distribution, String part, File folder) throws java.io.IOException {
        if (!"game".equals(part) || !Games.valid(distribution)) return;
        if ("toe".equals(distribution)) Assets.verifyOriginals(context, folder, distribution, true);
        else {
            Assets.verifyOriginals(context, folder, "vanilla", true);
            Assets.verifyOriginals(context, folder, "hof", true);
        }
    }

    @Override public void prepare(Context context, String distribution, Intent intent) {
        // Android 8.0 uses the window's own fade; later versions dim without a task transition.
        if (Games.valid(distribution)) {
            intent.putExtra(EXTRA_HANDOVER, true);
            intent.putExtra(EXTRA_MOD_CACHE_CUTOFF, System.currentTimeMillis());
            if (android.os.Build.VERSION.SDK_INT >= 27) intent.addFlags(Intent.FLAG_ACTIVITY_NO_ANIMATION);
        }
    }

    @Override public String installationProblem(Context context, String distribution, String part, File folder) {
        if (!"game".equals(part) || !Games.valid(distribution) || !storage(context)) return null;
        Map<String, File> folders = new LinkedHashMap<>();
        for (String id : Games.IDS) folders.put(id, Launch.folder(context, id, "game"));
        String problem = Games.conflict(folder, distribution, folders);
        if (problem == null) return null;
        boolean ru = context.getResources().getConfiguration().getLocales().get(0).getLanguage().equals("ru");
        return (ru ? "Обнаружен конфликт дистрибутивов. Tribes of the East должна находиться отдельно от Vanilla и Hammers of Fate. Заново установите смешанные файлы.\n"
            : "Conflicting game installations detected. Keep Tribes of the East separate from Vanilla and Hammers of Fate, and reinstall mixed files.\n") + problem;
    }

    @Override public java.util.List<String> missing(Context context, String distribution, String part, File folder) {
        String problem = installationProblem(context, distribution, part, folder);
        if (problem != null) return java.util.Collections.singletonList(problem);
        java.util.List<String> missing = new java.util.ArrayList<>();
        if ("game".equals(part) && ("vanilla".equals(distribution) || "hof".equals(distribution)))
            for (String id : new String[] {"vanilla", "hof"}) for (String path : Games.required(id)) {
                File file = Games.child(folder, path);
                if (file == null || !file.isFile() || !file.canRead() || file.length() == 0)
                    if (!missing.contains(path)) missing.add(path + (file != null && file.isFile() && file.length() == 0 ? " (0 B)" : ""));
            }
        return missing;
    }
    static final String OLD_PREFERENCES = "launcher", MIGRATED = "moved_to_launcher_base";
    /** The old launcher's files in the app's private files: start markers and the DXVK renderer's state. */
    static final String[] OLD_FILES = {"game-started", "game-started-vanilla", "game-started-hof", "renderer.properties",
        "renderer.properties.tmp", "renderer-probe.txt", "renderer-probe.part", "renderer-probe.stage"};

    private static final java.util.regex.Pattern MIDGARD =
        java.util.regex.Pattern.compile("\\bMali[- ]T[678][0-9]{2}\\b", java.util.regex.Pattern.CASE_INSENSITIVE);

    /** Called before the base reads its per-edition renderer choice, including after the probe. */
    @Override public String renderer(Context context) {
        if (context instanceof org.homm5.port.launcher.LauncherActivity && storage(context)) {
            File base = new File(android.os.Environment.getExternalStorageDirectory(), "HeroesV");
            for (String id : Games.IDS)
                org.homm5.port.launcher.GlesBlackConsumer.consume(context, id,
                    new File(new File(base, Games.userdata(id)), "gles-black"), this);
        }
        return null; // The shared launcher owns the choices, not the game's port_settings*.
    }

    @Override public String rendererProblem(Context context, String mode, String gpu, String driver) {
        if (!"vulkan".equals(mode)) return null;
        boolean ru = context.getResources().getConfiguration().getLocales().get(0).getLanguage().equals("ru");
        if (gpu != null && MIDGARD.matcher(gpu).find())
            return ru ? "Системный Vulkan отключён для Mali Midgard."
                      : "System Vulkan is disabled on Mali Midgard.";
        if (new File(context.getFilesDir(), "launcher/homm5-legacy-system-vulkan-lost").isFile())
            return ru ? "Системный Vulkan отключён после сбоя драйвера."
                      : "System Vulkan is disabled after a driver failure.";
        return null;
    }

    /** Mesa Turnip, PanVK and adrenotools travel packed (VulkanDrivers): the launcher counts them as carried. */
    @Override public java.util.Set<String> packedLibraries(Context context) { return VulkanDrivers.packed(context); }

    /** The driver check's folder (in the launcher's ":probe" process): VulkanDrivers.forCheck. */
    @Override public File checkLibraries(Context context, String mode, java.util.List<String> libraries) throws java.io.IOException {
        return VulkanDrivers.forCheck(context, libraries);
    }

    @Override public void checkedLibraries(Context context, String mode, File folder) { VulkanDrivers.checked(context, folder); }

    /** The edition's current game log for the launcher's HyperOS tip: <userdata>/homm5.log, which
     *  SessionLog begins and the engine appends to; homm5.1.log and homm5.2.log of the earlier
     *  sessions lie beside it. The folder is GameActivity.baseDir()'s, built here: the launcher's
     *  process does not load the game's activity. */
    @Override public String logFile(Context context, String distribution) {
        if (!Games.valid(distribution)) return null;
        File base = new File(android.os.Environment.getExternalStorageDirectory(), "HeroesV");
        return new File(new File(base, Games.userdata(distribution)), "homm5.log").getPath();
    }

    @Override public void migrate(Context context) {
        keepCurrentTask(context);
        GameShortcuts.install(context);
        SharedPreferences old = context.getSharedPreferences(OLD_PREFERENCES, Context.MODE_PRIVATE);
        if (!old.getBoolean(MIGRATED, false)) {
            Map<String, ?> values = old.getAll();
            if (!values.isEmpty()) {
                java.util.List<String> taken = Launch.adopt(context, choices(values));
                android.util.Log.i("HeroesV", "launcher settings taken over: " + taken);
            }
            for (String name : OLD_FILES) {
                File file = new File(context.getFilesDir(), name);
                if (file.exists() && !file.delete()) android.util.Log.w("HeroesV", "cannot remove " + file);
            }
            old.edit().putBoolean(MIGRATED, true).commit();
        }
        if (storage(context)) removeInterruptedUnpacking(old);
    }

    /** Earlier builds left separate edition tasks in Recents; keep the task being opened. */
    private static void keepCurrentTask(Context context) {
        if (!(context instanceof Activity)) return;
        Activity activity = (Activity) context;
        if (activity.isFinishing() || activity.isDestroyed()) return;
        ActivityManager manager = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
        for (ActivityManager.AppTask task : manager.getAppTasks()) {
            try {
                if (task.getTaskInfo().persistentId != activity.getTaskId()) task.finishAndRemoveTask();
            } catch (IllegalArgumentException removed) {
                android.util.Log.w("HeroesV", "recent task already removed", removed);
            }
        }
    }

    /** Whether the shared storage's files can be changed by path (as the launcher base asks for it). */
    static boolean storage(Context context) {
        if (android.os.Build.VERSION.SDK_INT >= 30) return android.os.Environment.isExternalStorageManager();
        return context.checkSelfPermission("android.permission.WRITE_EXTERNAL_STORAGE") == android.content.pm.PackageManager.PERMISSION_GRANTED;
    }

    /** The old launcher's settings as the base names them (Launch.adopt takes only what the player
     *  has not chosen in the new launcher yet). A saved folder is taken as it is: the old launcher
     *  saved only folders that held the edition, and without storage access yet (Android 11+ asks
     *  for All files access after the update) it could not be checked here anyway. */
    public static Map<String, String> choices(Map<String, ?> old) {
        Map<String, String> choices = new LinkedHashMap<>();
        for (String id : Games.IDS) {
            Object folder = old.get(Games.pathKey(id));
            if (folder instanceof String && !((String) folder).trim().isEmpty()) choices.put("part." + id + ".game", ((String) folder).trim());
        }
        Object edition = old.get("edition");
        if (edition instanceof String && Games.valid((String) edition)) choices.put("last", (String) edition);
        Object skip = old.get("skip_intro");
        if (skip instanceof Boolean) for (String id : Games.IDS) choices.put("intro." + id, (Boolean) skip ? "1" : "0");
        if (Boolean.TRUE.equals(old.get("new_creature_framework"))) choices.put("option.new_creature_framework", "1");
        Object peers = old.get("lan_peers");
        if (peers instanceof String && !((String) peers).trim().isEmpty()) choices.put("option.lan_peers", ((String) peers).trim());
        return choices;
    }

    /** An unpacking of the old launcher that the update (or the process) interrupted left its hidden
     *  folder in the target ("<target>/.unpacking", maybe gigabytes) and, if it made the target, an
     *  otherwise empty folder: both go, off the main thread (with storage access: until then the
     *  note stays for a later start). */
    private static void removeInterruptedUnpacking(SharedPreferences old) {
        String stale = old.getString("unpacking", null);
        if (stale == null) return;
        boolean created = old.getBoolean("unpackingCreated", false);
        new Thread(() -> {
            File target = new File(stale), temp = new File(target, ".unpacking");
            delete(temp);
            if (created) {
                String[] left = target.list();
                if (left != null && left.length == 0 && !target.delete()) android.util.Log.w("HeroesV", "cannot remove " + target);
            }
            if (!temp.exists()) old.edit().remove("unpacking").remove("unpackingCreated").apply();
        }, "old-unpacking").start();
    }

    /** f and everything in it, without following links out of it. */
    static void delete(File f) {
        if (f.isDirectory() && !java.nio.file.Files.isSymbolicLink(f.toPath())) {
            File[] items = f.listFiles();
            if (items != null) for (File item : items) delete(item);
        }
        f.delete();
    }
}
