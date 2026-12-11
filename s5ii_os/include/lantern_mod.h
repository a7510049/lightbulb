#ifndef LANTERN_MOD_H
#define LANTERN_MOD_H

#include <stdint.h>
#include <stdbool.h>
#include "lantern_svc.h"

/* ============================================================================
 * Lumix Lightbulb OS v0.4 — Internal Module & Lifecycle Contract (A1, A2)
 *
 * Lifecycle:
 *   MOD_IDLE -> MOD_STARTING -> MOD_RUNNING -> MOD_STOPPING ->
 *   MOD_SETTLED -> MOD_RECLAIMABLE -> MOD_IDLE (or MOD_RESULT_READY / MOD_FAILED).
 *   Missing settle deadline -> MOD_DEGRADED (no relaunch until reclaimed).
 * ============================================================================ */

#define LANTERN_MOD_CAT_RESEARCH  1U
#define LANTERN_MOD_CAT_GAME      2U
#define LANTERN_MOD_CAT_SYSTEM    3U
#define LANTERN_MOD_CAT_CAMERA    4U
#define LANTERN_MOD_CAT_RAW       5U

typedef enum {
    MOD_IDLE         = 0,
    MOD_STARTING     = 1,
    MOD_RUNNING      = 2,
    MOD_STOPPING     = 3,
    MOD_RESULT_READY = 4,
    MOD_FAILED       = 5,
    MOD_SETTLED      = 6,
    MOD_RECLAIMABLE  = 7,
    MOD_DEGRADED     = 8,
} mod_status_t;

typedef struct lantern_module {
    uint32_t    id;
    const char *name;
    uint8_t     category;          /* 1 = Research, 2 = Game/Demo, 3 = System */
    uint16_t    min_abi_major;     /* A1: required ABI major (0) */
    uint16_t    min_abi_minor;     /* A1: minimum ABI minor (older modules <= 4 run cleanly) */
    uint32_t    svc_mask;          /* A1: requested/required LANTERN_SVC_* bitmask */

    int          (*start)(const lantern_svc_table_t *svc);
    bool         (*tick)(void);
    int          (*request_stop)(void);
    mod_status_t (*get_status)(void);
    const char  *(*get_summary)(void);
    void         (*release)(void);
} lantern_module_t;

extern const lantern_module_t g_mod_workbench;
extern const lantern_module_t g_mod_inspector;
extern const lantern_module_t g_mod_doom;
extern const lantern_module_t g_mod_settings;
extern const lantern_module_t g_mod_patches;
extern const lantern_module_t g_mod_raw;
extern const lantern_module_t g_mod_dprobe;
extern const lantern_module_t g_mod_sound_preview;

#endif /* LANTERN_MOD_H */
