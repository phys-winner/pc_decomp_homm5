"""The port's settings live in the game's own options (port_settings.c): native
registration and frame pump, the JNI seeds, and the Activity's persistence."""
from pathlib import Path
import re
import subprocess
import sys
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET
from test_touch_controls import ROOT, JAVA
from test_d3d_lifecycle import function
from test_static_tls import compile_probe

sys.path.insert(0, str(ROOT / "tools"))
import port_ui

JAVA_FIXTURE = r'''
import java.lang.ref.WeakReference;
import java.util.*;
public class PortSettingsCheck {
    static class SharedPreferences {
        final Map<String,Object> values=new HashMap<>();
        int applies;
        float getFloat(String key,float fallback) {
            Object value=values.get(key);
            if(value==null) return fallback;
            if(!(value instanceof Float)) throw new ClassCastException(key);
            return (Float)value;
        }
        Editor edit() {return new Editor(this);}
    }
    static class Editor {
        final SharedPreferences owner;final Map<String,Object> pending=new HashMap<>();
        Editor(SharedPreferences owner) {this.owner=owner;}
        Editor putFloat(String key,float value) {pending.put(key,value);return this;}
        void apply() {owner.values.putAll(pending);owner.applies++;}
    }
    static class CombatOverlay {
        float uiScale=1;int updates;
        void setUiScale(float value) {uiScale=value;updates++;}
    }
    private CombatOverlay combatOverlay=new CombatOverlay();
    static class ArmyActions { boolean enabled; void setEnabled(boolean value) {enabled=value;} }
    private ArmyActions armyActions=new ArmyActions();
    private float frameRate=60;
    private int refreshRequests;
    private long stylusLayoutEpoch;
    private Runnable cancelStylus;
    private int stylusCancels;
    private void requestHighRefresh() {++refreshRequests;}
    private final ArrayDeque<Runnable> uiTasks=new ArrayDeque<>();
    void runOnUiThread(Runnable task) {uiTasks.add(task);}
    void flushUi() {while(!uiTasks.isEmpty()) uiTasks.remove().run();}
    private final SharedPreferences preferences=new SharedPreferences();
    private static WeakReference<PortSettingsCheck> currentActivity=new WeakReference<>(null);
    static float nativeUi,nativeRender,nativeCamera;
    static int nativeCalls;
    private static void nativeUiScale(float scale) {nativeUi=scale;nativeCalls++;}
    private static void nativeRenderScale(float scale) {nativeRender=scale;nativeCalls++;}
    private static void nativeCameraSensitivity(float value) {nativeCamera=value;nativeCalls++;}
    private void renderScaleChanged(float value) { }
    /* ACTUAL_METHODS */
    void startSeeds() {
        nativeCalls=0;
        /* ACTUAL_SEEDS */
        assert nativeCalls==3;
    }
    static Map<String,Object> saved(float ui,float render,float camera) {
        Map<String,Object> map=new HashMap<>();
        map.put("ui_scale",ui);map.put("render_scale",render);map.put("camera_sensitivity",camera);return map;
    }
    public static void main(String[] args) {
        PortSettingsCheck check=new PortSettingsCheck();
        /* First start: nothing saved, the defaults seed the game's variables. */
        check.startSeeds();assert nativeUi==2&&nativeRender==1&&nativeCamera==1;
        /* No live Activity: the native notification is dropped. */
        onPortSetting(0,1.5f);assert check.preferences.applies==0;
        currentActivity=new WeakReference<>(check);
        check.cancelStylus=() -> check.stylusCancels++;
        /* port_settings.c's indices: 0 UI, 1 render, 2 camera. */
        onPortSetting(0,1.25f);onPortSetting(1,.6f);onPortSetting(2,2f);
        assert check.preferences.values.equals(saved(1.25f,.6f,2f))&&check.preferences.applies==3;
        assert check.combatOverlay.updates==0&&check.uiTasks.size()==1;
        check.flushUi();assert check.combatOverlay.uiScale==1.25f&&check.combatOverlay.updates==1;
        assert check.stylusLayoutEpoch==1&&check.stylusCancels==1;
        onPortSetting(3,.7f);onPortSetting(-1,.7f);onPortSetting(0,Float.NaN);onPortSetting(1,Float.POSITIVE_INFINITY);
        assert check.preferences.values.equals(saved(1.25f,.6f,2f))&&check.preferences.applies==3;
        /* The next start seeds what the game last reported. */
        check.startSeeds();assert nativeUi==1.25f&&nativeRender==.6f&&nativeCamera==2f;
        /* A value stored with another type (an old build) falls back to the default. */
        check.preferences.values.put("render_scale",70);
        check.startSeeds();assert nativeUi==1.25f&&nativeRender==1&&nativeCamera==2f;
        onPortSetting(3,45);onPortSetting(4,1);check.flushUi();
        assert check.preferences.values.get("fps_limit").equals(45f)&&check.frameRate==45&&check.refreshRequests==1&&check.armyActions.enabled;
        onPortSetting(3,9);onPortSetting(3,241);check.flushUi();
        assert check.frameRate==45&&check.refreshRequests==1;
        /* Only the current Activity persists. */
        PortSettingsCheck next=new PortSettingsCheck();currentActivity=new WeakReference<>(next);
        onPortSetting(2,.5f);
        assert next.preferences.values.get("camera_sensitivity").equals(.5f)&&check.preferences.values.get("camera_sensitivity").equals(2f);
        /* An Activity replaced before queued UI work runs must not change its old overlay. */
        currentActivity=new WeakReference<>(check);onPortSetting(0,1.75f);
        currentActivity=new WeakReference<>(next);check.flushUi();
        assert check.combatOverlay.uiScale==1.25f&&check.combatOverlay.updates==1;
        next.combatOverlay=null;onPortSetting(0,1.5f);next.flushUi();
        assert next.preferences.values.get("ui_scale").equals(1.5f);
        assert next.stylusLayoutEpoch==1&&next.stylusCancels==0;
        /* A null cancel callback still advances the layout epoch and does not throw. */
        long epoch=check.stylusLayoutEpoch;int cancels=check.stylusCancels;
        check.cancelStylus=null;currentActivity=new WeakReference<>(check);
        onPortSetting(0,1.1f);check.flushUi();
        assert check.stylusLayoutEpoch==epoch+1&&check.stylusCancels==cancels&&check.combatOverlay.uiScale==1.1f;
        /* The queued scale runnable returns before the epoch when this Activity is no longer current. */
        assert epoch==1;
        System.out.println("PASS actual Activity port settings: onPortSetting persists ui/render/camera by native index, ignores unknown/non-finite/no Activity; startup seeds saved values, defaults 1 and type fallback");
    }
}
'''

