package org.homm5.port;

import android.animation.Animator;
import android.animation.AnimatorListenerAdapter;
import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Rect;
import android.graphics.Bitmap;
import android.graphics.drawable.GradientDrawable;
import android.hardware.input.InputManager;
import android.os.Bundle;
import android.os.Build;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.text.InputType;
import android.view.KeyEvent;
import android.view.InputDevice;
import android.view.PointerIcon;
import android.view.Display;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.HapticFeedbackConstants;
import android.view.Window;
import android.view.WindowManager;
import android.view.Gravity;
import android.view.WindowInsets;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ImageView;
import android.widget.TextView;
import java.io.File;
import java.io.IOException;
import java.lang.ref.WeakReference;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;
import java.util.HashSet;
import org.homm5.port.launcher.Launch;

/** Finger gestures are resolved by the game's own UI, orders and camera code. The launcher base
 *  (android/port.json, org.homm5.port.launcher) starts each edition's activity: its game folder,
 *  options and opening videos come through Launch, which also learns how the start went. */
public class GameActivity extends Activity implements SurfaceHolder.Callback {
    protected String gameEdition() { return "toe"; }
    /** The launcher's part of an edition that holds the installed game (port.json). */
    static final String PART_GAME = "game";
    /** A tool's own game folder for this start (am start ... --es game PATH), as before the launcher. */
    static final String EXTRA_GAME = "game";
    private static final String GLES = "gles";

    private static native void nativeStart(String game, String data, String images, String overlay, String cache,
            int width, int height, boolean verbose);
    private static native void nativeSurface(Object surface);
    private static native void nativeSurfaceChanged();
    private static native void nativeKey(int scanCode, boolean down);
    private static native void nativeHardwareKey(int virtualKey, boolean down);
    private static native void nativePointer(float x, float y, boolean relative);
    private static native void nativeMouseButton(int button, boolean down);
    private static native void nativeWheel(int delta);
    private static native void nativePadCamera(float rotation, float tilt);
    private static native void nativeTouch(int kind, float x, float y, float dx, float dy, float scale, float rotationRadians);
    private static native void nativePause(boolean paused);
    private static native void nativeUiScale(float scale);
    private static native void nativeTouchMetrics(float xdpi, float ydpi);
    private static native void nativeSafeArea(int width, int height, int left, int top, int right, int bottom);
    private static native void nativeRenderScale(float scale);
    /** Queue the accepted Turnip suggestion on the guest window thread, including profile save. */
    private static native void nativeRestoreRenderScale();
    private static native void nativeCameraSensitivity(float value);
    private static native void nativeNewCreatureFramework(boolean enabled);
    private static native void nativeRefreshRates(float[] rates);
    private static native void nativeLanPeers(String peers);
    /** The renderer of the engine (android/render/h5r_host.c, every edition since 2026-11-22): 3 native
     *  OpenGL ES, 4 native Vulkan, its only renderers. The shell builds' Direct3D 9 layer and DXVK bridge
     *  (android/host/d3d9_dxvk.c: 0 the layer, 1 DXVK, 2 DXVK on Turnip) are in no APK engine. */
    private static native void nativeRenderer(int mode, String libraryDir, String cacheDir);
    /** The Vulkan driver of the native Vulkan renderer (android/render/h5r_vk_loader.c): 0 the system's,
     *  1 Mesa Turnip, 2 Mesa PanVK, with the folder of adrenotools, its hooks and the port's drivers
     *  (VulkanDrivers.install; null for the system driver, or when the set could not be installed). */
    private static native void nativeVulkanDriver(int kind, String directory);
    /** The mode the session renders with once Direct3D was created (-1 before; 0 OpenGL ES). */
    private static native int nativeRendererActive();
    private static native boolean nativeText(int generation, String text);
    private static native boolean nativeTextKey(int generation, int key, int count);
    private static native int nativeTextCancel();
    private static native void nativeCheatAction(int generation, int action, int value);
    private static native void nativeCombatConfirm(int generation);
    private static native void nativeArmyAction(int generation, int action);
    /** Startup work done so far (files opened), and whether the first screen is up. */
    private static native int nativeLoadWork();
    private static native boolean nativeLoadReady();
    private static native void nativeMenuReady();
    private static native void nativeRequestGameSwitch();
    private static volatile WeakReference<GameActivity> currentActivity = new WeakReference<>(null);

    private static final int ESC = 0x01;
    private final Map<Integer, Runnable> keyReleases = new HashMap<>();
    private final Handler handler = new Handler(Looper.getMainLooper());
    private TouchLayer touch;
    private StylusInput stylus;
    /** Bumped when input is released. A native screen change does not bump it. */
    private int stylusContext;
    /** Bumped when the port UI scale is applied. */
    private long stylusLayoutEpoch;
    private Runnable cancelStylus;
    private TroopZones troopZones;
    private CombatOverlay combatOverlay;
    private ArmyActions armyActions;
    private ResourcePanel resourcePanel;
    private HardwareInput hardware;
    private android.app.AlertDialog gamepadHelp;
    private android.app.AlertDialog gameSwitchDialog;
    private android.app.AlertDialog cheatDialog;
    private android.app.AlertDialog startupDialog;
    /* The switch dialog's choice, opened when the engine has saved its profile and exits
       (onGameExit): another edition, or null for the launcher itself. */
    private volatile boolean switchRequested;
    private volatile String pendingSwitch;
    private volatile boolean exitOnlyRequested;
    /* The launcher's record of this start (folders, options, first frame, exit); null without the
       launcher's assets in the APK. */
    private Launch launch;
    /* The language the player picked in the launcher ("en", "ru", ...) for this activity's own words (hints,
       split zones, prompts); null when the launcher follows the system: then they follow the game's text, which
       is Russian in every supported release (gameWords()). */
    private static volatile String language;
    private Object backCallback;
    private boolean firstFrameShown;
    private final FirmwareGameState firmwareGameState = new FirmwareGameState();
    private boolean firmwareLoading = true;
    private int firmwareMode = FirmwareGameState.GAMEPLAY;

    /** Native screen/video notifications may arrive on the engine thread (all editions). */
    private static void onFirmwareGameState(boolean loading, int mode) {
        GameActivity activity = currentActivity.get();
        if (activity == null) return;
        activity.handler.post(() -> {
            if (currentActivity.get() != activity || activity.isDestroyed()) return;
            activity.firmwareLoading = loading;
            activity.firmwareMode = mode;
            if (activity.resumed) activity.firmwareGameState.update(activity, loading, mode);
        });
    }

    private float effectiveRenderScale = Float.NaN;
    private boolean renderScalePromptShown;
    private boolean startupFocusPending;
    private GestureProbe gestureProbe;
    /* Wi-Fi chips drop broadcast and multicast frames to save power unless an
       app holds this: the LAN game finds its sessions by UDP broadcast. */
    private android.net.wifi.WifiManager.MulticastLock lanLock;
    private SurfaceView surface;
    private FrameLayout game;
    private LinearLayout textPreview;
    private TextView textPreviewValue;
    private HorizontalScrollView textPreviewScroll;
    private Surface refreshSurface;
    /* All editions: the display-rate follower, the perf flag files and HyperOS diagnostics. */
    private PerfMonitor perf;
    private final int[] safeAreaCache = new int[6];
    private float frameRate = 60, refreshVote;
    private SharedPreferences preferences;
    private int pendingTouchHints;
    private boolean showingTouchHint;
    private TextView touchHintView;
    private FrameLayout touchHintHost;
    private boolean textEditing;
    private int textGeneration;
    private TextConnection textConnection;
    private String fieldText = "";
    private int fieldCaret;
    /* The loading screen over the black surface until the game shows its first screen. */
    private View loading;
    private ImageView loadingImage;
    private TextView loadingTitle, loadingText;
    private Bitmap startupArtwork;
    private long loadingStart;
    private int loadingExpected;
    private float loadingShown;
    private boolean nativeReady;
    private boolean resumed;
    /* DXVK keeps one surface for the activity's life: hidden from the game on pause, handed back on resume. */
    private String renderer = GLES;
    /** The DXVK runtime's folder of a shell build's start; no APK engine has the bridge: always null. */
    private File dxvkRuntime;
    /** The Mesa driver set of this start (VulkanDrivers.install) for "vulkan-turnip" / "vulkan-panvk"; else null. */
    private File vulkanDrivers;
    /** The native renderer of this start (android/render, every edition; nativeRenderer's modes):
     *  NATIVE_GLES or NATIVE_VULKAN (0 before chooseRenderer), with the folder of this edition's shader
     *  library Assets.shaders installed (null: none, OpenGL ES then translates the shaders on the device). */
    private static final int NATIVE_GLES = 3, NATIVE_VULKAN = 4;
    private int nativeBackend;
    private File shaderLibrary;
    private boolean surfaceHidden;
    private long launchStarted;
    private long launchDimStarted;
    private boolean launchDimming;
    private View launchCurtain;

