/* Combat AI position evaluation without re-asking the same unit abilities.
 * Legacy editions default to the lifted path until their evaluation windows are proved.
 *
 * The combat AI thinks synchronously on the game thread ("CombatAI start think", 0x008D6A70): for every
 * candidate command it applies the command (0x00B0F550), scores the resulting position with
 * 0x00BFC2A0 and rolls the command back (vtable +8). The score (two 0x00BFBE50 calls, one per side)
 * estimates the damage of every attacker/target pair (0x00982010 > 0x009781E0), and each estimate asks
 * every unit of an army whether it has ability 52 (0x00978120) through the unit's HasAbility
 * (vtable +652, 0x008AECE0: `sub ecx, [ecx-4]; jmp 0x008A34C0`). HasAbility walks effect lists by
 * virtual calls and allocates and frees a vector each time; on a Pixel 10a it was 18% of all game-thread
 * time inside >90 ms battle frames (AI turns of up to 1 s, worst with area spells on the field).
 *
 * The score only reads the position: no command is applied or rolled back inside it (no path from
 * 0x00BFC2A0 reaches 0x00B0F550 or the think). So within one outermost 0x00BFC2A0 call, on the thread
 * that runs it, HasAbility(unit, id) is memoised by (this, id) with the register results the original
 * returned (eax; ecx/edx as it left them). The cache is invalidated when the outermost evaluation starts
 * and when it ends, so no answer crosses a command or a real game change. Exact results matter: LAN
 * battles compare combat checksums with the original game.
 *
 * The read-only call-path argument above is ToE's. Vanilla's 00838580 also
 * evaluates two sides (00838180), but generation boundaries alone do not prove
 * that every virtual prediction callback leaves effects and unit lifetimes
 * unchanged within that window. Its positive check-mode run is runtime evidence,
 * not a whole-program immutability proof. Keep that legacy acceptance open.
 *
 * Flag files in the user data folder: `ai_cache_on` opts Vanilla into the unproved memo window;
 * `ai_cache_off` keeps the original path (A/B measurements),
 * `ai_cache_check` runs the original on every hit too and logs each differing answer. */
#include "host.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>


#define HAS_ABILITY_THUNK 0x008AECE0u
#define CACHE_BITS 12
#define CACHE_PROBES 8

void sub_00BFC2A0_lifted(void);

static void_fn original_has_ability;
static int mode;                 /* 0 not installed, 1 cache, 2 cache + check, -1 off */
static int eval_depth;
static pid_t eval_thread;
static uint32_t eval_esp;       /* guest esp at the outermost evaluation entry (its return address) */
static uint32_t generation = 1;
static struct entry { uint32_t self, id, generation, eax, ecx, edx; } cache[1u << CACHE_BITS];
static struct { uint64_t evals, calls, hits, misses, mismatches; } stats;
static time_t next_report;
static struct { uint64_t calls, hits, mismatches; } text_stats;
static struct { uint64_t calls, native, mismatches; } skill_stats;
static struct { uint64_t calls, mismatches, flag_diffs, memo_hits, memo_mismatches; } effect_stats;

static void has_ability(void);
static void next_generation(void);

#ifndef HOMM5_LEGACY_UI
static void effect_install(void);
#else
/* Exact-count edition layout anchor. The wrapper always executes the original score,
 * including HoF's ret 16; no legacy score record layout is synthesized. */
#define AI_SCORE_PROLOGUE "\x83\xec\x0c\x53\x33\xdb\x55\x56"
static int legacy_ai_valid(void)
{
    const uint32_t score = 0x00BFC2A0u;
    return void_vm_readable(score, 8) && !memcmp((const void *)ADDR(score), AI_SCORE_PROLOGUE, 8) &&
        void_vm_readable(HAS_ABILITY_THUNK, 8) &&
        !memcmp((const void *)ADDR(HAS_ABILITY_THUNK), "\x2b\x49\xfc\xe9", 4) &&
        HAS_ABILITY_THUNK + 8u + MEM32(HAS_ABILITY_THUNK + 4u) == 0x008A34C0u;
}
#endif

