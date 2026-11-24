package org.homm5.port;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.util.Arrays;
import java.util.Collections;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

/** The Mesa drivers of the native Vulkan renderer (android/render/h5r_vk_loader.c), every edition:
 *  Turnip for Adreno ("vulkan-turnip") and PanVK for Mali ("vulkan-panvk"), each loaded through
 *  libadrenotools.so, which needs its hooks and the driver in a real folder. They travel packed XZ
 *  in assets/native like the engines (tools/build_game_apk.py vulkan_drivers), so a player who
 *  keeps the system driver or OpenGL ES does not carry about 38 MB of them installed. The game
 *  installs the chosen set in files/vulkan-drivers on its first start with that mode of a build
 *  (GameActivity); the launcher's driver check (port.launcher.Probe, in ":probe") gets a folder
 *  from LauncherHooks.checkLibraries: the game's copy when it is complete, else the set unpacked
 *  into the cache for the check alone and removed afterwards.
 *
 *  A driver the player imported (the launcher's "own driver" button) replaces only the driver
 *  library: adrenotools and its hooks still come from here.
 *
 *  Neither folder is on a linker path of the app: libadrenotools.so and the hooks need
 *  libc++_shared.so, so it is loaded from the folder first and found by its soname afterwards. */
final class VulkanDrivers {
    static final String TURNIP = "vulkan-turnip", PANVK = "vulkan-panvk";
    /** adrenotools and its hooks, libc++_shared first: what either driver is opened with. */
    private static final String[] LOADER = {
        "libc++_shared.so", "libadrenotools.so", "libhook_impl.so", "libmain_hook.so", "libfile_redirect_hook.so",
        "libgsl_alloc_hook.so",
    };
    static final String TURNIP_DRIVER = "libh5turnip.so", PANVK_DRIVER = "libvulkan_panfrost.so";
    private static final String FOLDER = "vulkan-drivers", CHECK_FOLDER = "vulkan-drivers-check";
    /** The folder the DXVK renderer's runtime was installed in before 2026-11-24 (no APK engine uses it). */
    private static final String OLD_FOLDER = "dxvk";
    private static Set<String> packed;

    private VulkanDrivers() { }

    /** The driver libraries this APK packs. */
    static synchronized Set<String> packed(Context context) {
        if (packed == null) {
            Set<String> names = new LinkedHashSet<>();
            for (String name : LOADER) if (NativeLibrary.packed(context, name)) names.add(name);
            for (String name : new String[] {TURNIP_DRIVER, PANVK_DRIVER}) if (NativeLibrary.packed(context, name)) names.add(name);
            packed = Collections.unmodifiableSet(names);
        }
        return packed;
    }

    /** nativeVulkanDriver's kind of a renderer mode: 0 the system driver, 1 Turnip, 2 PanVK. */
    static int kind(String mode) { return TURNIP.equals(mode) ? 1 : PANVK.equals(mode) ? 2 : 0; }

    /** What a start with this mode installs: the loader and, unless the player's own driver is used, the port's. */
    private static String[] set(String mode, boolean own) {
        String[] files = Arrays.copyOf(LOADER, LOADER.length + (own ? 0 : 1));
        if (!own) files[LOADER.length] = PANVK.equals(mode) ? PANVK_DRIVER : TURNIP_DRIVER;
        return files;
    }

    /** The folder with the mode's set for a start of the game, installed once per build; libc++_shared.so
     *  is loaded from it. Runs off the UI thread (the first start with PanVK unpacks 24 MB). */
    static File install(Context context, String mode, boolean own) throws IOException {
        File dir = new File(context.getFilesDir(), FOLDER);
        long started = android.os.SystemClock.elapsedRealtime();
        NativeLibrary.installAll(context, dir, set(mode, own));
        System.load(new File(dir, "libc++_shared.so").getAbsolutePath());
        remove(new File(context.getFilesDir(), OLD_FOLDER));
        android.util.Log.i("HeroesV", mode + " driver set ready in " + dir + " ("
            + (android.os.SystemClock.elapsedRealtime() - started) + " ms)");
        return dir;
    }

    /** For the launcher's driver check (its own process): the game's installed copy when it holds
     *  everything the check asks for, else those libraries unpacked into the cache; null when the
     *  APK does not pack them (the base then looks in nativeLibraryDir). */
    static File forCheck(Context context, List<String> libraries) throws IOException {
        if (libraries == null || libraries.isEmpty() || !packed(context).containsAll(libraries)) return null;
        /* libc++_shared.so first: adrenotools and the hooks need it whatever the mode lists. A mode
           opened through adrenotools gets its whole loader (the hook libraries) as a start installs
           it (set()): port.json names the hooks for Turnip but not for PanVK, and the cache copy
           without them failed with "libhook_impl.so not found" until the game's own copy existed. */
        Set<String> wanted = new LinkedHashSet<>();
        wanted.add("libc++_shared.so");
        if (libraries.contains("libadrenotools.so")) wanted.addAll(Arrays.asList(LOADER));
        wanted.addAll(libraries);
        String[] files = wanted.toArray(new String[0]);
        File game = new File(context.getFilesDir(), FOLDER), dir = game;
        if (!NativeLibrary.installed(context, game, files)) {
            dir = new File(context.getCacheDir(), CHECK_FOLDER);
            NativeLibrary.installAll(context, dir, files);
        }
        System.load(new File(dir, "libc++_shared.so").getAbsolutePath());
        return dir;
    }

    /** After the check: the cache copy goes; the game's copy stays. */
    static void checked(Context context, File dir) {
        if (dir != null && dir.equals(new File(context.getCacheDir(), CHECK_FOLDER))) remove(dir);
    }

    private static void remove(File dir) {
        File[] files = dir.listFiles();
        if (files != null) for (File file : files) if (!file.delete()) file.deleteOnExit();
        dir.delete();
    }
}