NATIVE_HARNESS = r'''
#define UI_LIST 1   /* every edition: the interface scale list */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VOID_ANDROID_APP 1
static uint8_t memory[0x40000];
#define GPTR(a) (memory + (uint32_t)(a))
#define MEM8(a) (*(uint8_t *)GPTR(a))
#define MEM16(a) (*(uint16_t *)GPTR(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define MEMF(a) (*(float *)GPTR(a))
static uint32_t g_eax, g_ebx, g_ecx, g_edx, g_esi, g_edi, g_ebp, g_esp = 0x30000;
#define RECOMP_RETADDR 0xFEEDF00Du
#define PUSH32(sp, val) do { (sp) -= 4; MEM32(sp) = (uint32_t)(val); } while (0)
typedef int pthread_mutex_t;
#define PTHREAD_MUTEX_INITIALIZER 0
static int pthread_mutex_lock(pthread_mutex_t *m) { assert(!*m); *m = 1; return 0; }
static int pthread_mutex_unlock(pthread_mutex_t *m) { assert(*m); *m = 0; return 0; }
static uint32_t heap = 0x10000;
static int live_blocks;
static uint32_t void_galloc(uint32_t size) {
    uint32_t at = heap; heap += (size + 15) & ~15u; assert(heap < 0x20000);
    memset(GPTR(at), 0, size); ++live_blocks; return at;
}
static void void_gfree(uint32_t va) { assert(va >= 0x10000 && va < heap); --live_blocks; }
static void void_log(const char *format, ...) { (void)format; }
static void void_fatal(const char *format, ...) { fprintf(stderr, "%s\n", format); abort(); }
#ifndef HOMM5_EDITION
#define HOMM5_EDITION "toe"
#endif
static int void_dispatch_find(uint32_t va) { (void)va; return 0; }
static int void_vm_readable(uint32_t va, uint32_t size) { return va >= 0x1000 && va + size <= sizeof memory; }
static void void_session_variable(uint32_t name, uint32_t fallback, uint32_t level) { (void)name; (void)fallback; (void)level; }
/* The engine allocator 0x008791F0 (cdecl size) for string storage, as its static initializers use it. */
static int engine_allocations, profile_saves;
static char last_set[64];   /* the variable the engine setter last changed */
static uint32_t void_call_guest(uint32_t va, int n, const uint32_t *args, int pops) {
    /* 0x008353E0 (mapped per edition) saves the global config and the current profile, the
     * options page's call; the army switch must already be in the engine's value then. */
    if (va == 0x008353E0u) { assert(!n && !pops && (!strcmp(last_set, "port_army_actions") || !strcmp(last_set, "port_render_scale"))); ++profile_saves; return 0; }
    assert(va == 0x008791F0u && n == 1 && args[0] == 8 && !pops); ++engine_allocations;
    uint32_t at = heap; heap += 16; assert(heap < 0x20000); memset(GPTR(at), 0, 16); return at;
}
static float ui_applied = -1, render_applied = -1;
static int ui_sets, render_sets;
static void void_touch_set_scale(float scale) { ui_applied = scale; ++ui_sets; }
static void void_touch_set_render_scale(float scale) { render_applied = scale; ++render_sets; }
/* touch_scale.c's cutout-margin setter, every edition. */
static int cutout_applied = -1, cutout_sets;
void void_touch_set_cutout_margin(int mode) { cutout_applied = mode; ++cutout_sets; }
static int notifications, notified_which[64];
static int preview_notifications;
static float notified_value[64];
void void_android_settings_changed(int which, float value) {
    assert(notifications < 64); notified_which[notifications] = which; notified_value[notifications++] = value;
}
void void_android_settings_preview(int which, float value) { (void)which; (void)value; ++preview_notifications; }
/* The engine's variable registration (0x00C11400): ECX name {begin,end,cap},
 * EDX value copier, stack: return, storage, default, profile level; RET 0xC. */
typedef struct { char name[64]; uint32_t storage, copier, level; float value; char text[64]; } registration;
static registration registered[32];
static int registrations;
void sub_00C11400_lifted(void) {
    assert(MEM32(g_esp) == RECOMP_RETADDR && registrations < 32);
    registration *r = &registered[registrations++];
    uint32_t name = g_ecx, begin = MEM32(name), end = MEM32(name + 4);
    assert(end >= begin && end - begin < sizeof r->name && MEM32(name + 8) == end + 1 && !MEM8(end));
    memcpy(r->name, GPTR(begin), end - begin); r->name[end - begin] = 0;
    r->copier = g_edx; r->storage = MEM32(g_esp + 4); r->level = MEM32(g_esp + 12);
    uint32_t value = MEM32(g_esp + 8), wide = MEM32(value + 4), wide_end = MEM32(value + 8);
    r->value = MEMF(value);
    assert(wide_end >= wide && !((wide_end - wide) & 1) && (wide_end - wide) / 2 < sizeof r->text);
    assert(MEM32(value + 12) == wide_end + 2 && !MEM16(wide_end));
    for (uint32_t i = 0; i < (wide_end - wide) / 2; ++i) { assert(MEM16(wide + 2 * i) < 128); r->text[i] = (char)MEM16(wide + 2 * i); }
    r->text[(wide_end - wide) / 2] = 0;
    g_esp += 16;
    /* The callee's register file, as the first caller must get it back. */
    g_eax = 0x1000u + (uint32_t)registrations; g_ecx = 0xC000u + (uint32_t)registrations; g_edx = 0xD000u + (uint32_t)registrations;
    g_ebx = 0xB000u + (uint32_t)registrations; g_esi = 0x5000u + (uint32_t)registrations;
    g_edi = 0xE000u + (uint32_t)registrations; g_ebp = 0xF000u + (uint32_t)registrations;
}
/* ToE: the engine's variable setter 0x00C11900 (fastcall name, value; stack level; RET 4) runs
 * the registered copier: here it writes the bound storage. The guest registers are kept around it. */
typedef struct { uint32_t eax, ebx, ecx, edx, esi, edi, ebp, esp; } void_regs;
static void void_regs_save(void_regs *r) { *r = (void_regs){g_eax, g_ebx, g_ecx, g_edx, g_esi, g_edi, g_ebp, g_esp}; }
static void void_regs_load(const void_regs *r) {
    g_eax = r->eax; g_ebx = r->ebx; g_ecx = r->ecx; g_edx = r->edx; g_esi = r->esi; g_edi = r->edi; g_ebp = r->ebp; g_esp = r->esp;
}
static int engine_sets;
void sub_00C11900(void) {
    assert(MEM32(g_esp) == RECOMP_RETADDR && MEM32(g_esp + 4) == 0xFFFFFFFFu);
    uint32_t begin = MEM32(g_ecx), end = MEM32(g_ecx + 4), value = g_edx;
    char name[64]; assert(end > begin && end - begin < sizeof name);
    memcpy(name, GPTR(begin), end - begin); name[end - begin] = 0;
    assert(MEM32(value + 8) > MEM32(value + 4) && !MEM16(MEM32(value + 8)));
    for (int i = 0; i < registrations; ++i)
        if (!strcmp(registered[i].name, name)) {
            MEMF(registered[i].storage) = MEMF(value); ++engine_sets; strcpy(last_set, name);
            g_esp += 8; g_eax = g_ecx = g_edx = 0xBAD; return;
        }
    assert(!"unregistered variable");
}
/* Tribes of the East's display-rate follower (port_settings.c) uses the frame monitor's switches. */
int void_diag_on;
unsigned void_perf_options(void) { return 0; }
void void_perf_log_summary(void) {}
uint64_t void_perf_now_ns(void) { return 0; }
#include "port_settings_impl.h"
static uint32_t engine_name;
static void engine_registers(const char *name) {
    size_t length = strlen(name);
    memcpy(GPTR(engine_name + 16), name, length + 1);
    MEM32(engine_name) = engine_name + 16; MEM32(engine_name + 4) = engine_name + 16 + (uint32_t)length;
    MEM32(engine_name + 8) = engine_name + 17 + (uint32_t)length;
    MEMF(0x2F000) = 30; MEM32(0x2F004) = 0x2F100; MEM32(0x2F008) = 0x2F104; MEM32(0x2F00C) = 0x2F106;
    MEM16(0x2F100) = '3'; MEM16(0x2F102) = '0'; MEM16(0x2F104) = 0;
    uint32_t entry = g_esp;
    PUSH32(g_esp, 2); PUSH32(g_esp, 0x2F000); PUSH32(g_esp, 0x2F010); PUSH32(g_esp, RECOMP_RETADDR);
    g_ecx = engine_name; g_edx = 0x00499630u;
    sub_00C11400();
    assert(g_esp == entry);
}
static int notified(int which, float value) {
    return notifications && notified_which[notifications - 1] == which && notified_value[notifications - 1] == value;
}
static const float option_values[7][16] = {/* OPTION_VALUES */};
static const int option_counts[7] = {/* OPTION_COUNTS */};
static void choose(const char *text) {   /* the string copier's assignment of an item name */
    uint32_t chars = void_galloc(32), length = (uint32_t)strlen(text);
    memcpy(GPTR(chars), text, length + 1);
    MEM32(port_text_storage + 12) = chars; MEM32(port_text_storage + 16) = chars + length; MEM32(port_text_storage + 20) = chars + length + 1;
}
int main(void) {
    static const char *const names[PORT_COUNT] = {"port_ui_scale", "port_render_scale", "port_camera_sensitivity", "port_fps_limit", "port_cursor_offset_x", "port_cursor_offset_y", "port_touch_cursor", "port_lan_vpn", "port_console", "port_world_filter", "port_ui_filter", "port_sharpness", "port_combat_fit" /* SPLIT_NAMES */};
    /* Frame-rate items: each valid rate, half and third, sorted and deduplicated. */
    static const float modes[] = {120.0f, 59.94f, 90.0f, 60.0f, 24.0f, 300.0f, 119.88f};
    void_port_set_refresh_rates(modes, 7);
    assert(!strcmp(port_text_defaults[0], "20;30;40;45;60;90;120") && !strcmp(port_text_defaults[1], "60"));
    static const float only90[] = {90.0f};
    void_port_set_refresh_rates(only90, 1);
    assert(!strcmp(port_text_defaults[0], "30;45;90") && !strcmp(port_text_defaults[1], "45"));
    void_port_set_refresh_rates(NULL, 0);
    assert(!strcmp(port_text_defaults[0], "20;30;60") && !strcmp(port_text_defaults[1], "60"));
    static const float invalid[]={NAN,INFINITY,-60,300};
    void_port_set_refresh_rates(invalid,4);
    assert(!strcmp(port_text_defaults[0], "20;30;60"));
    void_port_set_refresh_rates(modes, 7);
    assert(port_defaults[0] == 2.0f);
    for (int i = 1; i < 3; ++i) assert(port_defaults[i] == 1.0f);
    assert(port_defaults[3] == 60.0f && void_port_fps_limit() == 60.0f);
    /* Java's saved values seed the defaults; invalid seeds are ignored. */
    void_port_set_default(0, 1.25f); void_port_set_default(1, 0.6f); void_port_set_default(2, 2.0f);
    void_port_set_default(3, 1.5f); void_port_set_default(-1, 1.5f); void_port_set_default(0, NAN);
    void_port_set_default(1, 0); void_port_set_default(2, -1); void_port_set_default(2, INFINITY);
    assert(port_defaults[0] == 1.25f && port_defaults[1] == 0.6f && port_defaults[2] == 2.0f);
    /* Before the game registers its variables: the seeded default, and no pump. */
    assert(void_port_camera_sensitivity() == 2.0f && void_port_combat_fit());
    assert(void_port_lod_fix() == EXPECTED_LOD_DEFAULT);
    void_port_settings_pump(); assert(!ui_sets && !render_sets && !notifications);
    /* The first engine registration also registers the port's four profile floats. */
    engine_name = void_galloc(64); int blocks = live_blocks;
    engine_registers("net_timeout");
    assert(registrations == PORT_COUNT+3+UI_LIST && !strcmp(registered[0].name, "net_timeout") && registered[0].storage == 0x2F010);
    assert(g_eax == 0x1001 && g_ecx == 0xC001 && g_edx == 0xD001 && g_ebx == 0xB001);
    assert(g_esi == 0x5001 && g_edi == 0xE001 && g_ebp == 0xF001);
    static const char *const texts[PORT_COUNT] = {"1.25", "0.6", "2", "60", "0", "0", "0", "0", "0", "2", "1", "0.25", "1" /* SPLIT_DEFAULTS */};
    for (int i = 0; i < PORT_COUNT; ++i) {
        const registration *r = &registered[1 + i];
        assert(!strcmp(r->name, names[i]) && r->level == 2 && r->copier == 0x00499630u);
        assert(r->storage == port_storage + 4u * (uint32_t)i && r->value == port_defaults[i] && !strcmp(r->text, texts[i]));
        assert(MEMF(r->storage) == port_defaults[i]);
    }
    /* The frame-rate list (level 0) and choice (profile) as engine strings, empty until copied. */
    assert(!void_port_console_enabled() && void_port_filter(0)==2 && void_port_filter(1)==1 && void_port_sharpness()==.25f);
    MEMF(port_storage+4*PORT_CONSOLE)=1;assert(void_port_console_enabled());
    MEMF(port_storage+4*PORT_CONSOLE)=NAN;assert(!void_port_console_enabled());
    MEMF(port_storage+4*PORT_WORLD_FILTER)=100;MEMF(port_storage+4*PORT_UI_FILTER)=100;
    assert(void_port_filter(0)==3&&void_port_filter(1)==4);
    MEMF(port_storage+4*PORT_SHARPNESS)=-1;assert(void_port_sharpness()==0);
    MEMF(port_storage+4*PORT_SHARPNESS)=NAN;assert(void_port_sharpness()==.25f);
    assert(void_port_combat_fit());
    MEMF(port_storage+4*PORT_COMBAT_FIT)=0;assert(!void_port_combat_fit());
    MEMF(port_storage+4*PORT_COMBAT_FIT)=-3;assert(!void_port_combat_fit());
    MEMF(port_storage+4*PORT_COMBAT_FIT)=NAN;assert(void_port_combat_fit());
    MEMF(port_storage+4*PORT_COMBAT_FIT)=1;assert(void_port_combat_fit());
    /* SPLIT_CHECKS */
    const registration *items=&registered[1+PORT_COUNT],*choice=&registered[2+PORT_COUNT];
    assert(!strcmp(items->name, "port_fps_items") && items->level == 0 && items->copier == 0x00499700u);
    assert(!strcmp(items->text, "20;30;40;45;60;90;120") && items->storage == port_text_storage);
    assert(!strcmp(choice->name, "port_fps_choice") && choice->level == 2 && choice->copier == 0x00499700u);
    assert(!strcmp(choice->text, "60") && choice->storage == port_text_storage + 12);
    /* Each storage is an empty engine string with an 8-byte buffer, as the engine's initializers make them. */
    assert(engine_allocations == 2 && void_port_fps_limit() == 60.0f);
    for (int i = 0; i < 2; ++i) {
        uint32_t text = port_text_storage + 12u * (uint32_t)i;
        assert(MEM32(text) && MEM32(text + 4) == MEM32(text) && MEM32(text + 8) == MEM32(text) + 8);
    }
    assert(live_blocks == blocks + 2 + UI_LIST);     /* storage only: names, texts and scratch are freed */
    engine_registers("net_port");
    assert(registrations == PORT_COUNT+4+UI_LIST && !strcmp(registered[PORT_COUNT+3+UI_LIST].name, "net_port") && g_eax == 0x1000u+PORT_COUNT+4+UI_LIST);
    /* The frame pump applies and reports each change once, clamped to its range. */
    void_port_settings_pump();
    assert(ui_sets == 1 && ui_applied == 1.25f && render_sets == 1 && render_applied == 0.6f && notifications == 5);
    assert(notified_which[0] == 0 && notified_value[0] == 1.25f && notified_which[1] == 1 && notified_value[1] == 0.6f);
    assert(notified_which[2]==4 && notified_value[2]==0 && notified_which[3]==2 && notified_value[3]==2);
    assert(notified(3, 60.0f) && void_port_camera_sensitivity() == 2.0f);
    void_port_settings_pump(); assert(ui_sets == 1 && render_sets == 1 && notifications == 5);
    MEMF(port_storage) = 1.5f; void_port_settings_pump();
    assert(ui_sets == 2 && ui_applied == 1.5f && render_sets == 1 && notifications == 6 && notified(0, 1.5f));
    MEMF(port_storage + 4) = 5; void_port_settings_pump();
    assert(render_sets == 2 && render_applied == 1.0f && notifications == 7 && notified(1, 1.0f));
    MEMF(port_storage + 4) = 2; void_port_settings_pump(); assert(render_sets == 2 && notifications == 7);
    MEMF(port_storage + 8) = 0.1f; void_port_settings_pump();
    assert(ui_sets == 2 && render_sets == 2 && notifications == 8 && notified(2, 0.25f) && void_port_camera_sensitivity() == 0.25f);
    MEMF(port_storage + 8) = 9; assert(void_port_camera_sensitivity() == 4.0f);
    MEMF(port_storage + 8) = NAN; assert(void_port_camera_sensitivity() == 2.0f);
    void_port_settings_pump(); assert(notifications == 9 && notified(2, 2.0f));
    MEMF(port_storage) = 0.1f; void_port_settings_pump(); assert(ui_applied == 0.5f && notified(0, 0.5f));
    MEMF(port_storage + 4) = 0.1f; void_port_settings_pump(); assert(render_applied == 0.25f && notified(1, 0.25f));
    /* Every value the options pages offer reaches the game unclamped. */
    for (int which = 0; which < 7; ++which) for (int i = 0; i < option_counts[which]; ++i) {
        float value = option_values[which][i];
        MEMF(port_storage + 4u * (uint32_t)which) = value; void_port_settings_pump();
        if (which == 0) assert(ui_applied == value);
        if (which == 1) assert(render_applied == value);
        if (which == 2) assert(void_port_camera_sensitivity() == value);
        if (which < 3) assert(port_applied[which] == value);
        else if (which == 3) assert(void_port_fps_limit() == 60.0f);   /* the limit reads port_fps_choice */
        else if (which < 6) assert(void_port_cursor_offset(which == 5) == value);
        else assert(void_port_touch_cursor() == (value >= 0.5f));
    }
    choose("90"); assert(void_port_fps_limit() == 90.0f);
    choose("120"); assert(void_port_fps_limit() == 120.0f);
    choose("30"); assert(void_port_fps_limit() == 30.0f);
    choose("x60"); assert(void_port_fps_limit() == 60.0f);
    choose("1000"); assert(void_port_fps_limit() == 60.0f);
    choose("12"); assert(void_port_fps_limit() == 12.0f);
    choose("20");void_port_settings_pump();assert(notified(3,20.0f));
    int before_notifications=notifications;void_port_settings_pump();assert(notifications==before_notifications);
    choose("241");void_port_settings_pump();assert(notified(3,60.0f));
    assert(!void_port_army_actions());
    /* The engine's value is set (the options page and profile read it), then saved as the
     * options page does; the guest registers and stack stay as they were. */
    int sets_before = engine_sets;
    uint32_t army_esp = g_esp, army_ebx = g_ebx;
    void_port_enable_army_actions();void_port_settings_pump();
    assert(void_port_army_actions()&&notified(4,1)&&profile_saves==1&&engine_sets==sets_before+1);
    assert(g_esp == army_esp && g_ebx == army_ebx);
    /* CUTOUT_CHECKS */
    MEM32(port_text_storage + 16) = MEM32(port_text_storage + 12) - 1; assert(void_port_fps_limit() == 60.0f);
    MEMF(port_storage + 28) = 1; assert(void_port_lan_vpn());
    MEMF(port_storage + 28) = 0; assert(!void_port_lan_vpn());
    MEMF(port_storage + 28) = NAN; assert(!void_port_lan_vpn());
    MEMF(port_storage + 16) = -3; assert(void_port_cursor_offset(0) == -0.2f);
    MEMF(port_storage + 20) = 3; assert(void_port_cursor_offset(1) == 0.2f);
    MEMF(port_storage + 16) = NAN; assert(void_port_cursor_offset(0) == 0.0f);
    MEMF(port_storage + 24) = NAN; assert(!void_port_touch_cursor());
#if UI_LIST
    {   /* ToE: the interface scale list (port_ui_scale_item, an index) beside its value. */
        const registration *list = &registered[3 + PORT_COUNT];
        assert(!strcmp(list->name, "port_ui_scale_item") && list->level == 2 && list->copier == 0x00499630u);
        assert(list->value == 3.0f && !strcmp(list->text, "3") && list->storage == port_ui_item_storage);
        /* A slider profile's value shows its nearest item and is kept as saved. */
        int set_calls = engine_sets, blocks_now = live_blocks;
        uint32_t esp = g_esp, ebx = g_ebx;
        /* First sync must preserve an old profile's raw scale over the seeded index. */
        port_ui_list_synced = 0; MEMF(port_ui_item_storage) = 6;
        MEMF(port_storage) = 1.25f; void_port_settings_pump();
        assert(MEMF(port_ui_item_storage) == 3.0f && MEMF(port_storage) == 1.25f && ui_applied == 1.25f);
        /* Through the engine's setter (menus and the profile read its value), registers and heap kept. */
        assert(engine_sets > set_calls && live_blocks == blocks_now && g_esp == esp && g_ebx == ebx);
        MEMF(port_storage) = 1.1f; void_port_settings_pump();
        assert(MEMF(port_ui_item_storage) == 2.0f && MEMF(port_storage) == 1.1f && ui_applied == 1.1f);
        /* The player picks an item: its value applies, once. */
        MEMF(port_ui_item_storage) = 4; void_port_settings_pump();
        assert(MEMF(port_storage) == 1.5f && ui_applied == 1.5f && notified(0, 1.5f));
        int sets = ui_sets; void_port_settings_pump();
        assert(ui_sets == sets && MEMF(port_ui_item_storage) == 4.0f && MEMF(port_storage) == 1.5f);
        /* An old profile loaded over it changes only the value. */
        MEMF(port_storage) = 0.75f; void_port_settings_pump();
        assert(MEMF(port_ui_item_storage) == 1.0f && ui_applied == 0.75f);
        /* A new profile with both: the item decides. */
        MEMF(port_storage) = 1.0f; MEMF(port_ui_item_storage) = 6; void_port_settings_pump();
        assert(MEMF(port_storage) == 2.0f && ui_applied == 2.0f);
        /* Invalid indices fall back to the value's item; the value stays. */
        MEMF(port_ui_item_storage) = NAN; void_port_settings_pump();
        assert(MEMF(port_ui_item_storage) == 6.0f && MEMF(port_storage) == 2.0f);
        MEMF(port_ui_item_storage) = 9; void_port_settings_pump();
        assert(MEMF(port_ui_item_storage) == 6.0f && MEMF(port_storage) == 2.0f);
        MEMF(port_ui_item_storage) = -1; MEMF(port_storage) = NAN; void_port_settings_pump();
        assert(MEMF(port_ui_item_storage) == 3.0f);   /* the seeded 1.25 default */
    }
#endif
    assert(!port_lock);
    /* Accepting the Java suggestion queues a guest-thread update and persists the engine value. */
    MEMF(port_storage + 4 * PORT_RENDER) = .8f;
    void_port_settings_pump();
    int saves_before_restore = profile_saves, sets_before_restore = engine_sets;
    void_port_request_render_scale_restore();
    assert(MEMF(port_storage + 4 * PORT_RENDER) == .8f && engine_sets == sets_before_restore);
    void_port_settings_pump();
    assert(MEMF(port_storage + 4 * PORT_RENDER) == 1.0f && render_applied == 1.0f);
    assert(!strcmp(last_set, "port_render_scale") && profile_saves == saves_before_restore + 1);
    assert(notified(PORT_RENDER, 1.0f));
    void_port_settings_pump();
    assert(profile_saves == saves_before_restore + 1 && !port_restore_render_pending && !port_lock);
    puts("PASS actual port settings: frame-rate strings from display rates, LAN VPN switch, Java seeds, first registration adds port_ui/render/camera as level-2 profile floats with %g defaults (caller registers kept), later ones pass through, pump applies/reports each change once with UI/render/camera clamps and every options value");
    return 0;
}
'''


