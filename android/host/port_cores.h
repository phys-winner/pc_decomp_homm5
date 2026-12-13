/* Core-fight fast-pool fallback: the host-independent part, shared by the ports (copy as port_cores.h).
 *
 * The ports pin the serialized guest machine to the prime CPU tier (threads.c). Some firmware (HyperOS on
 * the POCO X6 Pro; public report Andiweli/CubeEvil4-Android#389: ~1984 rejected pins per minute) keeps
 * moving the guest off that tier. A port that re-pins periodically counts its corrections with
 * port_core_fight_note(); once 30 fall into 10 s it switches, for the rest of the process, to the pool of
 * fast cores that port_core_pool_select() returns. Origin and measurements: bioshock/android/host/
 * core_fight.c (independent C implementation of the CubeEvil4 3c7beaea idea), work/relay-1205-corefight/.
 *
 * Launcher option (port.json, wiki 13 PF12): "core_fight" choice off | auto | pool, default off,
 * "defaultWhen": [{"os": "hyperos", "value": "auto"}]. It reaches native code as PORT_OPTION_CORE_FIGHT;
 * PORT_OPTION_SOURCE_CORE_FIGHT says saved | default:hyperos | default. port_core_fight_mode() maps it
 * under the QA switches of perf-flags.env (VOID_GUEST_CORE_FIGHT, VOID_GUEST_CORE_POOL).
 *
 * Define PORT_CORES_IMPLEMENTATION in exactly one translation unit before including this header.
 * Frequencies are kHz (sysfs cpufreq), capacities are sysfs cpu_capacity, time is monotonic ns. */
#ifndef PORT_CORES_H
#define PORT_CORES_H
#include <stddef.h>
#include <stdint.h>

#define PORT_CORE_FIGHT_LIMIT 30
#define PORT_CORE_FIGHT_WINDOW_NS UINT64_C(10000000000)
/* Minimum time between clock-driven pool changes; removal of an offline CPU bypasses it. */
#define PORT_CORE_POOL_PAUSE_NS UINT64_C(5000000000)

typedef struct {
    long capacity, max_freq, scaling_max_freq; /* <= 0: unknown */
    int online;
} port_core_cpu;

typedef struct {
    uint64_t at[PORT_CORE_FIGHT_LIMIT];
    unsigned next, count;
    int sticky;
} port_core_fight;

/* Records one correction (successful or rejected re-pin; not initial pins, lifecycle re-pins or
 * intentional offloads). Returns true once 30 corrections fell into 10 s, and on every later call. */
int port_core_fight_note(port_core_fight *watch, uint64_t now);

/* Writes one byte per CPU and returns the selected count: online CPUs of every kind except the slowest
 * (kinds by capacity; by hardware maximum clock only when no capacity is known; a CPU with an unknown
 * capacity is excluded when others are known) whose allowed clock (scaling_max_freq, else max_freq) is
 * at least 70 % of the best eligible one. Homogeneous CPUs all count. Never fills an empty pool with slow
 * cores: on 0 keep the previous mask. */
size_t port_core_pool_select(const port_core_cpu *cpus, size_t count, unsigned char *selected);

/* off | auto | pool (also "1" = auto) under the QA switches: fight "0" disables and overrides force, any
 * other non-empty fight value enables detection; force "1" forces the pool (and enables detection unless
 * disabled), force "0" stops the option's pool choice from forcing. NULL option (a start outside the
 * launcher, an older launcher): off. Returns whether detection is on and sets *forced. */
int port_core_fight_mode(const char *option, const char *fight, const char *force, int *forced);

#ifdef PORT_CORES_IMPLEMENTATION
#include <string.h>

int port_core_fight_note(port_core_fight *w, uint64_t now)
{
    if (w->sticky) return 1;
    w->at[w->next] = now;
    w->next = (w->next + 1) % PORT_CORE_FIGHT_LIMIT;
    if (w->count < PORT_CORE_FIGHT_LIMIT) ++w->count;
    if (w->count == PORT_CORE_FIGHT_LIMIT && now >= w->at[w->next] &&
        now - w->at[w->next] <= PORT_CORE_FIGHT_WINDOW_NS) w->sticky = 1;
    return w->sticky;
}

size_t port_core_pool_select(const port_core_cpu *cpus, size_t count, unsigned char *selected)
{
    int capacity = 0;
    for (size_t i = 0; i < count; ++i) if (cpus[i].capacity > 0) capacity = 1;
    long low = 0, high = 0, best = 0;
    for (size_t i = 0; i < count; ++i) {
        long kind = capacity ? cpus[i].capacity : cpus[i].max_freq;
        if (kind > 0 && (!low || kind < low)) low = kind;
        if (kind > high) high = kind;
    }
    for (size_t i = 0; i < count; ++i) {
        long kind = capacity ? cpus[i].capacity : cpus[i].max_freq;
        long freq = cpus[i].scaling_max_freq > 0 ? cpus[i].scaling_max_freq : cpus[i].max_freq;
        if (cpus[i].online && cpus[i].max_freq > 0 && kind > 0 && (kind > low || low == high) && freq > best)
            best = freq;
    }
    size_t n = 0;
    for (size_t i = 0; i < count; ++i) {
        long kind = capacity ? cpus[i].capacity : cpus[i].max_freq;
        long freq = cpus[i].scaling_max_freq > 0 ? cpus[i].scaling_max_freq : cpus[i].max_freq;
        selected[i] = best > 0 && cpus[i].online && cpus[i].max_freq > 0 && kind > 0 &&
            (kind > low || low == high) && (int64_t)freq * 100 >= (int64_t)best * 70;
        n += selected[i];
    }
    return n;
}

int port_core_fight_mode(const char *option, const char *fight, const char *force, int *forced)
{
    int qa_force = force && *force == '1';
    int pool = option && !strcmp(option, "pool");
    int enabled;
    if (fight && *fight) enabled = *fight != '0';
    else enabled = qa_force || pool || (option && (!strcmp(option, "auto") || !strcmp(option, "1")));
    *forced = enabled && (force && *force ? qa_force : pool);
    return enabled;
}
#endif /* PORT_CORES_IMPLEMENTATION */
#endif /* PORT_CORES_H */