    @Override protected void onCreate(Bundle state) {
        // Only a real launcher hand-over dims its window. Direct activity/shortcut starts are opaque.
        if (!getIntent().getBooleanExtra(LauncherHooks.EXTRA_HANDOVER, false))
            setTheme(getResources().getIdentifier("GameDirect", "style", getPackageName()));
        super.onCreate(state);
        /* The launcher's hand-over first, before any native code: this start's distribution, folders
           and options (PORT_* in the environment too) and its record. */
        launch = attachLauncher();
        language = launch != null ? launch.chosenLanguage() : null;
        long cutoff = getIntent().getLongExtra(LauncherHooks.EXTRA_MOD_CACHE_CUTOFF, System.currentTimeMillis());
        try {
            android.system.Os.setenv("HOMM5_MOD_CACHE_DIR", Textures.modCache(this).getAbsolutePath(), true);
            android.system.Os.setenv("HOMM5_MOD_CACHE_CUTOFF_MS", Long.toString(cutoff), true);
        } catch (android.system.ErrnoException e) {
            android.util.Log.w("HeroesV", "mod texture snapshot: " + e);
        }
        launchStarted = SystemClock.uptimeMillis();
        launchTiming("create");
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        /* Target SDK 36+: on Android 16+ the system's back is no onBackPressed() and no KEYCODE_BACK. */
        if (Build.VERSION.SDK_INT >= 33) {
            android.window.OnBackInvokedCallback back = this::back;
            backCallback = back;
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, back);
        }
        beginLaunchDimming();
        game = new FrameLayout(this);
        createLoading();
        loadingText.setText(text(T_PREPARING));
        coverLaunchDimming();
        setContentView(game);
        startLibrary(false);
    }

    private void startLibrary(boolean allowUnsupported) {
        if (isFinishing() || isDestroyed()) return;
        new Thread(() -> {
            try {
                launchTiming("library-begin");
                File originals = gameFolder();
                if (startupArtwork == null) {
                    Bitmap art = StartupArt.load(originals, gameEdition());
                    runOnUiThread(() -> {
                        if (loading == null || isFinishing() || isDestroyed()) return;
                        startupArtwork = art;
                        loadingImage.setImageBitmap(art);
                        loadingTitle.setVisibility(art != null ? View.GONE : View.VISIBLE);
                    });
                }
                Assets.verifyOriginals(this, originals, gameEdition(), allowUnsupported);
                NativeLibrary.load(this, Games.library(gameEdition()));
                launchTiming("library-ready");
                final File drivers = vulkanDriverSet();
                final File shaders = nativeShaders();
                runOnUiThread(() -> {
                    if (isFinishing() || isDestroyed()) return;
                    nativeReady = true;
                    vulkanDrivers = drivers;
                    chooseRenderer(null, shaders);
                    startGame();
                });
            } catch (Assets.UnsupportedOriginalException e) {
                android.util.Log.w("HeroesV", e.getMessage());
                runOnUiThread(() -> {
                    if (isFinishing() || isDestroyed()) return;
                    finishLaunchDimming("warning");
                    showStartupDialog(new android.app.AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert)
                        .setMessage(String.format(text(T_UNSUPPORTED_ORIGINAL), e.path,
                            Games.title(gameEdition()), Games.version(gameEdition())))
                        .setPositiveButton(text(T_LAUNCH_ANYWAY), (dialog, which) -> startLibrary(true))
                        .setNegativeButton(text(T_CANCEL), (dialog, which) -> toLauncher())
                        .setOnCancelListener(dialog -> toLauncher()));
                });
            } catch (java.io.IOException | UnsatisfiedLinkError e) {
                android.util.Log.e("HeroesV", "native library: " + e);
                runOnUiThread(() -> {
                    if (isFinishing() || isDestroyed()) return;
                    finishLaunchDimming("failure");
                    String reason = String.valueOf(e.getMessage() != null ? e.getMessage() : e);
                    if (launch != null) launch.failed(reason);
                    showStartupDialog(new android.app.AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert)
                        .setMessage(reason).setPositiveButton(android.R.string.ok, (dialog, which) -> toLauncher())
                        .setOnCancelListener(dialog -> toLauncher()));
                });
            }
        }, "native-library").start();
    }

    private Launch attachLauncher() {
        try {
            return Launch.attach(this);
        } catch (RuntimeException noLauncher) {
            android.util.Log.w("HeroesV", "launcher: " + noLauncher);
            return null;
        }
    }

    /** The launcher started this edition again while it runs (its icon, or a switch back to it): the
     *  game goes on, and this start, too, has long shown its first screen. */
    @Override protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        if (!firstFrameShown) return;
        Launch again = attachLauncher();
        if (again != null) {
            launch = again;
            launch.firstFrame(null);
        }
    }

    /** Leaves for the launcher, which shows this edition (and why it did not start, when it did not). */
    private void toLauncher() {
        finishLaunchDimming("launcher");
        Launch.openLauncher(this, gameEdition());
        finish();
    }

    /** Refuses this start before the engine runs: the reason goes to the launcher's card. */
    private void refuse(String reason) {
        android.util.Log.w("HeroesV", "start refused: " + reason);
        if (launch != null) launch.failed(reason);
        toLauncher();
    }

    /* ------------------------------------------------------------ renderer */

    /** The launcher's renderer for this start (port.json "renderers"): every edition renders with the
     *  native renderers only (nativeWanted; Heroes V and Hammers of Fate too since 2026-11-22). The DXVK
     *  branch (a DXVK mode with Android 11 and the APK's runtime, dxvkRuntime) is taken by no edition: no
     *  APK engine has the DXVK bridge (d3d9_dxvk.c) any more. */
    private void chooseRenderer(File runtime, File shaders) {
        String chosen = launch != null ? launch.renderer() : null;
        nativeBackend = nativeWanted(chosen);
        shaderLibrary = nativeBackend != 0 ? shaders : null;
        if (nativeBackend != 0 && shaders == null)
            android.util.Log.w("HeroesV", "native renderer: this APK has no shader library, OpenGL ES translates the shaders");
        boolean dxvk = nativeBackend == 0 && ("dxvk".equals(chosen) || "turnip".equals(chosen));
        renderer = dxvk && Build.VERSION.SDK_INT >= 30 && runtime != null ? chosen : GLES;
        dxvkRuntime = GLES.equals(renderer) ? null : runtime;
    }

    /** The native renderer of a start, every engine's only renderers (android/render): the launcher's
     *  "vulkan" mode, else OpenGL ES (also for a DXVK mode an older launcher saved). A renderer that cannot
     *  start, or whose GPU device is lost, stops the start (h5r_journal.c, the launcher's renderer failure
     *  policy): the launcher then offers the next renderer; no other one takes its place here. */
    private int nativeWanted(String chosen) {
        return "vulkan".equals(chosen) || VulkanDrivers.kind(chosen) != 0 ? NATIVE_VULKAN : NATIVE_GLES;
    }

    /** On the library thread: adrenotools, its hooks and the port's Turnip or PanVK when the launcher
     *  chose "vulkan-turnip" or "vulkan-panvk", installed from the APK's packed copy on the first such
     *  start of a build; with the player's own driver (PORT_TURNIP_DRIVER / PORT_PANVK_DRIVER, set by
     *  Launch.attach) only the loader. null: the system driver's mode, or the set could not be
     *  installed - the renderer then reports the missing driver as its start failure (never the
     *  system Vulkan driver in the Mesa driver's place, never OpenGL ES). */
    private File vulkanDriverSet() {
        String chosen = launch != null ? launch.renderer() : null;
        int kind = VulkanDrivers.kind(chosen);
        if (kind == 0) return null;
        String own = android.system.Os.getenv(kind == 1 ? "PORT_TURNIP_DRIVER" : "PORT_PANVK_DRIVER");
        try {
            return VulkanDrivers.install(this, chosen, own != null && !own.isEmpty());
        } catch (java.io.IOException | UnsatisfiedLinkError | SecurityException e) {
            android.util.Log.w("HeroesV", chosen + " driver set unavailable: " + e);
            return null;
        }
    }

    /** On the library thread: this edition's shader library when this start wants a native renderer
     *  (each engine reads its own: assets/shaders, shaders-vanilla, shaders-hof). */
    private File nativeShaders() {
        return nativeWanted(launch != null ? launch.renderer() : null) != 0 ? Assets.shaders(this, gameEdition()) : null;
    }

    /** The renderer as the frame monitor's start line names it (PerfMonitor). */
    private String rendererLabel() {
        int driver = VulkanDrivers.kind(launch != null ? launch.renderer() : null);
        return nativeBackend == NATIVE_VULKAN ? (driver == 1 ? "native-vulkan-turnip" : driver == 2 ? "native-vulkan-panvk" : "native-vulkan")
            : nativeBackend == NATIVE_GLES ? "native-gles" : renderer;
    }

    /** On the library thread: the DXVK runtime when the launcher chose a DXVK mode, installed from
     *  the APK's packed copy on the first such start of a build (DxvkRuntime); null otherwise or
     *  when it cannot be installed (OpenGL ES then renders, and the log says why). */
    private File dxvkRuntime() {
        /* The APK packs no DXVK (tools/build_game_apk.py DXVK_ONLY): a DXVK mode an older launcher
           saved renders with native OpenGL ES (nativeWanted). */
        return null;
    }

    /** android/dxvk/bridge_abi.h: HOMM5_RENDERER_GLES / _DXVK / _TURNIP. */
    private static int nativeMode(String mode) { return "dxvk".equals(mode) ? 1 : "turnip".equals(mode) ? 2 : 0; }

    /* A Vulkan swapchain (DXVK or the native Vulkan renderer) keeps the activity's one surface. */
    private boolean dxvkSurface() {
        return (!GLES.equals(renderer) || nativeBackend == NATIVE_VULKAN) && Build.VERSION.SDK_INT >= 30;
    }

    private void startGame() {
        currentActivity = new WeakReference<>(this);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (Build.VERSION.SDK_INT >= 28) {
            /* The picture covers the camera cutout too: without this a landscape window ends at it. */
            WindowManager.LayoutParams params = getWindow().getAttributes();
            params.layoutInDisplayCutoutMode = Build.VERSION.SDK_INT >= 30
                ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(params);
        }
        setVolumeControlStream(android.media.AudioManager.STREAM_MUSIC);
        hideSystemUi();
        game = new FrameLayout(this);
        game.setBackgroundColor(Color.BLACK);
        surface = new SurfaceView(this);
        /* DXVK keeps a presenter (swapchain) per window: one surface for the activity's life,
           hidden and handed back around onStop/onStart, never leaves one behind per Home press.
           setSurfaceLifecycle is Android 14 API: on 11-13 the surface follows visibility and the
           hide/show below hands the new one over (native Vulkan crashed at start there with
           NoSuchMethodError, Redmi Note 8 Pro / Android 11, 2026-11-21). */
        if (dxvkSurface() && Build.VERSION.SDK_INT >= 34)
            surface.setSurfaceLifecycle(SurfaceView.SURFACE_LIFECYCLE_FOLLOWS_ATTACHMENT);
        surface.getHolder().addCallback(this);
        game.addView(surface, new FrameLayout.LayoutParams(-1, -1));
        touch = new TouchLayer(this);
        stylus = StylusInput.attach(touch, new StylusBridge());
        // The transparent input view keeps keyboard focus without a framework border over the game.
        touch.setDefaultFocusHighlightEnabled(false);
        game.addView(touch, new FrameLayout.LayoutParams(-1, -1));
        troopZones = new TroopZones(this);
        game.addView(troopZones, new FrameLayout.LayoutParams(-1, -1));
        combatOverlay = new CombatOverlay(this, "ru".equals(cheatText("en", "ru")), GameActivity::nativeCombatConfirm);
        game.addView(combatOverlay, new FrameLayout.LayoutParams(-1, -1));
        PointerIcon invisible = PointerIcon.getSystemIcon(this, PointerIcon.TYPE_NULL);
        game.setPointerIcon(invisible);
        surface.setPointerIcon(invisible);
        touch.setPointerIcon(invisible);
        hardware = new HardwareInput();
        ((InputManager)getSystemService(Context.INPUT_SERVICE)).registerInputDeviceListener(hardware, handler);
        createTextPreview();
        createLoading();
        coverLaunchDimming();
        setContentView(game);

        preferences = getSharedPreferences(Games.preferences(gameEdition()), MODE_PRIVATE);
        armyActions = new ArmyActions(this, game, preferences, "ru".equals(cheatText("en", "ru")), GameActivity::nativeArmyAction);
        frameRate = savedFloat("fps_limit", 60);
        if (!Float.isFinite(frameRate) || frameRate < 10 || frameRate > 240) frameRate = 60;
        requestHighRefresh();
        File base = baseDir();
        gestureProbe = GestureProbe.register(this, touch, base);
        try {
            android.net.wifi.WifiManager wifi = (android.net.wifi.WifiManager) getApplicationContext()
                .getSystemService(Context.WIFI_SERVICE);
            if (wifi != null) {
                lanLock = wifi.createMulticastLock("HeroesV:lan");
                lanLock.setReferenceCounted(false);
            }
        } catch (RuntimeException e) {
            android.util.Log.w("HeroesV", "no Wi-Fi multicast lock: " + e);
        }
        File data = new File(base, Games.userdata(gameEdition()));
        data.mkdirs();
        try { Games.selectSingleProfile(data, gameEdition()); }
        catch (IOException e) { android.util.Log.w("HeroesV", "profile selection: " + e); }
        File gameDir = gameFolder();
        String conflict = new LauncherHooks().installationProblem(this, gameEdition(), PART_GAME, gameDir);
        if (conflict != null) { refuse(conflict); return; }
        if (gameDir == null || !Games.installed(gameDir, gameEdition())) {
            refuse(String.format(Locale.ROOT, text(T_FILES_MISSING), Games.title(gameEdition()),
                gameDir != null ? gameDir.getPath() : "?"));
            return;
        }
        if (!Assets.runtimeAvailable(this, base, gameEdition())) {
            refuse(text(T_RUNTIME_MISSING));
            return;
        }
        File images = Assets.images(this, base, gameEdition());
        File overlay = Assets.overlay(this, skipIntro(), gameEdition());
        if ("hof".equals(gameEdition())) Assets.mountHofUserMods(overlay, gameDir);
        File cache = new File(getCacheDir(), Games.cache(gameEdition()));
        cache.mkdirs();
        /* The saved scales seed the game's port variables before it registers them. */
        combatOverlay.setUiScale(savedFloat("ui_scale", 2));
        nativeUiScale(savedFloat("ui_scale", 2));
        // All editions default to full resolution. Old saved values have no user/auto provenance;
        // preserve them and offer the Turnip correction using the effective native profile value.
        nativeRenderScale(savedFloat("render_scale", 1.0f));
        nativeCameraSensitivity(savedFloat("camera_sensitivity", 1));
        /* MMH5.5's New Creature Framework patches exist for the 3.1 engine only (android/host/ncf.c). */
        if ("toe".equals(gameEdition())) nativeNewCreatureFramework(optionOn("new_creature_framework"));
        /* The frame rate combobox lists the display's own rates (port_settings.c). */
        nativeRefreshRates(displayRefreshRates());
        /* Tailscale/VPN players for the LAN search, used with the game's option (network.c). */
        nativeLanPeers(option("lan_peers"));
        /* So is the native renderer (android/render, every edition): Direct3D 9 straight on OpenGL ES
           or Vulkan, its shaders from the library the build translated from this edition's exe;
           Direct3DCreate9 starts it. */
        if (nativeBackend != 0) {
            if (nativeBackend == NATIVE_VULKAN) {
                LauncherHooks.vulkanRecoveryEnvironment(this);
                nativeVulkanDriver(VulkanDrivers.kind(launch != null ? launch.renderer() : null),
                    vulkanDrivers != null ? vulkanDrivers.getAbsolutePath() : null);
            }
            nativeRenderer(nativeBackend, shaderLibrary != null ? shaderLibrary.getAbsolutePath() : null,
                getCacheDir().getAbsolutePath());
            android.util.Log.i("HeroesV", "renderer " + rendererLabel());
        }
        /* So is the DXVK renderer (android/host/d3d9_dxvk.c): its libraries in the folder DxvkRuntime installed. */
        else if (!GLES.equals(renderer) && dxvkRuntime != null) {
            nativeRenderer(nativeMode(renderer), dxvkRuntime.getAbsolutePath(), getCacheDir().getAbsolutePath());
            android.util.Log.i("HeroesV", "renderer " + renderer);
        }
        android.util.Log.i("HeroesV", "game " + gameDir + ", images " + images + ", overlay " + overlay);
        /* The engine starts now: an earlier refusal of this edition's start no longer applies. Until
           this start shows its first screen (firstFrame), the icon opens the launcher: a start that
           crashes or hangs must not be repeated by every later tap on the icon. */
        if (launch != null) launch.starting();
        /* Every edition keeps its previous sessions' logs and how they ended, in its own userdata
           folder (the engine appends to this one: <userdata>/homm5.log). */
        SessionLog.begin(this, data);
        SessionLog.passport(this, gameEdition(), base, data, gameDir, rendererLabel(),
            launch != null ? launch.chosenLanguage() : null, optionOn("new_creature_framework"), skipIntro());
        /* Every edition's engine has the frame monitor (android/host/perf_diag.c). */
        perf = PerfMonitor.start(this, base, gameDir, rendererLabel(), new File(base, "verbose").exists());
        if (resumed) perf.resume();
        launchTiming("native-start");
        nativeStart(gameDir.getAbsolutePath(), data.getAbsolutePath(), images.getAbsolutePath(),
                overlay != null ? overlay.getAbsolutePath() : null, cache.getAbsolutePath(), 0, 0,
                new File(base, "verbose").exists());
        launchTiming("native-start-return");
        nativePause(!resumed);
        if (resumed && lanLock != null && !lanLock.isHeld()) lanLock.acquire();
        startLoading();
    }

    /** /sdcard/HeroesV (port.json "app.storage"): the editions' userdata, development copies, flag files. */
    static File baseDir() { return new File(Environment.getExternalStorageDirectory(), "HeroesV"); }

    /** The edition's game folder: a tool's own (am start ... --es game PATH), else the launcher's part
     *  "game" (the player's choice, or port.json's default /sdcard/HeroesV/game[-edition]). */
    private File gameFolder() {
        String extra = getIntent().getStringExtra(EXTRA_GAME);
        if (extra != null && Games.installed(new File(extra), gameEdition())) return new File(extra);
        File chosen = launch != null ? launch.folder(PART_GAME) : null;
        return chosen != null ? chosen : new File(baseDir(), Games.pathKey(gameEdition()));
    }

    /** port.json's options as the player set them in the launcher. */
    private String option(String key) {
        String value = launch != null ? launch.option(key) : null;
        return value != null ? value.trim() : "";
    }

    private boolean optionOn(String key) { return "1".equals(option(key)) || "true".equals(option(key)); }

    /** "Skip the opening videos" of this edition's card (on by default, as before the launcher). */
    private boolean skipIntro() { return launch == null || launch.skipIntro(); }

    private float savedFloat(String key, float fallback) {
        try { return preferences.getFloat(key, fallback); }
        catch (ClassCastException ignored) { return fallback; }
    }

    /** Native settings report the effective profile value, which can override Java's startup seed. */
    private void renderScaleChanged(float value) {
        runOnUiThread(() -> {
            if (currentActivity.get() != this) return;
            effectiveRenderScale = value;
            offerRenderScaleRestore();
        });
    }

    static boolean shouldOfferRenderScaleRestore(boolean vulkan, int driver, float scale) {
        return vulkan && driver == 1 && Float.isFinite(scale) && scale > 0 && scale < 1.0f;
    }

    private void offerRenderScaleRestore() {
        if (!firstFrameShown || renderScalePromptShown || isFinishing() || isDestroyed()) return;
        // Recorded A650/Turnip battle terrain corruption at 0.8/0.9; 1.0 is correct.
        if (!shouldOfferRenderScaleRestore(nativeBackend == NATIVE_VULKAN,
                VulkanDrivers.kind(launch != null ? launch.renderer() : null), effectiveRenderScale)) return;
        renderScalePromptShown = true;
        showStartupDialog(new android.app.AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert)
            .setTitle(text(T_RENDER_SCALE))
            .setMessage(text(T_TURNIP_SCALE))
            .setPositiveButton(text(T_RESTORE_SCALE), (dialog, which) -> {
                preferences.edit().putFloat("render_scale", 1.0f).apply();
                effectiveRenderScale = 1.0f;
                nativeRestoreRenderScale();
            })
            .setNegativeButton(text(T_KEEP_SCALE), null));
    }

    /* Refresh rates of the display's modes at its current resolution. */
    private float[] displayRefreshRates() {
        Display display = getWindowManager().getDefaultDisplay();
        Display.Mode current = display != null ? display.getMode() : null;
        Display.Mode[] modes = display != null ? display.getSupportedModes() : null;
        if (current == null || modes == null) return new float[0];
        float[] rates = new float[modes.length];
        int count = 0;
        for (Display.Mode mode : modes)
            if (mode != null && mode.getPhysicalWidth() == current.getPhysicalWidth()
                    && mode.getPhysicalHeight() == current.getPhysicalHeight() && Float.isFinite(mode.getRefreshRate()))
                rates[count++] = mode.getRefreshRate();
        return java.util.Arrays.copyOf(rates, count);
    }

    private int dp(float value) { return Math.round(value * getResources().getDisplayMetrics().density); }

    private void pulseKey(int code) {
        Runnable previous = keyReleases.remove(code);
        if (previous != null) touch.removeCallbacks(previous);
        else nativeKey(code, true);
        Runnable release = () -> { nativeKey(code, false); keyReleases.remove(code); };
        keyReleases.put(code, release);
        touch.postDelayed(release, 100);
    }

    private void hideSystemUi() {
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN);
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) { hideSystemUi(); requestHighRefresh(); restoreStartupFocus(); }
        else if (touch != null) releaseAll();
        if (perf != null) perf.focus(hasFocus);
    }

    private static int chooseRefreshMode(Display.Mode current, Display.Mode[] modes, float fps) {
        if (current == null || modes == null || current.getPhysicalWidth() <= 0 || current.getPhysicalHeight() <= 0
                || !Float.isFinite(fps) || fps < 10 || fps > 240) return 0;
        int chosen = 0;
        float best = Float.POSITIVE_INFINITY;
        for (Display.Mode mode : modes) {
            if (mode == null || mode.getModeId() <= 0 || mode.getPhysicalWidth() != current.getPhysicalWidth()
                    || mode.getPhysicalHeight() != current.getPhysicalHeight()) continue;
            float rate = mode.getRefreshRate();
            if (!Float.isFinite(rate) || rate < fps - .6f || rate > 240.6f) continue;
            int multiple = Math.max(1, Math.round(rate / fps));
            boolean even = Math.abs(rate - fps * multiple) <= .6f * multiple;
            // Even cadence first, then the lowest refresh: 30 uses 60/2 rather than 90/3 or 120/4.
            float score = (even ? 0 : 1000) + rate;
            if (score < best || (score == best && mode.getModeId() == current.getModeId())) {
                chosen = mode.getModeId();
                best = score;
            }
        }
        return chosen;
    }

    private void requestHighRefresh() {
        if (surface == null) return;
        Surface target = surface.getHolder().getSurface();
        if (target == null || !target.isValid()) return;
        Display display = surface.getDisplay();
        if (display == null) return;
        int mode = chooseRefreshMode(display.getMode(), display.getSupportedModes(), frameRate);
        if (perf != null) {
            if (perf.noPreferredMode()) mode = 0;     /* A/B flag file no-preferred-mode: the vote alone */
            perf.requested(display, mode, frameRate);
        }
        WindowManager.LayoutParams params = getWindow().getAttributes();
        if (params.preferredDisplayModeId != mode) {
            params.preferredDisplayModeId = mode;
            getWindow().setAttributes(params);
        }
        if (Build.VERSION.SDK_INT >= 30 && (refreshSurface != target || refreshVote != frameRate)) {
            try {
                if (Build.VERSION.SDK_INT >= 31)
                    target.setFrameRate(frameRate, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE, Surface.CHANGE_FRAME_RATE_ONLY_IF_SEAMLESS);
                else target.setFrameRate(frameRate, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
                refreshSurface = target;
                refreshVote = frameRate;
            } catch (IllegalArgumentException ignored) { /* The surface can disappear during a lifecycle callback. */ }
        }
    }

    /* The game's options page and profile own these values (port_settings.c);
     * they are kept here as the next start's seeds. */
    private static void onPortSetting(int which, float value) {
        GameActivity activity = currentActivity.get();
        if (activity == null || !Float.isFinite(value)) return;
        if (which == 4) {
            activity.runOnUiThread(() -> {
                if (currentActivity.get() == activity && activity.armyActions != null)
                    activity.armyActions.setEnabled(value >= .5f);
            });
            return;
        }
        String key = which == 0 ? "ui_scale" : which == 1 ? "render_scale" : which == 2 ? "camera_sensitivity"
                : which == 3 ? "fps_limit" : null;
        if (key == null || which == 3 && (value < 10 || value > 240)) return;
        activity.preferences.edit().putFloat(key, value).apply();
        if (which == 1) activity.renderScaleChanged(value);
        if (which == 3) activity.runOnUiThread(() -> {
            if (currentActivity.get() != activity || value < 10 || value > 240) return;
            activity.frameRate = value;
            activity.requestHighRefresh();
        });
        if (which == 0) activity.runOnUiThread(() -> {
            if (currentActivity.get() != activity) return;
            activity.stylusLayoutEpoch++;
            if (activity.cancelStylus != null) activity.cancelStylus.run();
            if (activity.combatOverlay != null) activity.combatOverlay.setUiScale(value);
        });
    }

    /* Developer preview: no saved seeds or render-scale suggestion dialog. */
    private static void onPortSettingPreview(int which, float value) {
        GameActivity activity = currentActivity.get();
        if (activity == null || !Float.isFinite(value)) return;
        if (which == 4) {
            activity.runOnUiThread(() -> {
                if (currentActivity.get() == activity && activity.armyActions != null)
                    activity.armyActions.setEnabled(value >= .5f);
            });
            return;
        }
        String key = which == 0 ? "ui_scale" : which == 1 ? "render_scale" : which == 2 ? "camera_sensitivity"
                : which == 3 ? "fps_limit" : null;
        if (key == null || which == 3 && (value < 10 || value > 240)) return;
        if (which == 3) activity.runOnUiThread(() -> {
            if (currentActivity.get() != activity || value < 10 || value > 240) return;
            activity.frameRate = value;
            activity.requestHighRefresh();
        });
        if (which == 0) activity.runOnUiThread(() -> {
            if (currentActivity.get() != activity) return;
            activity.stylusLayoutEpoch++;
            if (activity.cancelStylus != null) activity.cancelStylus.run();
            if (activity.combatOverlay != null) activity.combatOverlay.setUiScale(value);
        });
    }

    /* The native exit has saved the profile (android_main.c calls this on the game thread right
       before exit()): the launcher opens in its own process, and starts the edition chosen in the
       switch dialog. The engine ends this process itself, so Android records its own exit status
       for SessionLog. */
    private static void onGameExit() {
        GameActivity activity = currentActivity.get();
        if (activity != null) {
            // The engine has already saved and will exit this process normally.
            if (activity.exitOnlyRequested) {
                // Both activities share the launcher's task and affinity, across processes.
                // Finish them synchronously before native exit terminates this thread.
                activity.finishAffinity();
                return;
            }
            String next = activity.switchRequested ? activity.pendingSwitch : null;
            if (activity.launch != null) activity.launch.exiting(0, next);
            else Launch.openLauncher(activity, next != null ? next : activity.gameEdition(), next != null);
        }
    }

    private static void onSwitchGame() {
        GameActivity activity = currentActivity.get();
        if (activity != null) activity.runOnUiThread(() -> {
            if (currentActivity.get() == activity) activity.showGameSwitch();
        });
    }

    /** The editions that can start now: their files in place (the launcher's state) and their
     *  engine, images and overlay in this build. */
    private java.util.List<String> readyGames() {
        java.util.List<String> ready = new java.util.ArrayList<>(), found;
        try {
            found = Launch.ready(this);
        } catch (RuntimeException e) {
            android.util.Log.w("HeroesV", "ready games: " + e);
            found = java.util.Collections.emptyList();
        }
        File base = baseDir();
        for (String id : found) if (Games.valid(id) && Assets.runtimeAvailable(this, base, id)) ready.add(id);
        return ready;
    }

    private void showGameSwitch() {
        if (isFinishing() || isDestroyed() || gameSwitchDialog != null || switchRequested) return;
        releaseAll();
        java.util.List<String> installed = readyGames();
        installed.remove(gameEdition());
        String[] titles = new String[installed.size()];
        for (int i = 0; i < titles.length; ++i) titles[i] = Games.title(installed.get(i));
        gameSwitchDialog = new android.app.AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert)
                .setTitle(text(T_SWITCH_GAME))
                .setItems(titles, (dialog, which) -> switchToGame(installed.get(which)))
                .setNeutralButton(text(T_OPEN_LAUNCHER), (dialog, which) -> switchToGame(null))
                .setPositiveButton(russianWords() ? "Выход" : "Exit", (dialog, which) -> exitGame())
                .setNegativeButton(text(T_CANCEL), null)
                .create();
        gameSwitchDialog.setOnDismissListener(dialog -> {
            gameSwitchDialog = null;
            hideSystemUi();
            touch.requestFocus();
        });
        gameSwitchDialog.show();
    }

    private void exitGame() {
        if (switchRequested) return;
        exitOnlyRequested = true;
        pendingSwitch = null;
        switchRequested = true;
        nativeRequestGameSwitch();
    }

    /** edition: another edition to start, or null for the launcher itself. */
    private void switchToGame(String edition) {
        if (switchRequested || gameEdition().equals(edition)) return;
        // Its files or this build may have changed since the list was shown.
        if (edition != null && !readyGames().contains(edition)) return;
        // The engine saves its profile and closes before onGameExit opens the launcher, which
        // records and starts the choice (Launch.exiting).
        pendingSwitch = edition;
        switchRequested = true;
        nativeRequestGameSwitch();
    }

    /** "Back" is the game's own Escape: its menu and its dialogs' cancel. Before the engine runs it
     *  leads back to the launcher. */
    private void back() {
        finishLaunchDimming("back");
        if (!nativeReady) { toLauncher(); return; }
        releaseAll();
        pulseKey(ESC);
    }

    /** Android before 16, or predictive back turned off: the old path. */
    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() { back(); }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        refreshSurface = null;
        if (perf != null) perf.surface("created");
        requestHighRefresh();
        surfaceHidden = false;
        nativeSurface(holder.getSurface());
    }
    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        requestHighRefresh();
        if (nativeReady) nativeSurfaceChanged();       // the renderer asks for the window's size again
    }
    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        refreshSurface = null;
        if (perf != null) perf.surface("destroyed");
        releaseAll();
        if (!surfaceHidden) nativeSurface(null);
        surfaceHidden = false;
    }

    /* DXVK modes: the game is told the surface is gone when the activity pauses, while its window is
       still on screen, and waits in its present as without a surface; it gets the same window back on
       resume, or the new one in surfaceCreated. Waiting for onStop or surfaceDestroyed was too late:
       on Home the window is already invisible then, a DXVK present into it never got a buffer back,
       and the game stayed black after resume (Hammers of Fate, the Adreno 650 test phone, 2026-11-15). */
    private void hideDxvkSurface() {
        if (nativeReady && surface != null && dxvkSurface() && !surfaceHidden) {
            surfaceHidden = true;
            nativeSurface(null);
        }
    }

    private void showDxvkSurface() {
        if (surfaceHidden && surface != null && surface.getHolder().getSurface().isValid()) {
            surfaceHidden = false;
            nativeSurface(surface.getHolder().getSurface());
        }
    }

    @Override protected void onStop() {
        hideDxvkSurface();
        super.onStop();
    }

    @Override protected void onPause() {
        finishLaunchDimming("pause");
        resumed = false;
        if (combatOverlay != null) combatOverlay.setRunning(false);
        if (cheatDialog != null) cheatDialog.dismiss();
        releaseAll();
        if (nativeReady) nativePause(true);
        hideDxvkSurface();
        if (lanLock != null && lanLock.isHeld()) lanLock.release();
        if (perf != null) perf.pause();
        super.onPause();
    }

    @Override public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        if (perf != null) perf.trim(level);
    }

    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        firmwareGameState.update(this, firmwareLoading, firmwareMode);
        if (combatOverlay != null) combatOverlay.setRunning(true);
        if (nativeReady) nativePause(false);
        showDxvkSurface();
        showNextTouchHint();
        requestHighRefresh();
        if (lanLock != null && !lanLock.isHeld()) lanLock.acquire();
        if (perf != null) perf.resume();
    }

    @Override protected void onDestroy() {
        finishLaunchDimming("destroy");
        if (perf != null) perf.destroy();
        releaseAll();
        if (hardware != null) ((InputManager)getSystemService(Context.INPUT_SERVICE)).unregisterInputDeviceListener(hardware);
        if (gamepadHelp != null) gamepadHelp.dismiss();
        if (gameSwitchDialog != null) gameSwitchDialog.dismiss();
        if (cheatDialog != null) cheatDialog.dismiss();
        if (startupDialog != null) startupDialog.dismiss();
        if (armyActions != null) armyActions.close();
        if (Build.VERSION.SDK_INT >= 33 && backCallback != null)
            getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback((android.window.OnBackInvokedCallback) backCallback);
        handler.removeCallbacksAndMessages(null);
        if (gestureProbe != null) unregisterReceiver(gestureProbe);
        if (lanLock != null && lanLock.isHeld()) lanLock.release();
        if (currentActivity.get() == this) currentActivity.clear();
        super.onDestroy();
    }

    /* The original black ScreenFadeWnd applies alpha 0,9,...,252 at 10 ms intervals. The
       compositor dims the actual launcher/home behind this window while the library worker and
       engine start independently. API 26 cannot combine translucency with sensorLandscape; its
       orientation-safe theme uses a window-enter animation over the same black curtain. */
    private void beginLaunchDimming() {
        if (!getIntent().getBooleanExtra(LauncherHooks.EXTRA_HANDOVER, false)) return;
        launchDimming = true;
        launchDimStarted = SystemClock.uptimeMillis();
        if (Build.VERSION.SDK_INT >= 27) {
            WindowManager.LayoutParams params = getWindow().getAttributes();
            params.alpha = 0.01f;
            params.dimAmount = 0f;
            params.flags |= WindowManager.LayoutParams.FLAG_DIM_BEHIND;
            getWindow().setAttributes(params);
        }
        launchTiming("dim-begin");
        handler.post(launchDimTick);
    }

    private void coverLaunchDimming() {
        if (!launchDimming) return;
        launchCurtain = new View(this);
        launchCurtain.setBackgroundColor(Color.BLACK);
        launchCurtain.setClickable(true);
        game.addView(launchCurtain, new FrameLayout.LayoutParams(-1, -1));
    }

    private void finishLaunchDimming(String reason) {
        if (!launchDimming) return;
        launchDimming = false;
        handler.removeCallbacks(launchDimTick);
        WindowManager.LayoutParams params = getWindow().getAttributes();
        params.alpha = 1f;
        params.dimAmount = 0f;
        params.flags &= ~WindowManager.LayoutParams.FLAG_DIM_BEHIND;
        getWindow().setAttributes(params);
        if (launchCurtain != null) game.removeView(launchCurtain);
        launchCurtain = null;
        if (Build.VERSION.SDK_INT >= 30) setTranslucent(false);
        launchTiming("dim-end-" + reason);
    }

    private final Runnable launchDimTick = new Runnable() {
        @Override public void run() {
            if (!launchDimming) return;
            long elapsed = Math.max(0, SystemClock.uptimeMillis() - launchDimStarted);
            if (elapsed >= 290) { finishLaunchDimming("complete"); return; }
            if (Build.VERSION.SDK_INT >= 27) {
                WindowManager.LayoutParams params = getWindow().getAttributes();
                params.dimAmount = Math.min(28, elapsed / 10) * 9 / 255f;
                getWindow().setAttributes(params);
            }
            handler.postAtTime(this, launchDimStarted + (elapsed / 10 + 1) * 10);
        }
    };

    private void launchTiming(String event) {
        long now = SystemClock.uptimeMillis();
        android.util.Log.i("HeroesV", "launch timing " + gameEdition() + " " + event
                + " uptime_ms=" + now + " elapsed_ms=" + (now - launchStarted));
    }

    /* ------------------------------------------------------------ loading */

    private void createLoading() {
        FrameLayout box = new FrameLayout(this);
        box.setBackgroundColor(Color.BLACK);
        box.setClickable(true);
        loadingImage = new ImageView(this);
        loadingImage.setScaleType(ImageView.ScaleType.FIT_CENTER);
        loadingImage.setImageBitmap(startupArtwork);
        // FIT_CENTER centers the drawable. Center gravity would shift this MATCH_PARENT view
        // upward by the asymmetric margins (and clip the original artwork's top edge).
        FrameLayout.LayoutParams picture = new FrameLayout.LayoutParams(-1, -1, Gravity.TOP | Gravity.LEFT);
        picture.setMargins(dp(16), dp(12), dp(16), dp(56));
        box.addView(loadingImage, picture);
        loadingTitle = new TextView(this);
        loadingTitle.setText(Games.title(gameEdition()));
        loadingTitle.setTextColor(Color.rgb(235, 203, 127));
        loadingTitle.setTextSize(28);
        loadingTitle.setGravity(Gravity.CENTER);
        loadingTitle.setVisibility(startupArtwork != null ? View.GONE : View.VISIBLE);
        box.addView(loadingTitle, new FrameLayout.LayoutParams(-1, -2, Gravity.CENTER));
        loadingText = new TextView(this);
        loadingText.setText(text(T_PREPARING));
        loadingText.setTextColor(Color.rgb(235, 203, 127));
        loadingText.setTextSize(15);
        loadingText.setGravity(Gravity.CENTER);
        loadingText.setPadding(dp(24), dp(8), dp(24), dp(16));
        box.addView(loadingText, new FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM));
        loading = box;
        game.addView(loading, new FrameLayout.LayoutParams(-1, -1));
    }

    /* The work of a start is calibrated by the previous one (files the game
     * opened until its first screen): the bar is a fraction of that. */
    private void startLoading() {
        firmwareLoading = true;
        firmwareGameState.update(this, true, FirmwareGameState.GAMEPLAY);
        loadingStart = System.currentTimeMillis();
        loadingExpected = Math.max(200, preferences.getInt("startup_work", 2600));
        handler.post(loadingTick);
    }

    private void offerModTextures() {
        if (getIntent().getBooleanExtra(LauncherHooks.EXTRA_HANDOVER, false)) return;
        File folder = gameFolder();
        new Thread(() -> {
            if (launch != null && !launch.mightNeedTextureConversion()) return;
            java.util.List<org.homm5.port.launcher.TextureBackend.Mod> mods = Textures.pendingMods(this, gameEdition(), folder);
            mods.removeIf(mod -> mod.offered);
            if (mods.isEmpty()) return;
            Textures.markMods(this, mods, false);
            handler.post(() -> {
                if (isFinishing() || isDestroyed()) return;
                String hint = russianWords() ? "Текстуры новых модов можно сконвертировать в лаунчере."
                    : "de".equals(language) ? "Neue Mod-Texturen lassen sich im Launcher konvertieren."
                    : "pl".equals(language) ? "Nowe tekstury modów możesz przekonwertować w launcherze."
                    : "You can convert new mod textures in the launcher.";
                android.widget.Toast.makeText(this, hint, android.widget.Toast.LENGTH_LONG).show();
            });
        }, "mod-texture-offer").start();
    }

    private final Runnable loadingTick = new Runnable() {
        @Override public void run() {
            if (loading == null) return;
            boolean ready = nativeLoadReady();
            int work = nativeLoadWork();
            float target = ready ? 1f : Math.min(0.97f, work / (float) loadingExpected);
            /* Ease the status percentage; time alone keeps it alive between bursts of file work. */
            float elapsed = (System.currentTimeMillis() - loadingStart) / 1000f;
            target = Math.max(target, Math.min(0.3f, elapsed / 60f));
            loadingShown += (target - loadingShown) * (ready ? 1f : 0.35f);
            loadingText.setText(String.format(Locale.getDefault(), "%s  %d%%", text(T_LOADING), Math.round(loadingShown * 100)));
            if (ready) {
                /* This build's start of this edition reached its first screen: the icon may go
                   straight into the game again (port.json "autoLaunch"); an update notice shows once. */
                firstFrameShown = true;
                firmwareLoading = false;
                firmwareGameState.update(GameActivity.this, false, firmwareMode);
                if (launch != null) launch.firstFrame(game);
                offerModTextures();
                if (work > 50) preferences.edit().putInt("startup_work", work).apply();
                View done = loading;
                loading = null;
                done.animate().alpha(0f).setDuration(350).setListener(new AnimatorListenerAdapter() {
                    @Override public void onAnimationEnd(Animator animation) {
                        game.removeView(done);
                        loadingImage.setImageDrawable(null);
                        startupArtwork = null;
                        startupFocusPending = true;
                        restoreStartupFocus();
                        nativeMenuReady();
                        offerRenderScaleRestore();
                        if (armyActions != null) armyActions.offerForMouse();
                    }
                });
                return;
            }
            handler.postDelayed(this, 100);
        }
    };

    /* The first keyboard key must reach the game's pre-IME route, not just move Android focus
       from its startup container. Defer this one startup request while another window owns focus;
       ordinary later focus changes must not steal focus from Android controls or dialogs. */
    private void restoreStartupFocus() {
        if (!startupFocusPending || touch == null || !hasWindowFocus() || isFinishing() || isDestroyed()) return;
        if (touch.requestFocus()) startupFocusPending = false;
    }

    private static final int T_LOADING = 0, T_SWITCH_GAME = 1, T_OPEN_LAUNCHER = 2, T_CANCEL = 3, T_CURRENT_GAME = 4,
        T_PREPARING = 5, T_FILES_MISSING = 6, T_RUNTIME_MISSING = 7, T_UNSUPPORTED_ORIGINAL = 8, T_LAUNCH_ANYWAY = 9,
        T_RENDER_SCALE = 10, T_TURNIP_SCALE = 11, T_RESTORE_SCALE = 12, T_KEEP_SCALE = 13;
    /** Called by the engine's native income row; follows the launcher selection,
     * including the same Russian default and uk/be grouping as other port words. */
    public static String resourceIncomeLabel() {
        if ("de".equals(language)) return "Einkommen pro Tag";
        if ("pl".equals(language)) return "Dochód dzienny";
        return russianWords() ? "Доход в день" : "Income per day";
    }

    /** Whether this activity's words (prompts, hints over the game) are Russian: the language the player picked
     *  in the launcher, else the game's own text language, Russian in the supported releases — a player on an
     *  English phone reads Russian menus and should not get English hints over them. */
    static boolean russianWords() {
        String lang = language != null ? language : "ru";
        return "ru".equals(lang) || "uk".equals(lang) || "be".equals(lang);
    }

    /** This activity's words in the player's launcher language, else the game's (Russian or English). */
    private static String text(int id) {
        boolean ru = russianWords();
        switch (id) {
        case T_LOADING: return ru ? "Загрузка" : "Loading";
        case T_SWITCH_GAME: return ru ? "Сменить игру" : "Switch game";
        case T_OPEN_LAUNCHER: return ru ? "Открыть лаунчер" : "Open launcher";
        case T_CANCEL: return ru ? "Отмена" : "Cancel";
        case T_CURRENT_GAME: return ru ? " (текущая)" : " (current)";
        case T_PREPARING: return ru ? "Подготовка игры…" : "Preparing game…";
        case T_FILES_MISSING: return ru ? "%1$s: в папке %2$s нет файлов игры — выберите папку или архив игры в лаунчере."
                                        : "%1$s: the game's files are not in %2$s; choose the game's folder or archive in the launcher.";
        case T_RUNTIME_MISSING: return ru ? "Эта игра недоступна в установленной сборке." : "This game is not available in the installed build.";
        case T_UNSUPPORTED_ORIGINAL: return ru ? "Файл %1$s не соответствует поддерживаемой версии %2$s %3$s. Можно попробовать запустить игру, но стабильность не гарантируется."
            : "File %1$s does not match the supported %2$s %3$s version. You can try launching the game, but stability is not guaranteed.";
        case T_LAUNCH_ANYWAY: return ru ? "Всё равно запустить" : "Launch anyway";
        case T_RENDER_SCALE: return ru ? "Масштаб рендеринга" : "Render scale";
        case T_TURNIP_SCALE: return ru ? "Для Mesa Turnip рекомендуется масштаб рендеринга 1.0, чтобы избежать возможных проблем с графикой в бою. Восстановить 1.0?"
            : "For Mesa Turnip, render scale 1.0 is recommended to avoid possible graphics problems in battle. Restore 1.0?";
        case T_RESTORE_SCALE: return ru ? "Восстановить 1.0" : "Restore 1.0";
        case T_KEEP_SCALE: return ru ? "Оставить текущий" : "Keep current";
        default: return "";
        }
    }

    private static String cheatText(String english, String russian) {
        return russianWords() ? russian : english;
    }

    private static String touchHintText(int id) {
        switch (id) {
        case 1: return cheatText("To cancel a selected spell or a creature's active ability, briefly tap anywhere with two fingers at the same time.",
                "Чтобы отменить выбранное заклинание или активный навык существа, коротко коснитесь любого места двумя пальцами одновременно.");
        case 2: return cheatText("The game console is enabled. Hold the gear button for cheats and the Console button. The adventure book also opens cheats; ~ on a keyboard opens or closes the console.",
                "Консоль игры включена. Удерживайте шестерёнку: откроются читы с кнопкой «Консоль». Книга приключений также открывает читы; клавиша ~ открывает или закрывает консоль.");
        case 3: return cheatText("To stop a moving hero, briefly tap anywhere with two fingers at the same time.",
                "Чтобы остановить движущегося героя, коротко коснитесь любого места двумя пальцами одновременно.");
        case 4: return cheatText("To restore the original camera view, briefly tap with three fingers at the same time. This also works during troop deployment, in battle and in towns.",
                "Чтобы вернуть исходный вид камеры, коротко коснитесь экрана тремя пальцами одновременно. Жест также работает при расстановке войск, в бою и в замке.");
        case 5: return cheatText("You can enable or disable battlefield order confirmation in Additional settings. When enabled, gestures select an action and a separate button confirms it.",
                "В дополнительных настройках можно включить или выключить подтверждение приказов на поле боя. При включении жесты выбирают действие, а отдельная кнопка подтверждает его.");
        default: return "";
        }
    }

    private static void showTouchHint(int id) {
        GameActivity activity = currentActivity.get();
        if (id < 0 || id > 5 || activity == null) return;
        activity.runOnUiThread(() -> {
            if (currentActivity.get() != activity || activity.isFinishing() || activity.isDestroyed()) return;
            if (id == 0) {
                File marker = new File(activity.getFilesDir(), "touch-hints-skipped");
                try {
                    if (!marker.createNewFile() && !marker.isFile()) throw new IOException("Hint marker is not a file");
                } catch (IOException | SecurityException error) {
                    android.widget.Toast.makeText(activity, cheatText("Could not save the hint setting.",
                            "Не удалось сохранить настройку подсказок."), android.widget.Toast.LENGTH_LONG).show();
                    return;
                }
                activity.showNextTouchHint();
                return;
            }
            activity.pendingTouchHints |= 1 << id;
            activity.showNextTouchHint();
        });
    }

    private void showNextTouchHint() {
        if (new File(getFilesDir(), "touch-hints-skipped").isFile()) {
            pendingTouchHints = 0;
            if (touchHintView != null) touchHintHost.removeView(touchHintView);
            touchHintView = null;
            touchHintHost = null;
            showingTouchHint = false;
            return;
        }
        if (showingTouchHint || pendingTouchHints == 0 || !resumed || !nativeReady || game == null
                || currentActivity.get() != this || isFinishing() || isDestroyed()) return;
        int id = 0;
        while (pendingTouchHints != 0) {
            id = Integer.numberOfTrailingZeros(pendingTouchHints);
            pendingTouchHints &= ~(1 << id);
            try {
                if (new File(getFilesDir(), "touch-hint-" + id + "-shown").createNewFile()) break;
            } catch (IOException | SecurityException error) {
                android.util.Log.w("HeroesV", "Could not save touch hint state", error);
            }
            id = 0;
        }
        if (id == 0) return;
        TextView hint = new TextView(this);
        hint.setText(touchHintText(id));
        hint.setTextColor(Color.WHITE);
        hint.setTextSize(16);
        hint.setPadding(dp(16), dp(12), dp(16), dp(12));
        hint.setBackgroundColor(0xE0202020);
        hint.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        FrameLayout host = game;
        FrameLayout.LayoutParams layout = new FrameLayout.LayoutParams(-1, -2, Gravity.TOP);
        layout.setMargins(dp(24), dp(24), dp(24), 0);
        host.addView(hint, layout);
        touchHintView = hint;
        touchHintHost = host;
        showingTouchHint = true;
        handler.postDelayed(() -> {
            host.removeView(hint);
            touchHintView = null;
            touchHintHost = null;
            showingTouchHint = false;
            showNextTouchHint();
        }, 8000);
    }

    private static void onCheats(int generation, int state) {
        GameActivity activity = currentActivity.get();
        if (activity != null) activity.runOnUiThread(() -> {
            if (currentActivity.get() == activity && activity.resumed && activity.nativeReady
                    && !activity.isFinishing() && !activity.isDestroyed()) activity.showCheats(generation, state);
        });
    }

    private static void onCombatOverlay(int generation, int hintEpoch, int hintKind) {
        GameActivity activity = currentActivity.get();
        if (activity != null) activity.runOnUiThread(() -> {
            if (currentActivity.get() == activity && activity.combatOverlay != null
                    && !activity.isFinishing() && !activity.isDestroyed())
                activity.combatOverlay.update(generation, hintEpoch, hintKind);
        });
    }

    private void showCheatDialog(android.app.AlertDialog.Builder builder) {
        if (cheatDialog != null) cheatDialog.dismiss();
        releaseAll();
        cheatDialog = builder.setNegativeButton(text(T_CANCEL), null).create();
        cheatDialog.setOnDismissListener(dialog -> {
            if (cheatDialog != dialog) return;
            cheatDialog = null;
            hideSystemUi();
            touch.requestFocus();
        });
        cheatDialog.show();
    }

    private android.app.AlertDialog.Builder cheatBuilder(String title) {
        return new android.app.AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert).setTitle(title)
                .setNeutralButton(cheatText("Console", "Консоль"), (dialog, which) -> nativeHardwareKey(0xC0, true));
    }

    private void confirmCheat(int generation, int action, int value, String message) {
        showCheatDialog(cheatBuilder(cheatText("Game cheats", "Читы игры")).setMessage(message)
                .setPositiveButton(cheatText("Apply", "Применить"),
                        (dialog, which) -> nativeCheatAction(generation, action, value)));
    }

    private void showCheats(int generation, int state) {
        String title = cheatText("Game cheats", "Читы игры");
        if (state >= 2) {
            String message = state == 3 ? cheatText("Done", "Готово") : state == 2
                    ? cheatText("Cheats are available in single player. They could not be enabled for this map.",
                            "Читы доступны в одиночной игре. Для этой карты включить их не удалось.")
                    : cheatText("Select your hero on the adventure map and wait for your turn.",
                            "Выберите своего героя на карте приключений и дождитесь своего хода.");
            android.widget.Toast.makeText(this, message, android.widget.Toast.LENGTH_LONG).show();
            return;
        }
        if (state == 0) {
            showCheatDialog(cheatBuilder(title)
                    .setMessage(cheatText("Enable cheats for the current map?", "Включить читы для текущей карты?"))
                    .setPositiveButton(cheatText("Enable", "Включить"),
                            (dialog, which) -> nativeCheatAction(generation, 0, 0)));
            return;
        }
        String[] items = {
            cheatText("Set 100,000 gold and 100 of each resource", "Задать 100 000 золота и по 100 ресурсов"),
            cheatText("Set gold…", "Задать золото…"),
            cheatText("Add hero experience…", "Добавить герою опыт…"),
            cheatText("Give the hero all spells", "Дать герою все заклинания"),
            cheatText("Set hero luck and morale to 5", "Удача и мораль героя: 5"),
            cheatText("Replace hero army…", "Заменить армию героя…"),
            cheatText("Improve hero skill…", "Повысить навык героя…"),
            cheatText("Reveal / hide fog of war", "Показать / скрыть туман войны"),
            cheatText("Clear gold and resources…", "Обнулить золото и ресурсы…")
        };
        showCheatDialog(cheatBuilder(title).setItems(items, (dialog, which) -> {
            int action = which + 1;
            if (action == 2 || action == 3 || action == 6 || action == 7) showCheatOptions(generation, action, 0);
            else if (action == 1 || action == 9) confirmCheat(generation, action, 0,
                    items[which] + cheatText("? This replaces your current stockpile.", "? Текущие запасы будут заменены."));
            else nativeCheatAction(generation, action, 0);
        }));
    }

    private void showCheatOptions(int generation, int action, int town) {
        String title;
        String[] items;
        if (action == 2 || action == 3) {
            title = action == 2 ? cheatText("Gold (other resources become zero)", "Золото (остальные ресурсы обнулятся)")
                    : cheatText("Experience for the selected hero", "Опыт выбранному герою");
            items = action == 2 ? new String[]{"10 000", "100 000", "1 000 000"} : new String[]{"1 000", "10 000", "100 000"};
        } else if (action == 7) {
            title = cheatText("Improve skill by one rank", "Повысить навык на одну ступень");
            items = new String[]{cheatText("Logistics", "Логистика"), cheatText("War machines", "Управление машинами"),
                cheatText("Enlightenment", "Образование"), cheatText("Leadership", "Лидерство"), cheatText("Luck", "Удача"),
                cheatText("Attack", "Нападение"), cheatText("Defense", "Защита"), cheatText("Sorcery", "Чародейство"),
                cheatText("Destructive magic", "Магия Хаоса"), cheatText("Dark magic", "Магия Тьмы"),
                cheatText("Light magic", "Магия Света"), cheatText("Summoning magic", "Магия Призыва")};
        } else if (town == 0) {
            title = cheatText("Army faction", "Фракция армии");
            items = java.util.Arrays.copyOf(new String[]{cheatText("Haven", "Орден Порядка"), cheatText("Sylvan", "Лесной Союз"),
                cheatText("Academy", "Академия Волшебства"), cheatText("Dungeon", "Лига Теней"),
                cheatText("Necropolis", "Некрополис"), cheatText("Inferno", "Инферно"),
                cheatText("Fortress", "Северные Кланы"), cheatText("Stronghold", "Великая Орда")},
                "toe".equals(gameEdition()) ? 8 : "hof".equals(gameEdition()) ? 7 : 6);
        } else {
            title = cheatText("Army upgrades", "Улучшение армии");
            items = java.util.Arrays.copyOf(new String[]{cheatText("Basic creatures", "Базовые существа"),
                cheatText("Upgraded creatures", "Улучшенные существа"), cheatText("Alternative upgrades", "Альтернативные улучшения")},
                "toe".equals(gameEdition()) ? 3 : 2);
        }
        showCheatDialog(cheatBuilder(title).setItems(items, (dialog, which) -> {
            if (action == 6 && town == 0) { showCheatOptions(generation, action, which + 1); return; }
            int value = action == 2 ? new int[]{10000, 100000, 1000000}[which]
                    : action == 3 ? new int[]{1000, 10000, 100000}[which]
                    : action == 6 ? town + 8 * which : which + 1;
            if (action == 6) confirmCheat(generation, action, value,
                    cheatText("Replace the selected hero's entire army with 100 creatures of each tier?", 
                            "Заменить всю армию выбранного героя на 100 существ каждого уровня?"));
            else if (action == 2) confirmCheat(generation, action, value,
                    items[which] + cheatText(" gold. All other resources become zero.", " золота. Все остальные ресурсы обнулятся."));
            else nativeCheatAction(generation, action, value);
        }));
    }

    /* --------------------------------------------------------------- text */

    private static void onTextFocus(boolean enabled, int generation) {
        GameActivity activity = currentActivity.get();
        if (activity != null) activity.runOnUiThread(() -> {
            if (currentActivity.get() == activity) activity.setTextFocus(enabled, generation);
        });
    }

    private static void onTextState(int generation, String text, int caret) {
        GameActivity activity = currentActivity.get();
        if (activity != null) activity.runOnUiThread(() -> {
            if (currentActivity.get() == activity) activity.setTextState(generation, text, caret);
        });
    }

    private void setTextState(int generation, String text, int caret) {
        if (!textEditing || generation != textGeneration) return;
        fieldText = text == null ? "" : text;
        fieldCaret = Math.max(0, Math.min(fieldText.length(), caret));
        updateTextPreview();
    }

    private String visibleText() {
        String composing = textConnection != null && textConnection.valid() ? textConnection.composing : "";
        return fieldText.substring(0, fieldCaret) + composing + "│" + fieldText.substring(fieldCaret);
    }

    private void createTextPreview() {
        textPreview = new LinearLayout(this);
        textPreview.setOrientation(LinearLayout.HORIZONTAL);
        textPreview.setGravity(Gravity.CENTER_VERTICAL);
        textPreview.setPadding(dp(12), dp(6), dp(12), dp(6));
        GradientDrawable background = new GradientDrawable();
        background.setColor(0xF0202125);
        background.setCornerRadius(dp(12));
        textPreview.setBackground(background);
        textPreview.setElevation(dp(12));
        textPreview.setClickable(true);
        textPreviewValue = new TextView(this);
        textPreviewValue.setTextSize(18);
        textPreviewValue.setTextColor(Color.WHITE);
        textPreviewValue.setSingleLine(true);
        textPreviewScroll = new HorizontalScrollView(this);
        textPreviewScroll.setHorizontalScrollBarEnabled(false);
        /* Wrap content: a match-parent TextView keeps its first measured width
           when its text changes, which clipped the field after its first letter. */
        textPreviewScroll.addView(textPreviewValue, new FrameLayout.LayoutParams(-2, -2));
        textPreview.addView(textPreviewScroll, new LinearLayout.LayoutParams(0, dp(40), 1));
        TextView done = new TextView(this);
        done.setText(russianWords() ? "Готово" : "Done");
        done.setTextSize(16);
        done.setTextColor(0xFFEBCB7F);
        done.setGravity(Gravity.CENTER);
        done.setPadding(dp(16), 0, dp(8), 0);
        done.setOnClickListener(view -> {
            if (textConnection != null) textConnection.performEditorAction(EditorInfo.IME_ACTION_DONE);
        });
        textPreview.addView(done, new LinearLayout.LayoutParams(-2, dp(48)));
        FrameLayout.LayoutParams layout = new FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM);
        layout.setMargins(dp(20), 0, dp(20), dp(12));
        game.addView(textPreview, layout);
        textPreview.setVisibility(View.GONE);
        game.getViewTreeObserver().addOnGlobalLayoutListener(() -> {
            updateSafeArea();
            positionTextPreview();
        });
        game.setOnApplyWindowInsetsListener((view, insets) -> {
            view.post(() -> { updateSafeArea(); positionTextPreview(); });
            return insets;
        });
    }

    private void updateSafeArea() {
        if (!nativeReady || game == null || game.getWidth() <= 0 || game.getHeight() <= 0) return;
        int width = game.getWidth(), height = game.getHeight();
        android.util.DisplayMetrics metrics = getResources().getDisplayMetrics();
        nativeTouchMetrics(ResourcePanel.validDpi(metrics.xdpi, metrics.densityDpi),
                ResourcePanel.validDpi(metrics.ydpi, metrics.densityDpi));
        int left = 0, top = 0, right = 0, bottom = 0;
        WindowInsets insets = game.getRootWindowInsets();
        if (Build.VERSION.SDK_INT >= 28 && insets != null && insets.getDisplayCutout() != null) {
            android.view.DisplayCutout cutout = insets.getDisplayCutout();
            int[] origin = new int[2];
            game.getLocationOnScreen(origin);
            android.graphics.Point display = new android.graphics.Point();
            getWindowManager().getDefaultDisplay().getRealSize(display);
            left = Math.max(0, cutout.getSafeInsetLeft() - origin[0]);
            top = Math.max(0, cutout.getSafeInsetTop() - origin[1]);
            right = Math.max(0, origin[0] + width - display.x + cutout.getSafeInsetRight());
            bottom = Math.max(0, origin[1] + height - display.y + cutout.getSafeInsetBottom());
        }
        if (safeAreaCache[0] == width && safeAreaCache[1] == height && safeAreaCache[2] == left
                && safeAreaCache[3] == top && safeAreaCache[4] == right && safeAreaCache[5] == bottom) return;
        safeAreaCache[0] = width; safeAreaCache[1] = height;
        safeAreaCache[2] = left; safeAreaCache[3] = top; safeAreaCache[4] = right; safeAreaCache[5] = bottom;
        nativeSafeArea(width, height, left, top, right, bottom);
    }

    private void positionTextPreview() {
        if (!textEditing || textPreview == null) return;
        int keyboard = 0;
        WindowInsets insets = game.getRootWindowInsets();
        if (Build.VERSION.SDK_INT >= 30 && insets != null) {
            keyboard = insets.getInsets(WindowInsets.Type.ime()).bottom;
        } else {
            Rect visible = new Rect();
            game.getWindowVisibleDisplayFrame(visible);
            int[] location = new int[2];
            game.getLocationOnScreen(location);
            int covered = location[1] + game.getHeight() - visible.bottom;
            if (covered > game.getHeight() / 5) keyboard = covered;
        }
        FrameLayout.LayoutParams layout = (FrameLayout.LayoutParams)textPreview.getLayoutParams();
        int bottom = Math.min(keyboard, Math.max(0, game.getHeight() - textPreview.getHeight())) + dp(12);
        if (layout.bottomMargin != bottom) { layout.bottomMargin = bottom; textPreview.setLayoutParams(layout); }
        /* The preview stands in for the field the keyboard covers: without a
           keyboard on screen the game's own field is visible. */
        int visibility = keyboard > 0 ? View.VISIBLE : View.GONE;
        if (textPreview.getVisibility() != visibility) textPreview.setVisibility(visibility);
    }

    private void updateTextPreview() {
        if (textPreview == null) return;
        if (!textEditing) { textPreview.setVisibility(View.GONE); return; }
        textPreviewValue.setText(visibleText());
        textPreviewValue.requestLayout();
        int composing = textConnection != null && textConnection.valid() ? textConnection.composing.length() : 0;
        InputMethodManager input = (InputMethodManager)getSystemService(INPUT_METHOD_SERVICE);
        if (input != null) input.updateSelection(touch, fieldCaret + composing, fieldCaret + composing,
                composing == 0 ? -1 : fieldCaret, composing == 0 ? -1 : fieldCaret + composing);
        positionTextPreview();
        textPreviewScroll.post(() -> {
            if (!textEditing || textPreviewValue.getLayout() == null) return;
            int currentComposition = textConnection != null && textConnection.valid() ? textConnection.composing.length() : 0;
            int caret = Math.min(fieldCaret + currentComposition, textPreviewValue.length());
            int x = (int)textPreviewValue.getLayout().getPrimaryHorizontal(caret);
            textPreviewScroll.scrollTo(Math.max(0, x - textPreviewScroll.getWidth() / 2), 0);
        });
    }

    private void hideTextInput() {
        textEditing = false;
        if (textConnection != null) textConnection.composing = "";
        fieldText = "";
        fieldCaret = 0;
        updateTextPreview();
        InputMethodManager input = (InputMethodManager)getSystemService(INPUT_METHOD_SERVICE);
        if (input != null) input.hideSoftInputFromWindow(touch.getWindowToken(), 0);
    }

    private void setTextFocus(boolean enabled, int generation) {
        if (Integer.compareUnsigned(generation, textGeneration) < 0) return;
        if (enabled && (!hasWindowFocus() || isFinishing() || isDestroyed())) {
            textGeneration = nativeTextCancel();
            hideTextInput();
            return;
        }
        if (generation != textGeneration) { fieldText = ""; fieldCaret = 0; }
        textGeneration = generation;
        if (textConnection != null) textConnection.composing = "";
        textEditing = enabled;
        if (!enabled) { hideTextInput(); return; }
        updateTextPreview();
        touch.requestFocus();
        InputMethodManager input = (InputMethodManager)getSystemService(INPUT_METHOD_SERVICE);
        if (input != null) {
            input.restartInput(touch);
            input.showSoftInput(touch, InputMethodManager.SHOW_IMPLICIT);
        }
    }

    private void releaseAll() {
        if (cancelStylus != null) cancelStylus.run();
        stylusContext++;
        if (armyActions != null) armyActions.hide();
        if (resourcePanel != null) resourcePanel.cancel();
        if (troopZones != null) {
            troopZones.update(-1, 0, 0, 0);
            troopZones.hint(false, 0, 0);
        }
        if (touch == null) return;
        if (hardware != null) hardware.release();
        touch.cancelGesture();
        hideTextInput();
        textGeneration = nativeTextCancel();
        for (Map.Entry<Integer, Runnable> entry : keyReleases.entrySet()) {
            touch.removeCallbacks(entry.getValue());
            nativeKey(entry.getKey(), false);
        }
        keyReleases.clear();
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        return hasWindowFocus() && hardware != null && hardware.key(event) || super.dispatchKeyEvent(event);
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
        // Stylus hover is not a mouse. The view listener moves the cursor and the side button.
        if (StylusInput.hasStylus(event)) return super.dispatchGenericMotionEvent(event);
        return hasWindowFocus() && hardware != null && hardware.motion(event) || super.dispatchGenericMotionEvent(event);
    }

    @Override public boolean dispatchTouchEvent(MotionEvent event) {
        if (resourcePanel != null && resourcePanel.finger(event)) return true;
        if (armyActions != null && armyActions.hit(event.getX(), event.getY())) return super.dispatchTouchEvent(event);
        // A pen that also sets SOURCE_MOUSE stays on the stylus path. A real mouse does not.
        if (hasWindowFocus() && hardware != null && !StylusInput.hasStylus(event) && hardware.mouse(event)) return true;
        return super.dispatchTouchEvent(event);
    }

    private static void onResourcePanel(int[] values) {
        GameActivity activity = currentActivity.get();
        boolean verbose = new File(baseDir(), "verbose").exists();
        if (verbose) android.util.Log.i("HeroesV", "[touch] onResourcePanel activity=" + activity
                + " values=" + java.util.Arrays.toString(values));
        if (activity != null) activity.runOnUiThread(() -> {
            if (currentActivity.get() != activity || !activity.hasWindowFocus()) {
                if (verbose) android.util.Log.i("HeroesV", "[touch] onResourcePanel reject activity/focus");
                return;
            }
            if (activity.resourcePanel == null) activity.resourcePanel = new ResourcePanel(activity, activity.game);
            activity.resourcePanel.show(values, "ru".equals(cheatText("en", "ru")));
            if (verbose) android.util.Log.i("HeroesV", "[touch] onResourcePanel shown attached=" + activity.game.isAttachedToWindow());
        });
    }

    private static void onArmyActions(int generation, float x, float y, int width, int height) {
        GameActivity activity = currentActivity.get();
        if (activity != null) activity.runOnUiThread(() -> {
            if (currentActivity.get() == activity && activity.armyActions != null)
                activity.armyActions.show(generation, x, y, width, height);
        });
    }

    private static void onGamepadHelp() {
        GameActivity activity = currentActivity.get();
        if (activity != null) activity.runOnUiThread(activity::showGamepadHelp);
    }

    private void showGamepadHelp() {
        if (isFinishing() || isDestroyed() || gamepadHelp != null) return;
        releaseAll();
        gamepadHelp = new android.app.AlertDialog.Builder(this)
            .setTitle("Управление")
            .setMessage("Сенсорное управление\n\n"
                + "Касание — выбор или действие; удержание — описание. В бою отпустите палец, чтобы отдать приказ. "
                + "Пока палец наводит, коснитесь экрана вторым пальцем и держите его — откроется карточка "
                + "существа под первым пальцем. Поднимите второй палец, чтобы закрыть её и продолжить наведение; "
                + "если первым поднять наводящий палец, приказа не будет. Быстрое касание двумя пальцами "
                + "отменяет приказ. При расстановке войск отряды перетаскиваются между полем и ячейками запаса.\n"
                + "Портрет на шкале инициативы выделяется касанием; второе касание этого портрета открывает карточку "
                + "существа, каждое следующее переключает описание и эффекты, касание в другом месте закрывает её. "
                + "Удержание портрета показывает карточку до отпускания, быстрое двойное касание отдаёт приказ атаки.\n"
                + "Двойное касание мини-карты (или касание её двумя пальцами) включает и выключает подсветку объектов.\n"
                + "Книга заклинаний: свайп влево или вправо листает страницы, вверх или вниз — закладки; касание "
                + "рядом с закладкой выбирает её.\n"
                + "Два пальца — перемещение, масштаб и поворот камеры; два пальца рядом вверх-вниз — наклон. "
                + "Одновременное короткое касание поля тремя пальцами — исходные наклон и поворот; в бою также положение камеры.\n\n"
                + "Разделение армий\n\n"
                + "При перетаскивании отряда сверху появляются зоны: отпустите над «Быстрое деление», чтобы отделить половину, "
                + "или задержите над «По одному»: первый воин отделяется через 1 секунду, следующие — каждые 0,5 секунды. "
                + "Подсказки и зоны деления переключаются в Настройки → Дополнительные.\n"
                + "Удерживайте отряд и, не отпуская его, коснитесь другим пальцем ячейки армии: "
                + "один воин перейдёт в первую свободную ячейку. Удержание второго пальца над другой ячейкой "
                + "открывает окно выбора количества; если там такой же отряд, оба делятся поровну.\n"
                + "Удерживайте отряд, перетащите на портрет его героя и отпустите — отряды этого типа "
                + "равномерно займут свободные ячейки; уже отделённые одиночки сохранятся. "
                + "Быстрое перетаскивание отряда на портрет собирает этот тип вместе. "
                + "Перетаскивание отряда на портрет другого героя передаёт всю армию, оставляя одного воина "
                + "в исходном отряде; отряды, которым не хватило места, остаются.\n\n"
                + "Кнопки «1», «½», «=» над выбранным отрядом включаются отдельно в Настройки → Дополнительные → Интерфейс "
                + "и по умолчанию выключены. При подключении мыши игра предложит их включить.\n\n"
                + "Смещение курсора от пальца и его отображение: Настройки → Дополнительные → Управление.\n\n"
                + "Там же можно включить консоль игры: клавиша ~; удержание шестерёнки открывает читы "
                + "с кнопкой «Консоль» (в городе и бою — сразу консоль).\n\n"
                + "Геймпад\n\nЛевый стик — курсор; LB / L1 — точное перемещение.\n\n"
                + "A / крест — левый клик. Удерживайте для перетаскивания; два нажатия — двойной клик.\n"
                + "B / круг — правый клик: описание, отмена действия.\n"
                + "Правый стик — поворот и наклон камеры; в бою вверх-вниз — сдвиг камеры.\n"
                + "Крестовина — перемещение камеры. LT / L2 и RT / R2 — колесо мыши: масштаб или прокрутка.\n\n"
                + "X / квадрат — книга заклинаний (C). Y / треугольник — ожидание в бою (W).\n"
                + "RB / R1 — Shift: с A разделить отряд; с X — Enter / защита; с Y — конец хода (E).\n"
                + "Нажать левый стик — следующий герой (Tab). Нажать правый — исходная камера (Home).\n"
                + "Start / Options — меню или закрыть окно (Esc). Select / View / Share — эта справка.\n\n"
                + "Все кнопки интерфейса доступны курсором. Для ввода имени выберите поле: откроется клавиатура. "
                + "Курсор скрывается после 30 секунд без перемещения и появляется при движении мыши или левого стика.\n\n"
                + "В справке: крестовина — прокрутка; A или B — закрыть.")
            .setPositiveButton("Закрыть", (dialog, which) -> {})
            .create();
        gamepadHelp.setOnKeyListener((dialog, code, event) -> {
            if (code == KeyEvent.KEYCODE_BUTTON_A || code == KeyEvent.KEYCODE_BUTTON_B
                    || code == KeyEvent.KEYCODE_BUTTON_START || code == KeyEvent.KEYCODE_BUTTON_SELECT) {
                if (event.getAction() == KeyEvent.ACTION_UP) dialog.dismiss();
                return true;
            }
            return false;
        });
        gamepadHelp.setOnDismissListener(dialog -> { gamepadHelp = null; hideSystemUi(); touch.requestFocus(); });
        gamepadHelp.show();
    }

    /** Clears the startup dialog field when it closes, including Launch anyway. */
    private void showStartupDialog(android.app.AlertDialog.Builder builder) {
        android.app.AlertDialog dialog = builder.create();
        dialog.setOnDismissListener(shown -> { if (startupDialog == shown) startupDialog = null; });
        startupDialog = dialog;
        dialog.show();
    }

    /** Stylus callbacks. A primary drag uses the finger gesture; native code classifies it. */
    private final class StylusBridge implements StylusInput.Target {
        private final StylusInput.CameraGesture camera = new StylusInput.CameraGesture(
                (kind, x, y, dx, dy) -> nativeTouch(kind, x, y, dx, dy, 1, 0));

        public int width() { return touch == null ? 0 : touch.getWidth(); }
        public int height() { return touch == null ? 0 : touch.getHeight(); }
        public float density() { return getResources().getDisplayMetrics().density; }
        public boolean acceptsStylus() {
            return hasWindowFocus() && touch != null && touch.getWidth() > 0 && touch.getHeight() > 0
                    && gamepadHelp == null && gameSwitchDialog == null && cheatDialog == null && startupDialog == null;
        }
        public boolean fingerOwnsCursor() { return touch != null && touch.fingerOwnsCursor(); }
        public void releaseFinger() { if (touch != null) touch.cancelGesture(); }
        public void cursor(float x, float y) { nativePointer(x, y, false); }
        public void button(int button, boolean down) { nativeMouseButton(button, down); }
        public void cameraContact(boolean active) { camera.contact(active); }
        public void cameraAbort() { camera.abort(); }
        public void cameraPan(float fromX, float fromY, float toX, float toY) { camera.pan(fromX, fromY, toX, toY); }
        public int touchContext() { return stylusContext; }
        public long layoutEpoch() { return stylusLayoutEpoch; }
        public void bindCancel(Runnable cancel) { cancelStylus = cancel; }
    }

    /** External devices feed the original DirectInput path; fingers keep their own gestures. */
    private final class HardwareInput implements InputManager.InputDeviceListener {
        private final Map<Long, Integer> held = new HashMap<>();
        private final Map<Integer, Pad> pads = new HashMap<>();
        private final Map<Integer, Float> wheelRemainders = new HashMap<>();
        private boolean ticking;
        private long lastTick;

        private final class Pad {
            float x, y, rx, ry, lt, rt, wheel;
            boolean leftTrigger, rightTrigger, precise, shift;
        }

        private Pad pad(int device) {
            Pad p = pads.get(device);
            if (p == null) { p = new Pad(); pads.put(device, p); }
            return p;
        }

        private void output(int value, boolean down) {
            if (value >= 256) nativeMouseButton(value - 256, down);
            else nativeHardwareKey(value, down);
        }

        private void hold(int device, int token, int value, boolean down) {
            long id = ((long)device << 32) | (token & 0xffffffffL);
            if (down) {
                if (held.containsKey(id)) return;
                boolean already = held.containsValue(value);
                held.put(id, value);
                if (!already) output(value, true);
            } else {
                Integer old = held.remove(id);
                if (old != null && !held.containsValue(old)) output(old, false);
            }
        }

        void release() {
            for (int value : new HashSet<>(held.values())) output(value, false);
            held.clear(); pads.clear(); wheelRemainders.clear();
            touch.removeCallbacks(tick);
            ticking = false;
        }

        @Override public void onInputDeviceAdded(int device) {
            if (firstFrameShown && armyActions != null) armyActions.offerForMouse();
        }
        @Override public void onInputDeviceChanged(int device) {
            onInputDeviceRemoved(device);
            // Composite USB/Bluetooth devices may gain SOURCE_MOUSE after their initial report.
            onInputDeviceAdded(device);
        }
        @Override public void onInputDeviceRemoved(int device) {
            for (long id : new HashSet<>(held.keySet())) if ((int)(id >> 32) == device)
                hold(device, (int)id, 0, false);
            pads.remove(device);
            wheelRemainders.remove(device);
        }

        boolean key(KeyEvent event) {
            int action = event.getAction(), code = event.getKeyCode(), device = event.getDeviceId();
            if (action != KeyEvent.ACTION_DOWN && action != KeyEvent.ACTION_UP) return false;
            boolean down = action == KeyEvent.ACTION_DOWN;
            if (event.isFromSource(InputDevice.SOURCE_MOUSE)
                    && (code == KeyEvent.KEYCODE_BACK || code == KeyEvent.KEYCODE_FORWARD)) return true;
            if (event.isFromSource(InputDevice.SOURCE_GAMEPAD) || event.isFromSource(InputDevice.SOURCE_JOYSTICK)) {
                Pad p = pad(device);
                if (down && event.getRepeatCount() != 0) return true;
                int value;
                switch (code) {
                case KeyEvent.KEYCODE_BUTTON_A: value = 256; break;
                case KeyEvent.KEYCODE_BUTTON_B: value = 257; break;
                case KeyEvent.KEYCODE_BUTTON_X: value = p.shift ? 0x0D : 'C'; break;
                case KeyEvent.KEYCODE_BUTTON_Y: value = p.shift ? 'E' : 'W'; break;
                case KeyEvent.KEYCODE_BUTTON_L1: p.precise = down; return true;
                case KeyEvent.KEYCODE_BUTTON_R1: p.shift = down; value = 0xA0; break;
                case KeyEvent.KEYCODE_BUTTON_L2: p.leftTrigger = down; startTick(); return true;
                case KeyEvent.KEYCODE_BUTTON_R2: p.rightTrigger = down; startTick(); return true;
                case KeyEvent.KEYCODE_BUTTON_THUMBL: value = 0x09; break;
                case KeyEvent.KEYCODE_BUTTON_THUMBR: value = 0x24; break;
                case KeyEvent.KEYCODE_BUTTON_START: case KeyEvent.KEYCODE_BACK: value = 0x1B; break;
                case KeyEvent.KEYCODE_BUTTON_SELECT:
                    if (down) showGamepadHelp();
                    return true;
                default: value = keyboardKey(code); if (value == 0) return false;
                }
                hold(device, code, value, down);
                return true;
            }
            if (!event.isFromSource(InputDevice.SOURCE_KEYBOARD)) return false;
            int value = keyboardKey(code);
            if (!down && held.containsKey(((long)device << 32) | (code & 0xffffffffL))) {
                hold(device, code, value, false);
                return true;
            }
            if (value == 0) return false;
            // An active Android editor already has a validated native text destination.
            if (textEditing && textConnection != null && code != KeyEvent.KEYCODE_GRAVE && (event.getUnicodeChar() >= 32
                    || code == KeyEvent.KEYCODE_DEL || code == KeyEvent.KEYCODE_FORWARD_DEL
                    || code == KeyEvent.KEYCODE_ENTER) && !event.isCtrlPressed() && !event.isAltPressed())
                return textConnection.sendKeyEvent(event);
            hold(device, code, value, down);
            return true;
        }

        private float axis(MotionEvent event, int axis, boolean centered) {
            InputDevice device = event.getDevice();
            InputDevice.MotionRange range = device == null ? null : device.getMotionRange(axis, event.getSource());
            float value = event.getAxisValue(axis);
            if (!Float.isFinite(value)) return 0;
            float flat = centered ? Math.max(.16f, range == null ? 0 : range.getFlat()) : .05f;
            flat = Math.min(.95f, flat);
            if (Math.abs(value) <= flat) return 0;
            return Math.copySign(Math.min(1, (Math.abs(value) - flat) / (1 - flat)), value);
        }

        boolean motion(MotionEvent event) {
            if (mouse(event)) return true;
            if (!event.isFromSource(InputDevice.SOURCE_JOYSTICK) || event.getActionMasked() != MotionEvent.ACTION_MOVE)
                return false;
            int device = event.getDeviceId();
            Pad p = pad(device);
            p.x = axis(event, MotionEvent.AXIS_X, true); p.y = axis(event, MotionEvent.AXIS_Y, true);
            p.rx = axis(event, MotionEvent.AXIS_Z, true); p.ry = axis(event, MotionEvent.AXIS_RZ, true);
            InputDevice source = event.getDevice();
            if (source != null && source.getMotionRange(MotionEvent.AXIS_Z, event.getSource()) == null) {
                p.rx = axis(event, MotionEvent.AXIS_RX, true); p.ry = axis(event, MotionEvent.AXIS_RY, true);
            }
            p.lt = Math.max(axis(event, MotionEvent.AXIS_LTRIGGER, false), axis(event, MotionEvent.AXIS_BRAKE, false));
            p.rt = Math.max(axis(event, MotionEvent.AXIS_RTRIGGER, false), axis(event, MotionEvent.AXIS_GAS, false));
            float hx = event.getAxisValue(MotionEvent.AXIS_HAT_X), hy = event.getAxisValue(MotionEvent.AXIS_HAT_Y);
            hold(device, 1001, 0x25, hx < -.5f); hold(device, 1002, 0x27, hx > .5f);
            hold(device, 1003, 0x26, hy < -.5f); hold(device, 1004, 0x28, hy > .5f);
            startTick();
            return true;
        }

        boolean mouse(MotionEvent event) {
            if (!event.isFromSource(InputDevice.SOURCE_MOUSE) && !event.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE))
                return false;
            int action = event.getActionMasked();
            if (touch.getWidth() <= 0 || touch.getHeight() <= 0) return true;
            if (action == MotionEvent.ACTION_CANCEL) { onInputDeviceRemoved(event.getDeviceId()); return true; }
            if (action == MotionEvent.ACTION_HOVER_EXIT) return true;
            boolean relative = event.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE);
            if (action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_HOVER_MOVE
                    || action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_UP
                    || action == MotionEvent.ACTION_BUTTON_PRESS || action == MotionEvent.ACTION_BUTTON_RELEASE
                    || action == MotionEvent.ACTION_SCROLL)
                nativePointer(event.getX() / touch.getWidth(), event.getY() / touch.getHeight(), relative);
            int buttons = event.getButtonState();
            for (int i = 0; i < 5; ++i)
                hold(event.getDeviceId(), 2000 + i, 256 + i, (buttons & (1 << i)) != 0);
            if (action == MotionEvent.ACTION_SCROLL) {
                float scroll = event.getAxisValue(MotionEvent.AXIS_VSCROLL);
                if (Float.isFinite(scroll)) {
                    int device = event.getDeviceId();
                    float total = Math.max(-100, Math.min(100, scroll)) * 120
                            + wheelRemainders.getOrDefault(device, 0f);
                    int delta = Math.round(total);
                    wheelRemainders.put(device, total - delta);
                    if (delta != 0) nativeWheel(delta);
                }
            }
            return true;
        }

        private void startTick() {
            if (!ticking) {
                ticking = true; lastTick = SystemClock.uptimeMillis();
                touch.postOnAnimation(tick);
            }
        }

        private final Runnable tick = new Runnable() {
            @Override public void run() {
                ticking = false;
                if (!hasWindowFocus()) { release(); return; }
                long now = SystemClock.uptimeMillis();
                float dt = Math.min(.05f, Math.max(0, (now - lastTick) / 1000f)); lastTick = now;
                boolean active = false;
                for (Pad p : pads.values()) {
                    if (p.x != 0 || p.y != 0) {
                        float length = Math.max(1, (float)Math.hypot(p.x, p.y));
                        float speed = .8f * dt * (p.precise ? .22f : 1);
                        float aspect = touch.getWidth() / (float)Math.max(1, touch.getHeight());
                        nativePointer(p.x * Math.abs(p.x) / length * speed,
                                p.y * Math.abs(p.y) / length * speed * aspect, true);
                        active = true;
                    }
                    if (p.rx != 0 || p.ry != 0) {
                        nativePadCamera(-p.rx * dt * 1.6f, -p.ry * dt * .5f);
                        active = true;
                    }
                    float wheel = Math.max(p.rt, p.rightTrigger ? 1 : 0) - Math.max(p.lt, p.leftTrigger ? 1 : 0);
                    if (wheel != 0) {
                        p.wheel += wheel * dt * 7;
                        int steps = (int)p.wheel;
                        if (steps != 0) { nativeWheel(steps * 120); p.wheel -= steps; }
                        active = true;
                    } else p.wheel = 0;
                }
                if (active) { ticking = true; touch.postOnAnimation(this); }
            }
        };
    }

    private static int keyboardKey(int code) {
        if (code >= KeyEvent.KEYCODE_A && code <= KeyEvent.KEYCODE_Z) return 'A' + code - KeyEvent.KEYCODE_A;
        if (code >= KeyEvent.KEYCODE_0 && code <= KeyEvent.KEYCODE_9) return '0' + code - KeyEvent.KEYCODE_0;
        if (code >= KeyEvent.KEYCODE_F1 && code <= KeyEvent.KEYCODE_F12) return 0x70 + code - KeyEvent.KEYCODE_F1;
        if (code >= KeyEvent.KEYCODE_NUMPAD_0 && code <= KeyEvent.KEYCODE_NUMPAD_9) return 0x60 + code - KeyEvent.KEYCODE_NUMPAD_0;
        switch (code) {
        case KeyEvent.KEYCODE_ESCAPE: return 0x1B;
        case KeyEvent.KEYCODE_ENTER: return 0x0D;
        case KeyEvent.KEYCODE_NUMPAD_ENTER: return 0x0C;
        case KeyEvent.KEYCODE_SPACE: return 0x20;
        case KeyEvent.KEYCODE_TAB: return 0x09;
        case KeyEvent.KEYCODE_DEL: return 0x08;
        case KeyEvent.KEYCODE_FORWARD_DEL: return 0x2E;
        case KeyEvent.KEYCODE_SHIFT_LEFT: return 0xA0;
        case KeyEvent.KEYCODE_SHIFT_RIGHT: return 0xA1;
        case KeyEvent.KEYCODE_CTRL_LEFT: return 0xA2;
        case KeyEvent.KEYCODE_CTRL_RIGHT: return 0xA3;
        case KeyEvent.KEYCODE_ALT_LEFT: return 0xA4;
        case KeyEvent.KEYCODE_ALT_RIGHT: return 0xA5;
        case KeyEvent.KEYCODE_DPAD_LEFT: return 0x25;
        case KeyEvent.KEYCODE_DPAD_UP: return 0x26;
        case KeyEvent.KEYCODE_DPAD_RIGHT: return 0x27;
        case KeyEvent.KEYCODE_DPAD_DOWN: return 0x28;
        case KeyEvent.KEYCODE_PAGE_UP: return 0x21;
        case KeyEvent.KEYCODE_PAGE_DOWN: return 0x22;
        case KeyEvent.KEYCODE_MOVE_HOME: return 0x24;
        case KeyEvent.KEYCODE_MOVE_END: return 0x23;
        case KeyEvent.KEYCODE_INSERT: return 0x2D;
        case KeyEvent.KEYCODE_MINUS: return 0xBD;
        case KeyEvent.KEYCODE_EQUALS: case KeyEvent.KEYCODE_PLUS: return 0xBB;
        case KeyEvent.KEYCODE_GRAVE: return 0xC0;
        case KeyEvent.KEYCODE_SEMICOLON: return 0xBA;
        case KeyEvent.KEYCODE_APOSTROPHE: return 0xDE;
        case KeyEvent.KEYCODE_COMMA: return 0xBC;
        case KeyEvent.KEYCODE_PERIOD: return 0xBE;
        case KeyEvent.KEYCODE_SLASH: return 0xBF;
        case KeyEvent.KEYCODE_LEFT_BRACKET: return 0xDB;
        case KeyEvent.KEYCODE_RIGHT_BRACKET: return 0xDD;
        case KeyEvent.KEYCODE_BACKSLASH: return 0xDC;
        case KeyEvent.KEYCODE_CAPS_LOCK: return 0x14;
        case KeyEvent.KEYCODE_NUM_LOCK: return 0x90;
        case KeyEvent.KEYCODE_SCROLL_LOCK: return 0x91;
        case KeyEvent.KEYCODE_SYSRQ: return 0x2C;
        case KeyEvent.KEYCODE_BREAK: return 0x13;
        case KeyEvent.KEYCODE_NUMPAD_MULTIPLY: return 0x6A;
        case KeyEvent.KEYCODE_NUMPAD_ADD: return 0x6B;
        case KeyEvent.KEYCODE_NUMPAD_SUBTRACT: return 0x6D;
        case KeyEvent.KEYCODE_NUMPAD_DOT: return 0x6E;
        case KeyEvent.KEYCODE_NUMPAD_DIVIDE: return 0x6F;
        default: return 0;
        }
    }

    private final class TextConnection extends BaseInputConnection {
        private final int generation;
        private String composing = "";

        TextConnection(int generation) { super(touch, false); this.generation = generation; }
        private boolean valid() { return textEditing && generation == textGeneration; }

        @Override public boolean commitText(CharSequence text, int cursor) {
            composing = "";
            updateTextPreview();
            return valid() && text.length() <= 256 && (text.length() == 0 || nativeText(generation, text.toString()));
        }

        @Override public boolean setComposingText(CharSequence text, int cursor) {
            if (!valid() || text.length() > 256) return false;
            composing = text.toString();
            updateTextPreview();
            return true;
        }

        @Override public boolean finishComposingText() {
            String text = composing;
            composing = "";
            updateTextPreview();
            return valid() && (text.isEmpty() || nativeText(generation, text));
        }

        @Override public boolean deleteSurroundingText(int before, int after) {
            return deleteText(before, after, false);
        }

        @Override public boolean deleteSurroundingTextInCodePoints(int before, int after) {
            return deleteText(before, after, true);
        }

        private boolean deleteText(int before, int after, boolean codePoints) {
            if (!valid() || before < 0 || after < 0 || before > 256 || after > 256) return false;
            int composingDelete = Math.min(before, codePoints ? composing.codePointCount(0, composing.length()) : composing.length());
            int end = codePoints ? composing.offsetByCodePoints(composing.length(), -composingDelete) : composing.length() - composingDelete;
            composing = composing.substring(0, end);
            updateTextPreview();
            before -= composingDelete;
            return (before == 0 || nativeTextKey(generation, 8, before))
                    && (after == 0 || nativeTextKey(generation, 46, after));
        }

        @Override public CharSequence getTextBeforeCursor(int length, int flags) {
            if (!valid() || length < 0) return "";
            String before = fieldText.substring(0, fieldCaret) + composing;
            return before.substring(Math.max(0, before.length() - length));
        }

        @Override public CharSequence getTextAfterCursor(int length, int flags) {
            if (!valid() || length < 0) return "";
            return fieldText.substring(fieldCaret, fieldCaret + Math.min(length, fieldText.length() - fieldCaret));
        }

        @Override public boolean performEditorAction(int action) {
            if (!finishComposingText() || !nativeTextKey(generation, 13, 1)) return false;
            hideTextInput();
            return true;
        }

        @Override public boolean sendKeyEvent(KeyEvent event) {
            if (!valid()) return false;
            if (event.getAction() == KeyEvent.ACTION_UP) return true;
            if (event.getAction() == KeyEvent.ACTION_MULTIPLE) {
                String text = event.getCharacters();
                return text != null && finishComposingText() && commitText(text, 1);
            }
            if (event.getAction() != KeyEvent.ACTION_DOWN) return false;
            if (event.getKeyCode() == KeyEvent.KEYCODE_GRAVE) {
                if (event.getRepeatCount() == 0) nativeHardwareKey(0xC0, true);
                return true;
            }
            if (event.getKeyCode() == KeyEvent.KEYCODE_DEL) return deleteSurroundingText(1, 0);
            if (event.getKeyCode() == KeyEvent.KEYCODE_FORWARD_DEL) return deleteSurroundingText(0, 1);
            if (event.getKeyCode() == KeyEvent.KEYCODE_ENTER) return performEditorAction(EditorInfo.IME_ACTION_DONE);
            int character = event.getUnicodeChar();
            return character >= 32 && Character.isValidCodePoint(character) && finishComposingText()
                    && commitText(new String(Character.toChars(character)), 1);
        }
    }

    /* ------------------------------------------------------------ gestures */

    /**
     * One finger: tap, double tap, drag, hold. A short three-finger chord resets
     * the camera. Two or more moving fingers:
     * a transform of the whole set (centroid, spread, the angle of its first
     * two), re-based whenever a finger joins or leaves so that the camera never
     * jumps, and continued by the remaining fingers until the last one lifts;
     * two fingers moving up or down together (side by side) tilt instead. A
     * second finger added to a held or dragged one keeps the first one's
     * gesture (troop splitting, cancelling an aim; a combat aim shows its
     * card while the second finger rests).
     */
    public static void onTroopZones(int zone, int progress, int width, int height) {
        GameActivity current = currentActivity.get();
        if (current != null) current.runOnUiThread(() -> {
            if (current.troopZones != null) current.troopZones.update(zone, progress, width, height);
        });
    }

    public static void onTroopHint(boolean visible, int width, int height) {
        GameActivity current = currentActivity.get();
        if (current != null) current.runOnUiThread(() -> {
            if (current.troopZones != null) current.troopZones.hint(visible, width, height);
        });
    }

    private final class TroopZones extends View {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF rect = new RectF();
        private int zone = -1, progress, gameWidth, gameHeight;
        private boolean showHint;

        TroopZones(Context context) {
            super(context);
            setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            setVisibility(View.GONE);
        }

        void update(int selected, int value, int width, int height) {
            zone = selected;
            progress = Math.max(0, Math.min(100, value));
            gameWidth = width; gameHeight = height;
            setVisibility(zone < 0 && !showHint ? View.GONE : View.VISIBLE);
            invalidate();
        }

        void hint(boolean visible, int width, int height) {
            showHint = visible;
            gameWidth = width; gameHeight = height;
            setVisibility(zone < 0 && !showHint ? View.GONE : View.VISIBLE);
            invalidate();
        }

        @Override protected void onDraw(Canvas canvas) {
            super.onDraw(canvas);
            if (zone < 0 && !showHint) return;
            float w = getWidth(), h = getHeight();
            float scale = gameWidth > 0 && gameHeight > 0 ? Math.min(w / gameWidth, h / gameHeight) : 1;
            float vw = gameWidth > 0 ? gameWidth * scale : w, vh = gameHeight > 0 ? gameHeight * scale : h;
            float ox = (w - vw) * .5f, oy = (h - vh) * .5f;
            boolean ru = russianWords();
            if (showHint) {
                String first = ru ? "Не отпуская отряд, зажмите свободную клетку другим пальцем."
                                  : "Keep holding the stack; hold a free slot with another finger.";
                String second = ru ? "Откроется выбор количества воинов." : "Choose how many creatures to split off.";
                paint.setTextSize(Math.min(dp(15), vh * .025f));
                float textWidth = Math.max(paint.measureText(first), paint.measureText(second));
                float width = Math.min(vw * .92f, textWidth + dp(24));
                paint.setTextSize(paint.getTextSize() * Math.min(1, (width - dp(24)) / textWidth));
                rect.set(ox + (vw - width) * .5f, oy + vh * .20f, ox + (vw + width) * .5f, oy + vh * .29f);
                paint.setColor(0xE0202630); paint.setStyle(Paint.Style.FILL);
                canvas.drawRoundRect(rect, dp(10), dp(10), paint);
                paint.setColor(0xFFEBCB7F); paint.setTextAlign(Paint.Align.CENTER);
                canvas.drawText(first, rect.centerX(), rect.top + rect.height() * .4f, paint);
                canvas.drawText(second, rect.centerX(), rect.top + rect.height() * .8f, paint);
            }
            if (zone < 0) return;
            for (int i = 1; i <= 2; ++i) {
                rect.set(ox + vw * (i == 1 ? .25f : .51f), oy + vh * .04f,
                         ox + vw * (i == 1 ? .49f : .75f), oy + vh * .18f);
                paint.setColor(zone == i ? 0xE0655425 : 0xD0202630);
                paint.setStyle(Paint.Style.FILL);
                canvas.drawRoundRect(rect, dp(10), dp(10), paint);
                paint.setColor(0xFFEBCB7F);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(dp(2));
                canvas.drawRoundRect(rect, dp(10), dp(10), paint);
                paint.setStyle(Paint.Style.FILL);
                paint.setTextAlign(Paint.Align.CENTER);
                paint.setTextSize(Math.min(dp(15), rect.height() * .24f));
                String title = i == 1 ? (ru ? "Быстрое деление" : "Split in half") : (ru ? "Отделять по 1" : "Split one at a time");
                canvas.drawText(title, rect.centerX(), rect.centerY(), paint);
                paint.setTextSize(Math.min(dp(12), rect.height() * .2f));
                if (showHint) {
                    String hint = i == 1 ? (ru ? "Отпустите здесь" : "Release here")
                            : (ru ? "Удерживайте: 1 с, затем 0,5 с" : "Hold: 1 s, then 0.5 s");
                    canvas.drawText(hint, rect.centerX(), rect.centerY() + paint.getTextSize() * 1.5f, paint);
                }
                if (i == 2 && zone == 2) canvas.drawRect(rect.left + dp(6), rect.bottom - dp(6),
                        rect.left + dp(6) + (rect.width() - dp(12)) * progress / 100f, rect.bottom - dp(3), paint);
            }
        }
    }

    private final class TouchLayer extends View {
        private static final int BEGIN = 0, TAP = 1, DOUBLE_TAP = 2, PAN = 3, TRANSFORM = 4,
                HOLD_BEGIN = 5, HOLD_DRAG = 6, END = 7, TWO_FINGER_BEGIN = 8,
                TWO_FINGER_CANCEL = 9, ABORT = 10, SECOND_BEGIN = 11, SECOND_TAP = 12, SECOND_HOLD = 13,
                THREE_FINGER_TAP = 14, TILT = 15, SECOND_END = 19, FIRST_END = 20, TWO_FINGER_TAP = 21,
                CONSOLE_TOGGLE = 22;
        private static final long HOLD_MS = 450, MULTI_TAP_MS = 300, CHORD_JOIN_MS = 120, CHORD_TAP_MS = 300;
        /* A finger added this long after the first is a second finger (combat card, troop split)
           rather than the start of a two-finger camera gesture, whose fingers land together. */
        private static final long SECOND_MS = 200;
        private int pointer = -1, secondPointer = -1;
        private boolean open, panning, holding, multi, transformed, tilting;
        private float downX, downY, lastX, lastY, lastTapX, lastTapY;
        private int nextTapCount;
        private long lastTapTime = -1;
        private boolean chordCandidate, chord, pairTap;
        private long chordDownTime;
        private int chordContacts;
        private final int[] chordIds = new int[3];
        private final float[] chordX = new float[3], chordY = new float[3];
        private Runnable hold, secondaryHold;
        /* The multi-finger set: its baseline and the two fingers giving its angle. */
        private float baseX, baseY, baseSpan, baseAngle, lastSpan, lastAngle;
        private float pairDownY1, pairDownY2, pairDownX1, pairDownX2, pairDownSpan, pairDownAngle;
        private int angleA = -1, angleB = -1;
        private float secondaryX, secondaryY, secondaryDownX, secondaryDownY;
        private boolean secondaryCandidate, secondaryHeld;
        /* released: the first finger lifted past the resting second one (FIRST_END), whose own
           lift ends the gesture (SECOND_END). */
        private boolean released;

        boolean fingerOwnsCursor() { return open; }

        TouchLayer(Context context) {
            super(context);
            setFocusable(true);
            setFocusableInTouchMode(true);
            setContentDescription("Игровое поле: касание — выбор или действие, удержание — описание, "
                    + "два пальца — перемещение, масштаб и поворот, два пальца вверх-вниз — наклон, "
                    + "касание двумя пальцами — отмена, одновременное касание тремя пальцами — камера по умолчанию");
        }

        @Override public boolean onCheckIsTextEditor() { return textEditing; }

        @Override public boolean onKeyPreIme(int code, KeyEvent event) {
            // Gboard can convert the hardware console key into text before normal key dispatch.
            if (nativeReady && code == KeyEvent.KEYCODE_GRAVE) {
                if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0)
                    nativeHardwareKey(0xC0, true);
                return true;
            }
            return super.onKeyPreIme(code, event);
        }

        @Override public InputConnection onCreateInputConnection(EditorInfo info) {
            if (!textEditing) return null;
            info.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS;
            info.imeOptions = EditorInfo.IME_ACTION_DONE | EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_FULLSCREEN;
            info.initialSelStart = info.initialSelEnd = fieldCaret;
            textConnection = new TextConnection(textGeneration);
            return textConnection;
        }

        private void emit(int kind, float x, float y) { emit(kind, x, y, 0, 0, 1, 0); }

        private void emit(int kind, float x, float y, float dx, float dy, float scale, float rotation) {
            int width = getWidth(), height = getHeight();
            if (width <= 0 || height <= 0) {
                nativeTouch(ABORT, 0, 0, 0, 0, 1, 0);
                return;
            }
            // Native code removes the renderer's aspect fit before asking the engine to pick.
            nativeTouch(kind, x / width, y / height, dx / width, dy / height, scale, rotation);
        }

        private void cancelHold() {
            if (hold != null) { removeCallbacks(hold); hold = null; }
        }

        private void cancelSecondaryHold() {
            if (secondaryHold != null) { removeCallbacks(secondaryHold); secondaryHold = null; }
        }

        private void reset() {
            cancelHold();
            cancelSecondaryHold();
            open = panning = holding = multi = transformed = tilting = released = false;
            pointer = secondPointer = angleA = angleB = -1;
            secondaryCandidate = secondaryHeld = false;
            chordCandidate = chord = pairTap = false;
            chordContacts = 0;
        }

        void cancelGesture() {
            reset();
            // A released finger may still have a click waiting for the native UI's next frame.
            nativeTouch(ABORT, 0, 0, 0, 0, 1, 0);
            lastTapTime = -1;
        }

        private void moveSingle(float x, float y) {
            if (!panning && Math.hypot(x - downX, y - downY) > dp(16)) {
                cancelHold();
                panning = true;
                lastTapTime = -1;
            }
            if (panning && (x != lastX || y != lastY)) {
                emit(holding ? HOLD_DRAG : PAN, x, y, x - lastX, y - lastY, 1, 0);
                lastX = x; lastY = y;
            }
        }

        private float angleDelta(float angle, float previous) {
            float delta = angle - previous;
            if (delta > Math.PI) delta -= (float)(2 * Math.PI);
            else if (delta < -Math.PI) delta += (float)(2 * Math.PI);
            return delta;
        }

        /* Pointers of the set after this event (a lifting finger is gone). */
        private boolean included(MotionEvent event, int i) {
            int action = event.getActionMasked();
            return !((action == MotionEvent.ACTION_POINTER_UP || action == MotionEvent.ACTION_UP) && i == event.getActionIndex());
        }

        /* Centroid, spread and angle of the set; false when fewer than one finger remains. */
        private final float[] shape = new float[4];
        private boolean measure(MotionEvent event) {
            int count = 0;
            float sx = 0, sy = 0;
            for (int i = 0; i < event.getPointerCount(); ++i) {
                if (!included(event, i)) continue;
                sx += event.getX(i); sy += event.getY(i); ++count;
            }
            if (count == 0) return false;
            float cx = sx / count, cy = sy / count, spread = 0;
            for (int i = 0; i < event.getPointerCount(); ++i)
                if (included(event, i)) spread += (float)Math.hypot(event.getX(i) - cx, event.getY(i) - cy);
            spread = count > 1 ? 2 * spread / count : 0;
            int a = angleA >= 0 ? event.findPointerIndex(angleA) : -1, b = angleB >= 0 ? event.findPointerIndex(angleB) : -1;
            float angle = a >= 0 && b >= 0 && included(event, a) && included(event, b)
                    ? (float)Math.atan2(event.getY(b) - event.getY(a), event.getX(b) - event.getX(a)) : lastAngle;
            shape[0] = cx; shape[1] = cy; shape[2] = spread; shape[3] = angle;
            return Float.isFinite(cx) && Float.isFinite(cy) && Float.isFinite(spread) && Float.isFinite(angle);
        }

        /* A finger joined or left: the next deltas start from here. */
        private boolean rebase(MotionEvent event) {
            angleA = angleB = -1;
            for (int i = 0; i < event.getPointerCount(); ++i) {
                if (!included(event, i)) continue;
                if (angleA < 0) angleA = event.getPointerId(i);
                else if (angleB < 0) angleB = event.getPointerId(i);
            }
            if (!measure(event)) return false;
            lastX = shape[0]; lastY = shape[1]; lastSpan = shape[2]; lastAngle = shape[3];
            int a = event.findPointerIndex(angleA), b = event.findPointerIndex(angleB);
            if (a >= 0 && b >= 0) {
                pairDownX1 = event.getX(a); pairDownY1 = event.getY(a);
                pairDownX2 = event.getX(b); pairDownY2 = event.getY(b);
                pairDownSpan = lastSpan; pairDownAngle = lastAngle;
            }
            baseX = lastX; baseY = lastY; baseSpan = lastSpan; baseAngle = lastAngle;
            return true;
        }

        private void beginMulti(MotionEvent event) {
            cancelHold();
            cancelSecondaryHold();
            secondaryCandidate = secondaryHeld = false;
            multi = true;
            panning = holding = transformed = tilting = false;
            lastTapTime = -1;
            if (!rebase(event)) { cancelGesture(); return; }
            downX = lastX; downY = lastY;
            emit(TWO_FINGER_BEGIN, lastX, lastY);
        }

        /* Two fingers side by side that moved up or down together: a tilt. Fingers
           never move in lockstep, so each one only has to share the direction and
           have covered a good part of the pair's travel. */
        private boolean shove(MotionEvent event) {
            int a = event.findPointerIndex(angleA), b = event.findPointerIndex(angleB);
            if (a < 0 || b < 0) return false;
            float dy1 = event.getY(a) - pairDownY1, dy2 = event.getY(b) - pairDownY2;
            float dx1 = event.getX(a) - pairDownX1, dx2 = event.getX(b) - pairDownX2;
            float travel = Math.abs(dy1 + dy2) * 0.5f;
            float slope = Math.abs(pairDownY2 - pairDownY1), across = Math.abs(pairDownX2 - pairDownX1);
            return dy1 * dy2 > 0 && Math.abs(dy1) > travel * 0.35f && Math.abs(dy2) > travel * 0.35f
                    && Math.abs(dx1 + dx2) * 0.5f < travel * 0.6f
                    && Math.abs(dx1) < Math.max(Math.abs(dy1), travel) && Math.abs(dx2) < Math.max(Math.abs(dy2), travel)
                    && slope < across && Math.abs(shape[2] - pairDownSpan) < travel * 0.35f + dp(4);
        }

        private void moveMulti(MotionEvent event) {
            if (!measure(event)) { cancelGesture(); return; }
            float x = shape[0], y = shape[1], span = shape[2], angle = shape[3];
            int fingers = 0;
            for (int i = 0; i < event.getPointerCount(); ++i) if (included(event, i)) ++fingers;
            if (!transformed && !tilting && fingers >= 2) {
                /* Fingers never start in step, so the gesture is told only once the set
                   has clearly moved, from the whole motion so far, and then all of it
                   applies: a tilt is a shared vertical move that is not mostly a pinch
                   or a turn. */
                float moved = (float)Math.hypot(x - baseX, y - baseY);
                float spread = Math.abs(span - baseSpan);
                float arc = Math.abs(angleDelta(angle, baseAngle)) * Math.min(baseSpan, span) * 0.5f;
                if (moved > dp(12) || spread > dp(12) || arc > dp(12)) {
                    tilting = moved > dp(12) && shove(event) && spread < moved * 0.5f && arc < moved;
                    transformed = !tilting;
                    lastX = baseX; lastY = baseY; lastSpan = baseSpan; lastAngle = baseAngle;
                }
            } else if (!transformed && !tilting && Math.hypot(x - baseX, y - baseY) > dp(8)) {
                transformed = true;
            }
            if (tilting) {
                if (y != lastY) emit(TILT, x, y, 0, y - lastY, 1, 0);
            } else if (transformed) {
                float scale = fingers >= 2 && lastSpan > dp(1) && span > dp(1) ? span / lastSpan : 1;
                float rotation = fingers >= 2 && lastSpan > dp(1) && span > dp(1) ? angleDelta(angle, lastAngle) : 0;
                if (x != lastX || y != lastY || span != lastSpan || rotation != 0)
                    emit(TRANSFORM, x, y, x - lastX, y - lastY, scale, rotation);
            }
            lastX = x; lastY = y; lastSpan = span; lastAngle = angle;
        }

        private void moveSecondary(MotionEvent event) {
            int first = event.findPointerIndex(pointer), second = event.findPointerIndex(secondPointer);
            if (first < 0 || second < 0) { cancelGesture(); return; }
            secondaryX = event.getX(second); secondaryY = event.getY(second);
            if (!Float.isFinite(secondaryX) || !Float.isFinite(secondaryY)) { cancelGesture(); return; }
            moveSingle(event.getX(first), event.getY(first));
            if (Math.hypot(secondaryX - secondaryDownX, secondaryY - secondaryDownY) > dp(8)) {
                beginMulti(event);
                moveMulti(event);
            }
        }

        /* Once three contacts form a chord, consume the whole contact set even
           if it moves or times out: releasing it must never issue an order. */
        private boolean chordEvent(MotionEvent event) {
            if (!chordCandidate && !chord) return false;
            int action = event.getActionMasked(), index = event.getActionIndex();
            long elapsed = event.getEventTime() - chordDownTime;
            if (elapsed < 0 || elapsed > CHORD_TAP_MS) chordCandidate = false;
            for (int n = 0; n < chordContacts; ++n) {
                int i = event.findPointerIndex(chordIds[n]);
                if (i >= 0 && (!Float.isFinite(event.getX(i)) || !Float.isFinite(event.getY(i))
                        || Math.hypot(event.getX(i) - chordX[n], event.getY(i) - chordY[n]) > dp(16)))
                    chordCandidate = false;
            }
            if (action == MotionEvent.ACTION_POINTER_DOWN && chordCandidate) {
                if (chord || chordContacts >= 3 || event.getPointerCount() > 3 || elapsed > CHORD_JOIN_MS
                        || holding || panning || transformed || tilting
                        || !Float.isFinite(event.getX(index)) || !Float.isFinite(event.getY(index))) chordCandidate = false;
                else {
                    chordIds[chordContacts] = event.getPointerId(index);
                    chordX[chordContacts] = event.getX(index); chordY[chordContacts] = event.getY(index);
                    ++chordContacts;
                    if (chordContacts == 3) {
                        chord = true;
                        cancelHold(); cancelSecondaryHold();
                        lastTapTime = -1;
                    }
                }
            }
            if (chord) {
                if (action == MotionEvent.ACTION_POINTER_DOWN && event.getPointerCount() > 3) chordCandidate = false;
                if (action == MotionEvent.ACTION_UP) {
                    if (chordCandidate) {
                        float x = (chordX[0] + chordX[1] + chordX[2]) / 3;
                        float y = (chordY[0] + chordY[1] + chordY[2]) / 3;
                        emit(THREE_FINGER_TAP, x, y);
                        emit(END, x, y);
                    } else emit(ABORT, 0, 0);
                    reset();
                }
                return true;
            }
            if (action == MotionEvent.ACTION_POINTER_UP || action == MotionEvent.ACTION_UP) {
                if (chordCandidate && chordContacts == 2 && multi) pairTap = true;
                chordCandidate = false;
            }
            return false;
        }

        @Override public boolean onTouchEvent(MotionEvent event) {
            int action = event.getActionMasked(), index = event.getActionIndex();
            if (action == MotionEvent.ACTION_CANCEL) { cancelGesture(); return true; }
            if (action == MotionEvent.ACTION_DOWN) {
                if (open) cancelGesture();
                if (getWidth() <= 0 || getHeight() <= 0) return true;
                reset();
                pointer = event.getPointerId(index);
                downX = lastX = event.getX(index);
                downY = lastY = event.getY(index);
                long elapsed = event.getEventTime() - lastTapTime;
                boolean follows = lastTapTime >= 0 && elapsed >= 0 && elapsed < MULTI_TAP_MS
                        && Math.hypot(downX - lastTapX, downY - lastTapY) < dp(32);
                nextTapCount = follows ? 2 : 1;
                open = true;
                chordCandidate = true;
                chordDownTime = event.getEventTime();
                chordContacts = 1;
                chordIds[0] = pointer; chordX[0] = downX; chordY[0] = downY;
                emit(BEGIN, downX, downY);
                hold = () -> {
                    hold = null;
                    if (open && !multi && secondPointer < 0 && !panning) {
                        holding = true;
                        lastTapTime = -1;
                        performHapticFeedback(HapticFeedbackConstants.LONG_PRESS);
                        emit(HOLD_BEGIN, downX, downY);
                    }
                };
                postDelayed(hold, HOLD_MS);
            } else if (!open) {
                return true;
            } else if (released) {
                // Only the resting second finger is left; later contacts and moves are ignored.
                if (action == MotionEvent.ACTION_UP || (action == MotionEvent.ACTION_POINTER_UP
                        && event.getPointerId(index) == secondPointer)) {
                    emit(SECOND_END, secondaryX, secondaryY);
                    cancelGesture();
                }
                return true;
            } else if (chordEvent(event)) {
                return true;
            } else if (action == MotionEvent.ACTION_POINTER_DOWN) {
                if (multi) { if (!rebase(event)) cancelGesture(); return true; }
                if (secondPointer >= 0) return true;
                int first = event.findPointerIndex(pointer);
                if (first < 0) { cancelGesture(); return true; }
                cancelHold();
                secondPointer = event.getPointerId(index);
                boolean late = !chordCandidate && event.getEventTime() - event.getDownTime() >= SECOND_MS;
                if (holding || panning || late) {
                    secondaryCandidate = true; secondaryHeld = false;
                    secondaryDownX = secondaryX = event.getX(index);
                    secondaryDownY = secondaryY = event.getY(index);
                    lastTapTime = -1;
                    emit(SECOND_BEGIN, secondaryX, secondaryY);
                    secondaryHold = () -> {
                        secondaryHold = null;
                        if (open && secondaryCandidate) {
                            secondaryHeld = true;
                            emit(SECOND_HOLD, secondaryX, secondaryY);
                        }
                    };
                    postDelayed(secondaryHold, 600);
                } else beginMulti(event);
            } else if (action == MotionEvent.ACTION_MOVE) {
                int first = event.findPointerIndex(pointer);
                if (secondaryCandidate) moveSecondary(event);
                else if (multi) moveMulti(event);
                else if (first >= 0) moveSingle(event.getX(first), event.getY(first));
                else cancelGesture();
            } else if (action == MotionEvent.ACTION_POINTER_UP) {
                int lifted = event.getPointerId(index);
                if (secondaryCandidate) {
                    if (lifted == pointer) {
                        emit(FIRST_END, event.getX(index), event.getY(index));
                        cancelSecondaryHold();
                        released = true;
                        return true;
                    }
                    if (lifted == secondPointer) {
                        moveSecondary(event);
                        if (!open) return true;
                        if (secondaryCandidate) {
                            cancelSecondaryHold();
                            if (!secondaryHeld) emit(SECOND_TAP, event.getX(index), event.getY(index));
                            emit(SECOND_END, event.getX(index), event.getY(index));
                            secondaryCandidate = secondaryHeld = false;
                            secondPointer = -1;
                            return true;
                        }
                    }
                }
                // The remaining fingers carry the transform on from their own baseline.
                if (multi && !rebase(event)) cancelGesture();
            } else if (action == MotionEvent.ACTION_UP) {
                if (secondaryCandidate) { cancelGesture(); return true; }
                cancelHold();
                cancelSecondaryHold();
                if (multi) {
                    if (pairTap && !transformed && !tilting && event.getEventTime() - chordDownTime <= CHORD_TAP_MS)
                        emit(TWO_FINGER_TAP, lastX, lastY);
                    else if (!transformed && !tilting) emit(TWO_FINGER_CANCEL, lastX, lastY);
                    emit(END, lastX, lastY);
                } else {
                    float x = event.getX(index), y = event.getY(index);
                    moveSingle(x, y);
                    if (!panning && !holding) {
                        int count = nextTapCount;
                        emit(count == 2 ? DOUBLE_TAP : TAP, x, y);
                        lastTapTime = count == 2 ? -1 : event.getEventTime();
                        lastTapX = x; lastTapY = y;
                        performClick();
                    }
                    emit(END, x, y);
                }
                reset();
            }
            return true;
        }

        @Override public boolean performClick() { super.performClick(); return true; }

        @Override protected void onSizeChanged(int w, int h, int oldw, int oldh) {
            super.onSizeChanged(w, h, oldw, oldh);
            if (w != oldw || h != oldh) {
                if (cancelStylus != null) cancelStylus.run();
                cancelGesture();
            }
        }
    }
}