class PortSettingsTest(unittest.TestCase):
    def test_numeric_comboboxes_only_bind_item_indices(self):
        # Native OPTION_COMBO_BOX stores the index; only scrollers use Items/Value.
        from editions import game_directory
        for edition in ("toe", "vanilla", "hof"):
            original, _ = port_ui.source_resource(game_directory(edition), port_ui.UICONSTS, edition)
            tree = ET.fromstring(port_ui.patch_uiconsts(original, edition))
            world = tree.find(".//Options/Item[ID='port_world_filter']")
            self.assertEqual([item.text for item in world.findall("Items/Item/Value")], ["0", "1", "2", "3"])
            self.assertEqual(world.findtext("DefaultValue1"), "2")
            label = world.findall("Items/Item/NameFileRef")[3].get("href")
            self.assertEqual(port_ui.texts(edition)["UI/" + label].decode("utf16"), "SGSR 1")
            def shadow_sizes(xml):
                row = xml.find(".//Item[GlobalVarName='gfx_depth_tex_resolution']")
                return [int(item.text) for item in row.findall("Values/Item")]
            self.assertEqual(shadow_sizes(ET.fromstring(original)), [512, 512, 512, 1024, 1024])
            self.assertEqual(shadow_sizes(tree), [512, 512, 512, 1024, 2048])
            for option in tree.findall(".//Options/Item"):
                if (option.findtext("ID", "").startswith("port_") and
                        option.findtext("Type") == "OPTION_COMBO_BOX" and
                        option.findtext("UseItemNameAsValue") == "false"):
                    values = [float(item.findtext("Value")) for item in option.findall("Items/Item")]
                    self.assertEqual(values, list(range(len(values))), (edition, option.findtext("ID")))

    def test_additional_category_and_launcher_buttons(self):
        game = __import__("json").loads((ROOT / "port.json").read_text(encoding="utf8"))["game_directory"]
        original, _ = port_ui.source_resource(game, port_ui.UICONSTS)
        tree = ET.fromstring(port_ui.patch_uiconsts(original))
        categories = tree.findall("GameOptions/Categories/Item")
        self.assertEqual([c.findtext("ID") for c in categories], ["game", "video_audio", "port_additional", "port_graphics"])
        for category in categories[:2]:
            self.assertFalse(any(o.findtext("ID", "").startswith("port_") for o in category.findall(".//Options/Item")))
        self.assertEqual([[o.findtext("ID") for o in page.findall("Options/Item")] for page in categories[2].findall("Pages/Item")],
                         [["port_ui_scale", "port_cutout_margin", "port_lan_vpn", "port_console", "port_army_actions"],
                          ["port_camera_sensitivity", "port_cursor_offset_x", "port_cursor_offset_y", "port_touch_cursor",
                           "port_split_hints", "port_split_zones", "port_fast_ai", "port_combat_confirm", "port_attack_hints",
                           "port_combat_route"]])
        self.assertEqual([[o.findtext("ID") for o in page.findall("Options/Item")] for page in categories[3].findall("Pages/Item")],
                         [["port_render_scale", "port_fps_limit", "port_world_filter", "port_sharpness", "port_ui_filter"],
                          ["port_lod_fix", "port_fog", "port_battle_blur", "port_shadow_fix"]])
        self.assertEqual([page.findtext("ID") for page in categories[3].findall("Pages/Item")], ["port_video", "port_effects"])
        for name, default in (("port_lod_fix", "0"), ("port_fog", "1"), ("port_battle_blur", "0"), ("port_shadow_fix", "0")):
            item = categories[3].find(f".//Options/Item[ID='{name}']")
            self.assertEqual((item.findtext("Type"), item.findtext("GlobalVar1"), item.findtext("DefaultValue1")),
                             ("OPTION_CHECK_BOX", name, default))
        kinds = {o.findtext("ID"): o.findtext("Type") for c in categories[2:] for o in c.findall(".//Options/Item")}
        self.assertEqual((kinds["port_render_scale"], kinds["port_ui_scale"], kinds["port_fps_limit"]),
                         ("OPTION_SCROLLER", "OPTION_COMBO_BOX", "OPTION_COMBO_BOX"))
        # The interface scale is a list bound to its item index, in every edition.
        scale = categories[2].find(".//Options/Item[ID='port_ui_scale']")
        self.assertEqual((scale.findtext("GlobalVar1"), scale.findtext("DefaultValue1")), ("port_ui_scale_item", "6"))
        self.assertEqual([port_ui.texts()[f"UI/Consts/GameOptions/Port_port_ui_scale/Item{i:02d}.txt"].decode("utf16")
                          for i in range(7)], ["50%", "75%", "100%", "125%", "150%", "175%", "200%"])
        for edition in ("vanilla", "hof"):
            legacy = ET.fromstring(port_ui.patch_uiconsts(original, edition)).find(".//Options/Item[ID='port_ui_scale']")
            self.assertEqual((legacy.findtext("Type"), legacy.findtext("GlobalVar1"), legacy.findtext("DefaultValue1")),
                             ("OPTION_COMBO_BOX", "port_ui_scale_item", "6"))
        # The cutout margin is a list of three, bound to its item index, default "description screens".
        cutout = categories[2].find(".//Options/Item[ID='port_cutout_margin']")
        self.assertEqual((cutout.findtext("Type"), cutout.findtext("GlobalVar1"), cutout.findtext("DefaultValue1"),
                          cutout.findtext("UseItemNameAsValue")),
                         ("OPTION_COMBO_BOX", "port_cutout_margin", "1", "false"))
        self.assertEqual([item.findtext("Value") for item in cutout.findall("Items/Item")], ["0", "1", "2"])
        prefix = "UI/Consts/GameOptions/Port_port_cutout_margin/"
        self.assertEqual([port_ui.texts()[f"{prefix}Item{i:02d}.txt"].decode("utf16") for i in range(3)],
                         ["Нет", "Экраны описаний", "Всегда"])
        self.assertEqual(port_ui.texts()[prefix + "Name.txt"].decode("utf16"), "Отступ от выреза")
        self.assertIn("«Всегда»", port_ui.texts()[prefix + "Tooltip.txt"].decode("utf16"))
        for edition in ("vanilla", "hof"):   # 1.6/2.1 have the same list (TECHDEBT-LEGACY T25)
            legacy = ET.fromstring(port_ui.patch_uiconsts(original, edition))
            pages = legacy.findall("GameOptions/Categories/Item[ID='port_additional']/Pages/Item")
            self.assertEqual([o.findtext("ID") for o in pages[0].findall("Options/Item")][:2],
                             ["port_ui_scale", "port_cutout_margin"])
            self.assertEqual(port_ui.texts(edition)[prefix + "Item01.txt"].decode("utf16"), "Экраны описаний")
        native = (ROOT / "android/host/port_settings.c").read_text(encoding="utf8")
        items = next(o for o in port_ui.OPTIONS if o[0] == "port_ui_scale")[7]
        self.assertIn("port_ui_items[] = { " + ", ".join(f"{v!r}f" for v in items) + " };", native)
        self.assertEqual((kinds["port_touch_cursor"], kinds["port_lan_vpn"]), ("OPTION_CHECK_BOX",) * 2)
        fit = categories[2].find(".//Options/Item[ID='port_combat_fit']")
        self.assertIsNone(fit)
        option = next(o for o in port_ui.OPTIONS if o[0] == "port_combat_fit")
        self.assertEqual((option[7], option[8]), ((0.0, 1.0), 1))
        self.assertNotIn("UI/Consts/GameOptions/Port_port_combat_fit/Name.txt", port_ui.texts())
        for name in ("port_split_hints", "port_split_zones", "port_combat_route"):
            item = categories[2].find(f".//Options/Item[ID='{name}']")
            self.assertEqual((item.findtext("Type"), item.findtext("GlobalVar1"), item.findtext("DefaultValue1")),
                             ("OPTION_CHECK_BOX", name, "1"))
        for name in ("port_combat_confirm", "port_attack_hints"):
            item = categories[2].find(f".//Options/Item[ID='{name}']")
            self.assertEqual((item.findtext("Type"), item.findtext("GlobalVar1"), item.findtext("DefaultValue1")),
                             ("OPTION_CHECK_BOX", name, "0"))
        # Native battle mode disables page zero as a unit; all battlefield toggles must stay on page one.
        controls = categories[2].find("Pages/Item[ID='port_controls']/Options")
        labels = {"port_combat_confirm": "Подтверждение приказов", "port_attack_hints": "Подсказки особых атак",
                  "port_combat_route": "Путь и направление атаки"}
        self.assertEqual([item.findtext("ID") for item in list(controls)[-3:]], list(labels))
        for name, label in labels.items():
            self.assertIsNotNone(controls.find(f"Item[ID='{name}']"))
            self.assertEqual(port_ui.texts()[f"UI/Consts/GameOptions/Port_{name}/Name.txt"].decode("utf16"), label)
            self.assertGreater(len(port_ui.texts()[f"UI/Consts/GameOptions/Port_{name}/Tooltip.txt"].decode("utf16")), len(label))
        rates = categories[3].find(".//Options/Item[ID='port_fps_limit']")
        self.assertEqual((rates.findtext("ItemsGlobalVar"), rates.findtext("UseItemNameAsValue"), rates.findtext("GlobalVar1")),
                         ("port_fps_items", "true", "port_fps_choice"))
        for edition in ("vanilla", "hof"):
            for index in (2, 3):
                legacy = ET.fromstring(port_ui.patch_uiconsts(original, edition)).findall("GameOptions/Categories/Item")[index]
                fit = legacy.find(".//Options/Item[ID='port_combat_fit']")
                self.assertIsNone(fit)
                toe = ET.fromstring(ET.tostring(categories[index]))
                # Only the interface scale may differ (checked above).
                for category in (legacy, toe):
                    for page in category.findall(".//Options"):
                        for option in page.findall("Item[ID='port_ui_scale']"):
                            page.remove(option)
                ET.indent(legacy); ET.indent(toe)
                self.assertEqual(ET.tostring(legacy), ET.tostring(toe))
            self.assertIn("UI/Consts/GameOptions/Port_port_split_hints/Name.txt", port_ui.texts(edition))
        for category in categories[2:]:
            self.assertEqual(len(category.findall("Pages/Item")), 2)  # Native two-column templates have valid initial widths.
        self.assertEqual(tree.findtext(".//Options/Item[ID='tooltip_delay']/DefaultValue1"), "0")
        members = port_ui.launcher_buttons(game)
        self.assertNotIn("UI/PortExitLauncher.(WindowMSButton).xdb", members)
        self.assertNotIn("UI/ExitGameQuestion.(WindowScreenShared).xdb", members)
        for name, visible in (("PortOptionsLauncher", "false"),):
            button = ET.fromstring(members[f"UI/{name}.(WindowMSButton).xdb"])
            self.assertEqual(button.findtext("Visible"), visible)
            self.assertEqual(button.findtext("Placement/Size/First/x"), "122")
            self.assertEqual(len(button.find("GameMessageReactions")), 0)
            self.assertIn("PortLauncher.(UISDirectRunReaction)", button.find("ButtonStates/Item/CommandsOnEnterState/Commands/Item").get("href"))
        self.assertEqual(port_ui.texts()["UI/Consts/GameOptions/PortAdditional.txt"].decode("utf16"), "Дополнительные")
        self.assertEqual(port_ui.texts()["UI/Consts/GameOptions/PortGraphics.txt"].decode("utf16"), "Доп. графика")

    def test_battle_controls_fit_above_native_menu_buttons(self):
        from editions import game_directory
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                game = game_directory(edition)
                def resource(name):
                    return ET.fromstring(port_ui.source_resource(game, 'UI/GameOptions/' + name, edition)[0])
                tree = ET.fromstring(port_ui.patch_uiconsts(port_ui.source_resource(game, port_ui.UICONSTS, edition)[0], edition))
                pages = tree.find("GameOptions/Categories/Item[ID='port_additional']/Pages")
                self.assertEqual([page.findtext('ID') for page in pages], ['port_interface', 'port_controls'])
                graphics = tree.find("GameOptions/Categories/Item[ID='port_graphics']/Pages")
                self.assertEqual([page.findtext('ID') for page in graphics], ['port_video', 'port_effects'])
                controls = max((page.findall('Options/Item') for page in (*pages, *graphics)), key=len)
                heights = {
                    'OPTION_SCROLLER': int(resource('Templates/ScrollBar/ScrollBarPanel.(WindowSimple).xdb').findtext('Placement/Size/First/y')),
                    'OPTION_CHECK_BOX': int(resource('Templates/CheckBox/CheckBoxPanel.(WindowSimple).xdb').findtext('Placement/Size/First/y')),
                }
                top = int(resource('PageCont.(WindowScrollableContainer).xdb').findtext('Placement/LowerMargin/First/y'))
                bottom = top + sum(heights[item.findtext('Type')] for item in controls)
                buttons = port_ui.launcher_buttons(game, edition)
                for name in ('PortOptionsLauncher', 'PortSkipHints'):
                    button = ET.fromstring(buttons[f'UI/{name}.(WindowMSButton).xdb'])
                    self.assertLessEqual(bottom, int(button.findtext('Placement/Position/First/y')))

    def test_original_and_vanilla_category_spacing_keep_the_replay_anchor(self):
        from editions import game_directory
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                game = game_directory(edition)
                members = port_ui.launcher_buttons(game, edition)
                replay = 'UI/GameOptions/CombatReplay.(WindowMSButton).xdb'
                if edition == 'hof':
                    self.assertNotIn(replay, members)
                    continue
                back = 'UI/GameOptions/Back.(WindowMSButton).xdb'
                def y(data):
                    return int(ET.fromstring(data).findtext('Placement/Position/First/y'))
                original_back = y(port_ui.source_resource(game, back, edition)[0])
                original_replay = y(port_ui.source_resource(game, replay, edition)[0])
                self.assertEqual(y(members[back]), original_back + 80)
                self.assertEqual(y(members[replay]), original_replay + 80)
                self.assertEqual(y(members[back]) - y(members[replay]), original_back - original_replay)

    def test_activity_persists_and_seeds(self):
        source = (ROOT / "android/app/src/org/homm5/port/GameActivity.java").read_text(encoding="utf8")
        methods = function(source, "    private float savedFloat(")
        methods += function(source, "    private static void onPortSetting(").replace("GameActivity activity", "PortSettingsCheck activity")
        start = source.index("        nativeUiScale(savedFloat(")
        end = source.index("\n", source.index("        nativeCameraSensitivity(savedFloat(")) + 1
        seeds = source[start:end]
        self.assertEqual(len(re.findall(r"\bnative\w+\(savedFloat\(", seeds)), 3, seeds)
        self.assertLess(start, source.index("        nativeStart("))    # seeded before the game starts
        out = ROOT / "build/java-port-settings-check"
        out.mkdir(parents=True, exist_ok=True)
        fixture = out / "PortSettingsCheck.java"
        fixture.write_text(JAVA_FIXTURE.replace("    /* ACTUAL_METHODS */", methods).replace("        /* ACTUAL_SEEDS */", seeds), encoding="utf8")
        subprocess.run([str(JAVA / "javac.exe"), "--release", "8", "-encoding", "UTF-8", "-d", str(out), str(fixture)], check=True)
        subprocess.run([str(JAVA / "java.exe"), "-ea", "-cp", str(out), "PortSettingsCheck"], check=True)

    def test_cold_start_initializes_preferences_before_overlay_and_native_seeds_all_editions(self):
        app = ROOT / "android/app/src/org/homm5/port"
        source = (app / "GameActivity.java").read_text(encoding="utf8")
        start = function(source, "    private void startGame(")
        # Execute the real initialization/read statements in source order, starting with the
        # production null fields. The older seed-only fixture initializes preferences eagerly.
        statements = [line.strip() for line in start.splitlines() if
                      "combatOverlay = new CombatOverlay(" in line or
                      "preferences = getSharedPreferences(" in line or "savedFloat(" in line]
        self.assertTrue(all(line.endswith(";") for line in statements), statements)
        self.assertEqual(sum("savedFloat(" in line for line in statements), start.count("savedFloat("))
        self.assertEqual(sum("preferences = getSharedPreferences(" in line for line in statements), 1)
        overlay_seed = next(line for line in statements if "combatOverlay.setUiScale(savedFloat(" in line)
        mutant = [line for line in statements if line != overlay_seed]
        constructor = next(i for i, line in enumerate(mutant) if "combatOverlay = new CombatOverlay(" in line)
        mutant.insert(constructor + 1, overlay_seed)
        fields = "\n".join(re.findall(r"(?m)^    private (?:SharedPreferences preferences|CombatOverlay combatOverlay);$", source))
        self.assertEqual(len(fields.splitlines()), 2)
        methods = function(source, "    private float savedFloat(") + function(source, "    protected String gameEdition(")
        harness = r'''
package org.homm5.port;
import java.util.function.IntConsumer;
public class GameActivity {
    static final int MODE_PRIVATE=0;
    /* FIELDS */
    static final class SharedPreferences {
        final String name;final float scale;
        SharedPreferences(String name) {
            this.name=name;
            scale=name.equals("port_settings")?1.25f:name.equals("port_settings-vanilla")?.75f:1.75f;
        }
        float getFloat(String key,float fallback) {
            return key.equals("ui_scale")?scale:key.equals("render_scale")?.6f:key.equals("camera_sensitivity")?2:fallback;
        }
    }
    static final class CombatOverlay {
        float scale;int updates;
        CombatOverlay(Object activity,boolean russian,IntConsumer action) {assert activity!=null&&action!=null;}
        void setUiScale(float value) {scale=value;++updates;}
    }
    int opened,nativeCalls;float nativeUi,nativeRender,nativeCamera,frameRate;
    SharedPreferences getSharedPreferences(String name,int mode) {assert mode==MODE_PRIVATE;++opened;return new SharedPreferences(name);}
    String cheatText(String en,String ru) {return en;}
    static void nativeCombatConfirm(int generation) {throw new AssertionError("startup must not confirm an order");}
    void nativeUiScale(float value) {nativeUi=value;++nativeCalls;}
    void nativeRenderScale(float value) {nativeRender=value;++nativeCalls;}
    void nativeCameraSensitivity(float value) {nativeCamera=value;++nativeCalls;}
    /* METHODS */
    private void startGame() { /* STARTUP */ }
    private void prematureOverlaySeed() { /* MUTANT */ }
    static void check(GameActivity activity,int edition,boolean broken) {
        assert activity.preferences==null&&activity.combatOverlay==null&&activity.opened==0;
        if(broken) {
            try {activity.prematureOverlaySeed();throw new AssertionError("premature seed did not reproduce cold-start failure");}
            catch(NullPointerException expected) {
                assert expected.getStackTrace()[0].getMethodName().equals("savedFloat");
                assert activity.opened==0&&activity.nativeCalls==0;
            }
            return;
        }
        activity.startGame();
        String[] names={"port_settings","port_settings-vanilla","port_settings-hof"};
        float[] scales={1.25f,.75f,1.75f};
        assert activity.opened==1&&activity.preferences.name.equals(names[edition]);
        assert activity.combatOverlay.updates==1&&activity.combatOverlay.scale==scales[edition];
        assert activity.nativeCalls==3&&activity.nativeUi==scales[edition]&&activity.nativeRender==.6f&&activity.nativeCamera==2;
    }
    public static void main(String[] args) {
        check(new GameActivity(),0,false);check(new VanillaGameActivity(),1,false);check(new HofGameActivity(),2,false);
        check(new GameActivity(),0,true);check(new VanillaGameActivity(),1,true);check(new HofGameActivity(),2,true);
        System.out.println("PASS actual shared cold-start ordering: null initial preferences, all-edition subclasses/profile names, overlay/native seeds, premature-read NPE negative control");
    }
}
'''
        out = ROOT / "build/tests/combat-overlay-cold-start"
        out.mkdir(parents=True, exist_ok=True)
        fixture = out / "GameActivity.java"
        fixture.write_text(harness.replace("/* FIELDS */", fields).replace("/* METHODS */", methods)
                           .replace("/* STARTUP */", "\n".join(statements))
                           .replace("/* MUTANT */", "\n".join(mutant)), encoding="utf8")
        actual = [app / name for name in ("Games.java", "VanillaGameActivity.java", "HofGameActivity.java")]
        subprocess.run([str(JAVA / "javac.exe"), "--release", "8", "-encoding", "UTF-8", "-d", str(out),
                        str(fixture), *map(str, actual)], check=True)
        subprocess.run([str(JAVA / "java.exe"), "-ea", "-cp", str(out), "org.homm5.port.GameActivity"], check=True)

    def test_native_registration_and_pump(self):
        import json
        import port_patches
        for edition in ("toe", "vanilla", "hof"):
            with self.subTest(edition=edition):
                self.native_registration_and_pump(edition, port_patches, json)

    def native_registration_and_pump(self, edition, port_patches, json):
        path = ROOT / "android/host/port_settings.c"
        addresses = {}
        if edition != "toe":   # 1.6/2.1: the contract-adapted source with their registration, copiers and allocator
            path, _ = port_patches.adapt_host_source(path, ROOT / "build/tests" / ("port-settings-" + edition), edition)
            addresses = json.loads((ROOT / "config" / (edition + ".patches.json")).read_text(encoding="utf-8"))["addresses"]
        source = path.read_text(encoding="utf-8")
        for name in ("host.h", "touch.h"):
            source = source.replace(f'#include "{name}"\n', "")
        options = {option[0]: option for option in port_ui.options(edition)}
        names = ("port_ui_scale", "port_render_scale", "port_camera_sensitivity", "port_fps_limit", "port_cursor_offset_x", "port_cursor_offset_y", "port_touch_cursor")
        self.assertEqual(set(options), set(names) | {"port_lan_vpn", "port_console", "port_world_filter", "port_ui_filter", "port_sharpness", "port_split_hints", "port_split_zones", "port_combat_confirm", "port_attack_hints", "port_combat_route", "port_lod_fix", "port_fog", "port_battle_blur", "port_fast_ai", "port_army_actions", "port_shadow_fix", "port_cutout_margin"})
        rows, counts = [], []
        for name in names:
            values = options[name][7]
            self.assertEqual(values[options[name][8]], 60.0 if name == "port_fps_limit" else 2.0 if name == "port_ui_scale" else 0.0 if name.startswith("port_cursor_") or name == "port_touch_cursor" else 1.0)
            rows.append("{" + ",".join(f"{value!r}f" for value in values) + "}")
            counts.append(str(len(values)))
        harness = NATIVE_HARNESS.replace("/* OPTION_VALUES */", ",".join(rows)).replace("/* OPTION_COUNTS */", ",".join(counts))
        harness = harness.replace("/* SPLIT_NAMES */", ', "port_split_hints", "port_split_zones", "port_combat_confirm", "port_attack_hints", "port_combat_route", "port_lod_fix", "port_fog", "port_battle_blur", "port_fast_ai", "port_army_actions", "port_shadow_fix", "port_cutout_margin"')
        lod_default = 0
        harness = harness.replace("EXPECTED_LOD_DEFAULT", str(lod_default))
        harness = harness.replace("/* SPLIT_DEFAULTS */", ', "1", "1", "0", "0", "1", "0", "1", "0", "1", "0", "0", "1"')
        # The cutout margin (a combobox item index, default 1 = description screens) reaches
        # touch_scale.c once per change, clamped and rounded; profiles store the index.
        self.assertEqual(options["port_cutout_margin"][7:9], ((0.0, 1.0, 2.0), 1))
        harness = harness.replace("    /* CUTOUT_CHECKS */", r'''
    assert(void_port_cutout_margin() == 1 && cutout_applied == 1 && cutout_sets == 1);
    void_port_settings_pump(); assert(cutout_sets == 1);
    const float cutout_values[] = {0, 2, 1, 7, -3, NAN, 0.4f, 1.6f};
    const int cutout_modes[] = {0, 2, 1, 2, 0, 1, 0, 2};
    for (int i = 0; i < 8; ++i) {
        int sets = cutout_sets;
        MEMF(port_storage + 4 * PORT_CUTOUT) = cutout_values[i]; void_port_settings_pump();
        assert(void_port_cutout_margin() == cutout_modes[i] && cutout_applied == cutout_modes[i]);
        assert(cutout_sets == sets + (i && cutout_modes[i] == cutout_modes[i - 1] ? 0 : 1));
        void_port_settings_pump(); assert(cutout_sets == sets + (i && cutout_modes[i] == cutout_modes[i - 1] ? 0 : 1));
    }
    MEMF(port_storage + 4 * PORT_CUTOUT) = 1; void_port_settings_pump(); assert(cutout_applied == 1);
''')
        checks = ''
        for name in ("hints", "zones"):
            index = "PORT_SPLIT_" + name.upper()
            checks += f'assert(void_port_split_{name}());\n'
            checks += f'MEMF(port_storage+4*{index})=0;assert(!void_port_split_{name}());\n'
            checks += f'MEMF(port_storage+4*{index})=NAN;assert(void_port_split_{name}());\n'
            checks += f'MEMF(port_storage+4*{index})=1;\n'
        self.assertEqual(options["port_combat_route"][7:9], ((0.0, 1.0), 1))
        checks += 'assert(void_port_combat_route());\n'
        for value, enabled in ((0, False), (-1, False), ("NAN", True), ("0.49f", False), ("0.5f", True), (2, True)):
            checks += f'MEMF(port_storage+4*PORT_COMBAT_ROUTE)={value};assert({"" if enabled else "!"}void_port_combat_route());\n'
        checks += 'MEMF(port_storage+4*PORT_COMBAT_ROUTE)=1;\n'
        for name in ("combat_confirm", "attack_hints", "army_actions"):
            index = "PORT_" + name.upper()
            default = 0
            self.assertEqual(options["port_" + name][7:9], ((0.0, 1.0), default))
            checks += f'assert({"" if default else "!"}void_port_{name}());\n'
            for value, enabled in ((0, False), (1, True), (-1, False), ("NAN", bool(default)), ("0.49f", False), ("0.5f", True)):
                checks += f'MEMF(port_storage+4*{index})={value};assert({"" if enabled else "!"}void_port_{name}());\n'
            checks += f'MEMF(port_storage+4*{index})=0;\n'
        for name, default in (("lod_fix", lod_default), ("fog", 1), ("battle_blur", 0), ("fast_ai", 1)):
            index = "PORT_" + name.upper()
            self.assertEqual(options["port_" + name][7:9], ((0.0, 1.0), default))
            checks += f'assert({"" if default else "!"}void_port_{name}());\n'
            for value, enabled in ((0, False), (1, True), (-1, False), ("NAN", bool(default)), ("0.49f", False), ("0.5f", True)):
                checks += f'MEMF(port_storage+4*{index})={value};assert({"" if enabled else "!"}void_port_{name}());\n'
            checks += f'MEMF(port_storage+4*{index})={default};\n'
        harness = harness.replace("/* SPLIT_CHECKS */", checks)
        for toe in ("008791F0", "00499700", "00499630", "00C11400", "00C11900", "008353E0"):
            if edition != "toe":
                self.assertNotIn("0x" + toe + "u", source)
                harness = harness.replace("0x" + toe + "u", "0x" + addresses[toe] + "u").replace("sub_" + toe, "sub_" + addresses[toe])
        self.assertEqual(options["port_ui_scale"][1], "port_ui_scale_item")
        compile_probe("port_settings-" + edition, harness, {"port_settings_impl.h": source})

    def test_frame_limit_option_labels(self):
        option = next(row for row in port_ui.OPTIONS if row[0] == "port_fps_limit")
        self.assertEqual(option[7], (20.0, 30.0, 45.0, 60.0))
        text = port_ui.texts()
        prefix = "UI/Consts/GameOptions/Port_port_fps_limit/"
        self.assertEqual(text[prefix + "Item00.txt"].decode("utf-16"), "20 кадров/с")
        self.assertEqual(text[prefix + "Item03.txt"].decode("utf-16"), "60 кадров/с")
        self.assertIn(b"<GlobalVar1>port_fps_limit</GlobalVar1>", port_ui.option_xml(option))

    def test_loading_logo_layout(self):
        window = b'''<WindowSimple><Name>Logo</Name><Placement>
        <Position><First><x>2</x><y>0</y></First><Second>true</Second></Position>
        <Size><First><x>1024</x><y>768</y></First><Second>true</Second></Size>
        </Placement></WindowSimple>'''
        shared = b'<WindowSimpleShared><Background href="old"/><Children/></WindowSimpleShared>'
        with patch.object(port_ui, "source_resource", side_effect=[(window,"base"),(shared,"base")]):
            members = port_ui.loading_logo("unused")
        prefix = "UI/pwlscreen/"
        logo = ET.fromstring(members[prefix + "Logo.(WindowSimple).xdb"])
        width = int(logo.findtext("Placement/Size/First/x"))
        height = int(logo.findtext("Placement/Size/First/y"))
        y = int(logo.findtext("Placement/Position/First/y")) + (768-height)/2
        self.assertEqual(width/height, 1024/768)
        self.assertGreaterEqual(y, 0)
        self.assertLessEqual(y+height, 490)  # Above the map title/description.
        self.assertEqual(logo.findtext("Name"), "Logo")
        background = ET.fromstring(members[prefix + "PortLogo.(BackgroundSimpleScallingTexture).xdb"])
        self.assertEqual(background.findtext("Size/y"), "768")  # Original artwork crop.
        self.assertIn("FrontA2", background.find("Texture").get("href"))

    def test_scenario_selection_frame_is_transparent_in_every_edition(self):
        window = b'''<WindowSimple ObjectRecordID="1"><Name>selection</Name><Visible>true</Visible>
        <Priority>1</Priority><Shared href="old"/><Placement><Position><First><x>5</x><y>2</y></First>
        </Position></Placement></WindowSimple>'''
        shared = b'<WindowSimpleShared ObjectRecordID="2"><Flags><Transparent>false</Transparent></Flags><Background href="old"/></WindowSimpleShared>'
        icon = b'<WindowTextViewShared><Children/></WindowTextViewShared>'
        for edition in ("toe", "vanilla", "hof"):   # the same resources exist in every edition's data
            with self.subTest(edition=edition), patch.object(
                    port_ui, "source_resource", side_effect=[(window,"base"),(shared,"base"),(icon,"base")]):
                members = port_ui.scenario_selection("unused", edition)
                selected = ET.fromstring(members["UI/PortChoiceSelection.(WindowSimple).xdb"])
                self.assertEqual(selected.findtext("Name"), "PortChoiceSelection")
                self.assertEqual(selected.findtext("Visible"), "false")
                self.assertEqual(selected.findtext("Placement/Position/First/x"), "0")
                self.assertNotIn("ObjectRecordID", selected.attrib)
                style = ET.fromstring(members["UI/PortChoiceSelection.(WindowSimpleShared).xdb"])
                self.assertEqual(style.findtext("Flags/Transparent"), "true")
                self.assertTrue(style.find("Background").get("href").startswith("/UI/"))

    def test_jni_and_frame_wiring(self):
        java = (ROOT / "android/app/src/org/homm5/port/GameActivity.java").read_text(encoding="utf8")
        native = (ROOT / "android/host/android_main.c").read_text(encoding="utf-8")
        seeds = {}
        for name in ("nativeUiScale", "nativeRenderScale", "nativeCameraSensitivity"):
            self.assertRegex(java, r"private static native void " + name + r"\(float \w+\);")
            jni = re.search(r"JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_" + name + r"\(JNIEnv \*env, jobject self, jfloat (\w+)\)\n\{(.*?)\n\}", native, re.S)
            self.assertIsNotNone(jni, name)
            seeds[name] = re.search(r"void_port_set_default\((\d), " + jni[1] + r"\);", jni[2])[1]
        self.assertEqual(seeds, {"nativeUiScale": "0", "nativeRenderScale": "1", "nativeCameraSensitivity": "2"})
        callback = re.search(r"void void_android_settings_changed\(int which, float value\)\n\{(.*?)\n\}", native, re.S)[1]
        self.assertIn('GetStaticMethodID(env, (jclass)activity, "onPortSetting", "(IF)V")', callback)
        self.assertIn("CallStaticVoidMethod(env, (jclass)activity, callback, (jint)which, (jfloat)value)", callback)
        self.assertIn("    private static void onPortSetting(int which, float value) {", java)
        # The engine's registration binds to the native override; every frame pump applies changes.
        sys.path.insert(0, str(ROOT / "tools"))
        import build_android
        self.assertIn("sub_00C11400", build_android.NATIVE_OVERRIDES)
        pumps = (ROOT / "android/host/touch_queue.c").read_text(encoding="utf-8")
        for pump in ("void void_touch_pump(void)", "void void_touch_render_frame_pump(void)"):
            start = pumps.index(pump)
            self.assertIn("void_port_settings_pump();", pumps[start:pumps.index("\n}\n", start)], pump)


if __name__ == "__main__":
    unittest.main()
