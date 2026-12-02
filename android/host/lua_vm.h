/* Per-translation-unit selection; HOMM5_EDITION itself is a C string. */
#ifndef HOMM5_LUA_VM_H
#define HOMM5_LUA_VM_H
#ifndef LUA_VM_EDITION
#error "pass -DLUA_VM_EDITION=0|1|2"
#endif
#if LUA_VM_EDITION == 0
#define LUA_VM_ENTRY sub_004C8CB0
#define LUA_VM_LIFTED sub_004C8CB0_lifted
#elif LUA_VM_EDITION == 1
#define LUA_VM_ENTRY sub_004A8980
#define LUA_VM_LIFTED sub_004A8980_lifted
#elif LUA_VM_EDITION == 2
#define LUA_VM_ENTRY sub_008CB7A0
#define LUA_VM_LIFTED sub_008CB7A0_lifted
#else
#error "LUA_VM_EDITION must be 0, 1 or 2"
#endif
void LUA_VM_ENTRY(void);
#endif