static void install(void)
{
    char path[512];
#ifndef HOMM5_LEGACY_UI
    effect_install();
#else
    /* HoF's mapped 00A13AA0 score has a different provider/argument path from
     * Vanilla 00838580. Active duel AI did not exercise this memo window.
     * Until its live scope and effect-list immutability are proved, leave both
     * the score and HasAbility on their original paths (also in check mode). */
#ifdef HOMM5_EDITION
    if (HOMM5_EDITION[0] == 'h') {
#else
    {
#endif
        mode = -1;
        void_log("[ai-cache] off: legacy evaluation window unverified");
        return;
    }
    snprintf(path, sizeof path, "%s/ai_cache_on", void_data_dir());
    if (access(path, F_OK)) {
        mode = -1;
        void_log("[ai-cache] off: legacy evaluation window unverified");
        return;
    }
    if (!legacy_ai_valid()) {
        mode = -1;
        void_log("[ai-cache] legacy signature mismatch; lifted fallback");
        return;
    }
#endif
    snprintf(path, sizeof path, "%s/ai_cache_off", void_data_dir());
    if (!access(path, F_OK)) { mode = -1; void_log("[ai-cache] off (ai_cache_off)"); return; }
    original_has_ability = void_dispatch_find(HAS_ABILITY_THUNK);
    if (!original_has_ability) { mode = -1; void_log("[ai-cache] HasAbility %08X not found", HAS_ABILITY_THUNK); return; }
    snprintf(path, sizeof path, "%s/ai_cache_check", void_data_dir());
    mode = access(path, F_OK) ? 1 : 2;
    void_dispatch_add(HAS_ABILITY_THUNK, has_ability);
    void_log("[ai-cache] HasAbility memo inside the AI position score%s", mode == 2 ? " (check mode)" : "");
}

static inline struct entry *find_slot(uint32_t self, uint32_t id, int *hit)
{
    uint32_t h = ((self * 0x9E3779B1u) ^ (id * 0x85EBCA6Bu)) >> (32 - CACHE_BITS);
    struct entry *free_slot = NULL;
    for (int i = 0; i < CACHE_PROBES; ++i) {
        struct entry *e = &cache[(h + i) & ((1u << CACHE_BITS) - 1)];
        if (e->generation != generation) { if (!free_slot) free_slot = e; continue; }
        if (e->self == self && e->id == id) { *hit = 1; return e; }
    }
    *hit = 0;
    return free_slot;
}

/* HasAbility(this = ecx, id = [esp+4]), stdcall `ret 4`; returns the answer in al. */
static void has_ability(void)
{
    if (!eval_depth || gettid() != eval_thread) { original_has_ability(); return; }
    if (g_esp >= eval_esp) {   /* the evaluation frame is gone (a guest unwind skipped our exit) */
        eval_depth = 0; next_generation();
        original_has_ability(); return;
    }
    uint32_t self = g_ecx, id = MEM32(g_esp + 4u);
    int hit;
    struct entry *e = find_slot(self, id, &hit);
    ++stats.calls;
    if (hit && mode == 1) {
        ++stats.hits;
        g_eax = e->eax; g_ecx = e->ecx; g_edx = e->edx;
        g_esp += 8;
        return;
    }
    uint32_t ret = MEM32(g_esp);
    original_has_ability();
    if (hit) {   /* check mode */
        ++stats.hits;
#ifdef HOMM5_LEGACY_UI
        int differs = e->eax != g_eax || e->ecx != g_ecx || e->edx != g_edx;
#else
        int differs = (uint8_t)e->eax != (uint8_t)g_eax;
#endif
        if (differs && stats.mismatches++ < 32)
            void_log("[ai-cache] MISMATCH unit %08X ability %u: cached %u, now %u (caller %08X)",
                     self, id, e->eax & 255u, g_eax & 255u, ret);
        return;
    }
    ++stats.misses;
    if (e) { e->self = self; e->id = id; e->generation = generation; e->eax = g_eax; e->ecx = g_ecx; e->edx = g_edx; }
}

static void next_generation(void)
{
    if (++generation == 0) { memset(cache, 0, sizeof cache); generation = 1; }
}

/* NATIVE_OVERRIDES (ToE): the AI position score, thiscall with three stack arguments. */
void sub_00BFC2A0(void)
{
    if (!mode) install();
    if (mode < 0) { sub_00BFC2A0_lifted(); return; }
    pid_t thread = gettid();
    if (eval_depth && thread != eval_thread) { sub_00BFC2A0_lifted(); return; }
    if (eval_depth && g_esp >= eval_esp) eval_depth = 0;   /* stale depth after a guest unwind */
    if (!eval_depth++) { eval_thread = thread; eval_esp = g_esp; next_generation(); }
    sub_00BFC2A0_lifted();
    if (!--eval_depth) {
        next_generation();
        ++stats.evals;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec >= next_report) {
            next_report = now.tv_sec + 10;
            void_log("[ai-cache] evals %llu HasAbility %llu hits %llu misses %llu mismatches %llu",
                     (unsigned long long)stats.evals, (unsigned long long)stats.calls,
                     (unsigned long long)stats.hits, (unsigned long long)stats.misses,
                     (unsigned long long)stats.mismatches);
            void_log("[effect-scan] calls %llu memo hits %llu memo mismatches %llu mismatches %llu flag diffs %llu",
                     (unsigned long long)effect_stats.calls, (unsigned long long)effect_stats.memo_hits,
                     (unsigned long long)effect_stats.memo_mismatches, (unsigned long long)effect_stats.mismatches,
                     (unsigned long long)effect_stats.flag_diffs);
            void_log("[skill-scan] calls %llu native %llu mismatches %llu",
                     (unsigned long long)skill_stats.calls, (unsigned long long)skill_stats.native,
                     (unsigned long long)skill_stats.mismatches);
            void_log("[ai-cache] text lookups %llu hits %llu mismatches %llu",
                     (unsigned long long)text_stats.calls, (unsigned long long)text_stats.hits,
                     (unsigned long long)text_stats.mismatches);
        }
    }
}

