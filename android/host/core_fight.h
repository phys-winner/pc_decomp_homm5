/* Compatibility names for the shared launcher's pure placement policy. */
#ifndef HOMM5_CORE_FIGHT_H
#define HOMM5_CORE_FIGHT_H
#include "port_cores.h"
#define CORE_FIGHT_LIMIT PORT_CORE_FIGHT_LIMIT
#define CORE_FIGHT_WINDOW_NS PORT_CORE_FIGHT_WINDOW_NS
#define CORE_POOL_PAUSE_NS PORT_CORE_POOL_PAUSE_NS
typedef port_core_cpu core_cpu;
typedef port_core_fight core_fight;
#define core_fight_note port_core_fight_note
#define core_pool_select port_core_pool_select
#define core_fight_mode port_core_fight_mode
#endif