#ifndef HOMM5_LEGACY_UI
/* Text lookup by key (0x00BCB7B0, thiscall, ecx = std::string key, plain `ret`): a linear strncmp
 * scan of every text entry of the RPG root (28-byte entries at [root+0x74..0x78]); returns a pointer
 * to the entry value (entry + 16) or the static empty string 0x010436CC. The AI's can-cast predicate
 * 0x00982010 (reached from 0x00BFA360 > 0x00982BE0 for every unit, spell and target of every
 * candidate command) builds its refusal and prediction texts through it about nine times per call.
 * Inside one outermost AI evaluation the text table does not change, so the answer for a key is
 * memoised per evaluation generation like HasAbility. Exit state of the original: eax = result,
 * ecx = the key object (the `pop ecx` restores its local slot holding `this`), edx = the table base
 * when found (recorded from the miss), callee-saved registers restored. */
void sub_00BCB7B0_lifted(void);

#define TEXT_SLOTS 64
#define TEXT_KEY_MAX 64
static struct text_entry { uint32_t generation, len, eax, edx; char key[TEXT_KEY_MAX]; } text_cache[TEXT_SLOTS];

void sub_00BCB7B0(void)
{
    if (mode <= 0 || !eval_depth || gettid() != eval_thread || g_esp >= eval_esp) {
        sub_00BCB7B0_lifted(); return;
    }
    uint32_t self = g_ecx, begin = MEM32(self), end = MEM32(self + 4u), len = end - begin;
    if (len == 0 || len > TEXT_KEY_MAX) { sub_00BCB7B0_lifted(); return; }
    const char *key = (const char *)GPTR(begin);
    uint32_t h = len * 0x9E3779B1u;
    for (uint32_t i = 0; i < len; ++i) h = (h ^ (uint8_t)key[i]) * 0x01000193u;
    struct text_entry *e = &text_cache[h >> 26];   /* 64 slots: top 6 bits */
    int hit = e->generation == generation && e->len == len && !memcmp(e->key, key, len);
    ++text_stats.calls;
    if (hit && mode == 1) {
        ++text_stats.hits;
        g_eax = e->eax; g_ecx = self; g_edx = e->edx;
        g_esp += 4;
        return;
    }
    sub_00BCB7B0_lifted();
    if (hit) {   /* check mode */
        ++text_stats.hits;
        if ((e->eax != g_eax || g_ecx != self || e->edx != g_edx) && text_stats.mismatches++ < 32)
            void_log("[ai-cache] TEXT MISMATCH key %.*s: cached eax %08X edx %08X, now eax %08X ecx %08X/%08X edx %08X",
                     (int)len, e->key, e->eax, e->edx, g_eax, g_ecx, self, g_edx);
        return;
    }
    /* Only the found path leaves a reproducible edx (table base); misses are not cached. */
    if (g_eax != 0x010436CCu) {
        e->generation = generation; e->len = len; e->eax = g_eax; e->edx = g_edx;
        memcpy(e->key, key, len);
    }
}

/* Unit GetEffect(id) (vtable +40; thunks 0x008AE190 `sub ecx,[ecx-4]; sub ecx,94h` and 0x008B17D0
 * `... sub ecx,44h`, both `jmp 0x00A6D330`): a linear scan of the effect pointer vector
 * [obj-0x68 .. obj-0x64) for the first non-null entry e with [e+0x38] == id and byte [e+0x34] == 0.
 * The combat AI asks it for every unit inside every position score (top AI leaf of battle hitches).
 * The thunks are reached by virtual calls, so a dispatch entry replaces them (the constant tail jump
 * into 0x00A6D330 is a direct call after the protocol transform, so the body itself is not hooked).
 * Exit state of the original (stdcall, `ret 4`; esi/edi pushed and popped):
 *   eax = entry or 0; ecx = adjusted this; edx = index of the match, n (= size >> 2) when no entry
 *   matched, 0 when the vector is empty; esp += 8; [esp0-4] = esi, [esp0-8] = edi;
 *   flags: found -> `cmp byte [e+34h],0` (narrow cmp 0,0), else `xor eax,eax` (test 0,0).
 * Flag files: `effect_scan_off` keeps the lifted path, `effect_scan_check` runs both and compares. */
static void_fn effect_orig94, effect_orig44;
static int effect_mode;             /* 1 native, 2 native + check */

static inline void effect_scan(uint32_t adj, void_fn orig)
{
    const uint32_t esp0 = g_esp;
    const uint32_t self = g_ecx - MEM32(g_ecx - 4u) - adj;
    const uint32_t id = MEM32(esp0 + 4u);
    /* Inside the outermost AI evaluation the effect lists do not change (the score only reads the
     * position, see the top of the file): the answer is memoised per evaluation generation in the
     * HasAbility table under a tagged id (ability ids are small; 0xE0000000 | id cannot meet one). */
    struct entry *slot = NULL;
    int memo_hit = 0;
    if (eval_depth && esp0 < eval_esp && gettid() == eval_thread) {
        slot = find_slot(self, id ^ 0xE0000000u, &memo_hit);
        if (memo_hit && effect_mode == 1) {
            ++effect_stats.calls; ++effect_stats.memo_hits;
            MEM32(esp0 - 4u) = g_esi;
            MEM32(esp0 - 8u) = g_edi;
            g_eax = slot->eax; g_ecx = self; g_edx = slot->edx; g_esp = esp0 + 8u;
            g_flag_k = slot->eax ? FK_NARROW(FK_CMP, 24) : FK_TEST;
            g_flag_a = 0; g_flag_b = 0; g_flag_cf = 0;
            return;
        }
    }
    const uint32_t begin = MEM32(self - 0x68u), size = MEM32(self - 0x64u) - begin;
    uint32_t eax = 0, edx = 0;
    int found = 0;
    if ((size & 0xFFFFFFFCu) && !(size & 0x80000000u)) {
        const int32_t n = (int32_t)size >> 2;
        for (uint32_t p = begin; (int32_t)edx < n; ++edx, p += 4u) {
            const uint32_t e = MEM32(p);
            if (e && MEM32(e + 0x38u) == id && MEM8(e + 0x34u) == 0) { eax = e; found = 1; break; }
        }
    }
    ++effect_stats.calls;
    if (memo_hit) {   /* check mode: the memoised answer against the scan */
        ++effect_stats.memo_hits;
        if ((slot->eax != eax || slot->edx != edx) && effect_stats.memo_mismatches++ < 32)
            void_log("[effect-scan] MEMO MISMATCH obj %08X id %u: memo eax %08X edx %u, scan eax %08X edx %u",
                     self, id, slot->eax, slot->edx, eax, edx);
    } else if (slot) {
        slot->self = self; slot->id = id ^ 0xE0000000u; slot->generation = generation;
        slot->eax = eax; slot->ecx = self; slot->edx = edx;
    }
    if (effect_mode == 2) {
        const uint32_t esi = g_esi, edi = g_edi, ret = MEM32(esp0);
        orig();
        const int bad = g_eax != eax || g_ecx != self || g_edx != edx || g_esp != esp0 + 8u
                     || g_esi != esi || g_edi != edi || MEM32(esp0 - 4u) != esi || MEM32(esp0 - 8u) != edi;
        const uint32_t fk = found ? FK_NARROW(FK_CMP, 24) : FK_TEST;
        if (g_flag_k != fk || g_flag_a != 0 || g_flag_b != 0 || g_flag_cf != 0) ++effect_stats.flag_diffs;
        if (bad && effect_stats.mismatches++ < 32)
            void_log("[effect-scan] MISMATCH obj %08X id %u: native eax %08X edx %u, lifted eax %08X ecx %08X/%08X edx %u esp %08X/%08X (caller %08X)",
                     self, id, eax, edx, g_eax, g_ecx, self, g_edx, g_esp, esp0 + 8u, ret);
        return;
    }
    MEM32(esp0 - 4u) = g_esi;
    MEM32(esp0 - 8u) = g_edi;
    g_eax = eax; g_ecx = self; g_edx = edx; g_esp = esp0 + 8u;
    g_flag_k = found ? FK_NARROW(FK_CMP, 24) : FK_TEST;
    g_flag_a = 0; g_flag_b = 0; g_flag_cf = 0;
}

static void effect_scan94(void) { effect_scan(0x94u, effect_orig94); }
static void effect_scan44(void) { effect_scan(0x44u, effect_orig44); }

static void effect_install(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/effect_scan_off", void_data_dir());
    if (!access(path, F_OK)) { void_log("[effect-scan] off (effect_scan_off)"); return; }
    effect_orig94 = void_dispatch_find(0x008AE190u);
    effect_orig44 = void_dispatch_find(0x008B17D0u);
    if (!effect_orig94 || !effect_orig44) { void_log("[effect-scan] thunks not found"); return; }
    snprintf(path, sizeof path, "%s/effect_scan_check", void_data_dir());
    effect_mode = access(path, F_OK) ? 1 : 2;
    void_dispatch_add(0x008AE190u, effect_scan94);
    void_dispatch_add(0x008B17D0u, effect_scan44);
    void_log("[effect-scan] native GetEffect scan%s", effect_mode == 2 ? " (check mode)" : "");
}

/* HasSkill-like lookup 0x00B4D0B0 (thiscall (id), `ret 4`; ebp/ebx/esi/edi pushed): a linear scan of the
 * 8-byte pairs [this+0xAC .. this+0xB0) for the first pair whose id ([pair+4] > 0) equals the argument
 * directly or through the id remap 0x00875410 (0xB7 -> 3, 0xD0..0xDC -> new ids, else itself); a match
 * with a non-null [pair] then asks 0x008753A0 (guest code). In battle hitches it is ~2.3% self (m12 ON).
 * Natively: the scan; no match -> the original's exit state; a match (or id <= 0) -> the lifted original
 * from the start (the scan made no writes). No-match exit: eax = 0 (`xor eax,eax`, flags test 0,0),
 * ecx/edx as the last remap call left them (ecx = the jump-table byte index for ids 0xB7..0xDC, else the id;
 * edx = id - 0xB7), or ecx = this / edx unchanged when no remap call ran; esp += 8; callee-saved restored.
 * Flag files: `skill_scan_off` (lifted only), `skill_scan_check` (both, compared). */
void sub_00B4D0B0_lifted(void);

static int skill_mode;   /* 0 not read, 1 native, 2 check, -1 off */

static const uint8_t skill_remap_index[0x26] = {
    0, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14,
    14, 14, 14, 14, 14, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
static const uint32_t skill_remap_value[14] = {
    3, 0x52, 0x5F, 0x79, 0x7B, 0x19, 0x28, 0x94, 0x7A, 0x60, 0x78, 0xA2, 0x8C, 0xA9 };

void sub_00B4D0B0(void)
{
    if (!skill_mode) {
        char path[512];
        snprintf(path, sizeof path, "%s/skill_scan_off", void_data_dir());
        if (!access(path, F_OK)) skill_mode = -1;
        else {
            snprintf(path, sizeof path, "%s/skill_scan_check", void_data_dir());
            skill_mode = access(path, F_OK) ? 1 : 2;
        }
        void_log("[skill-scan] %s", skill_mode < 0 ? "off (skill_scan_off)" : skill_mode == 2 ? "native (check mode)" : "native");
    }
    if (skill_mode < 0) { sub_00B4D0B0_lifted(); return; }
    const uint32_t esp0 = g_esp, self = g_ecx, id = MEM32(esp0 + 4u);
    ++skill_stats.calls;
    if ((int32_t)id <= 0) { sub_00B4D0B0_lifted(); return; }
    uint32_t ecx = self, edx = g_edx;
    const int32_t n = (int32_t)(MEM32(self + 0xB0u) - MEM32(self + 0xACu)) >> 3;
    for (int32_t i = 0; i < n; ++i) {
        const uint32_t v = MEM32(MEM32(self + 0xACu) + (uint32_t)i * 8u + 4u);
        if ((int32_t)v <= 0) continue;
        if (v == id) { sub_00B4D0B0_lifted(); return; }
        uint32_t r = v;
        edx = v - 0xB7u;
        ecx = v;
        if (edx <= 0x25u) {
            ecx = skill_remap_index[edx];
            if (ecx < 14u) r = skill_remap_value[ecx];
        }
        if (r == id) { sub_00B4D0B0_lifted(); return; }
    }
    ++skill_stats.native;
    if (skill_mode == 2) {
        const uint32_t ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp, ret = MEM32(esp0);
        sub_00B4D0B0_lifted();
        if ((g_eax != 0 || g_ecx != ecx || g_edx != edx || g_esp != esp0 + 8u || g_ebx != ebx || g_esi != esi
             || g_edi != edi || g_ebp != ebp) && skill_stats.mismatches++ < 32)
            void_log("[skill-scan] MISMATCH this %08X id %u: native ecx %08X edx %08X, lifted eax %08X ecx %08X edx %08X esp %08X/%08X (caller %08X)",
                     self, id, ecx, edx, g_eax, g_ecx, g_edx, g_esp, esp0 + 8u, ret);
        return;
    }
    g_eax = 0; g_ecx = ecx; g_edx = edx; g_esp = esp0 + 8u;
    g_flag_k = FK_TEST; g_flag_a = 0; g_flag_b = 0; g_flag_cf = 0;
}
#endif
