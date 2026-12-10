/*
 * Lumix Lightbulb OS v0.3 — Kernel Instruments, Expanded RegSnap, Passive Frame
 * Probe, vdtime, Persistent Dataset Store & Job Table (kernel/kern_instruments.c)
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include "lantern_internal.h"
#include "s5raw2_codec.h"

#define DATASET_STORE_MAGIC 0x4C445332U  /* "LDS2" */
#define SNAP_MAGIC          0x534E4150U  /* "SNAP" */

/* Expanded whitelisted read-only SEN/P2M/PWCH table. */
static const lantern_reg_desc_t g_pwch_reg_table[] = {
    /* IM_PRO SENTOP (0x1600_0000) */
    { "SENTOP", "SR",            S5II_IMPRO_SENTOP_BASE + 0x00UL, LANTERN_REG_SRC_MMIO32, {0} },
    { "SENTOP", "CLKSTP1",       S5II_IMPRO_SENTOP_BASE + 0x04UL, LANTERN_REG_SRC_MMIO32, {0} },
    { "SENTOP", "SENTOPCTL1",    S5II_IMPRO_SENTOP_BASE + 0x10UL, LANTERN_REG_SRC_MMIO32, {0} },
    { "SENTOP", "SENTOPCTL2",    S5II_IMPRO_SENTOP_BASE + 0x14UL, LANTERN_REG_SRC_MMIO32, {0} },

    /* IM_PRO SEN P2M ch0 (0x1600_6800), FW 3.7 offsets. */
    { "P2M0",   "P2MTRG",        S5II_IMPRO_P2M0_BASE + 0x00UL,   LANTERN_REG_SRC_MMIO32, {0} },
    { "P2M0",   "P2MPAEN",       S5II_IMPRO_P2M0_BASE + 0x04UL,   LANTERN_REG_SRC_MMIO32, {0} },
    { "P2M0",   "P2MCTL",        S5II_IMPRO_P2M0_BASE + 0x08UL,   LANTERN_REG_SRC_MMIO32, {0} },
    { "P2M0",   "P2MOFS",        S5II_IMPRO_P2M0_BASE + 0x0CUL,   LANTERN_REG_SRC_MMIO32, {0} },
    { "P2M0",   "PBSFT",         S5II_IMPRO_P2M0_BASE + 0x10UL,   LANTERN_REG_SRC_MMIO32, {0} },
    { "P2M0",   "PCLPH",         S5II_IMPRO_P2M0_BASE + 0x14UL,   LANTERN_REG_SRC_MMIO32, {0} },
    { "P2M0",   "PKNECTL",       S5II_IMPRO_P2M0_BASE + 0x18UL,   LANTERN_REG_SRC_MMIO32, {0} },
    { "P2M0",   "PTRMV",         S5II_IMPRO_P2M0_BASE + 0x50UL,   LANTERN_REG_SRC_MMIO32, {0} },
    { "P2M0",   "PTRMH",         S5II_IMPRO_P2M0_BASE + 0x54UL,   LANTERN_REG_SRC_MMIO32, {0} },
    { "P2M0",   "PTRMVW",        S5II_IMPRO_P2M0_BASE + 0x58UL,   LANTERN_REG_SRC_MMIO32, {0} },
    { "P2M0",   "PTRMHW",        S5II_IMPRO_P2M0_BASE + 0x5CUL,   LANTERN_REG_SRC_MMIO32, {0} },
    { "P2M0",   "P2M_60",        S5II_IMPRO_P2M0_BASE + 0x60UL,   LANTERN_REG_SRC_MMIO32, {0} },

    /* IM_PRO SEN PWCH ch0 (0x1600_7000), FW 3.7 offsets. */
    { "PWCH0",  "TRG",           S5II_IMPRO_PWCH0_BASE + 0x00UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PAEN",          S5II_IMPRO_PWCH0_BASE + 0x04UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWS",           S5II_IMPRO_PWCH0_BASE + 0x08UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWAXCTL",       S5II_IMPRO_PWCH0_BASE + 0x0CUL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWCHCTL",       S5II_IMPRO_PWCH0_BASE + 0x10UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWCHSCCTL",     S5II_IMPRO_PWCH0_BASE + 0x14UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWCHABCTL",     S5II_IMPRO_PWCH0_BASE + 0x18UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWCHINTENB",    S5II_IMPRO_PWCH0_BASE + 0x1CUL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWCHINTFLG",    S5II_IMPRO_PWCH0_BASE + 0x20UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWCHBRESP",     S5II_IMPRO_PWCH0_BASE + 0x24UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAA0_L",      S5II_IMPRO_PWCH0_BASE + 0x40UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAA0_H",      S5II_IMPRO_PWCH0_BASE + 0x44UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAA1_L",      S5II_IMPRO_PWCH0_BASE + 0x48UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAA1_H",      S5II_IMPRO_PWCH0_BASE + 0x4CUL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAA2_L",      S5II_IMPRO_PWCH0_BASE + 0x50UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAA2_H",      S5II_IMPRO_PWCH0_BASE + 0x54UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAA3_L",      S5II_IMPRO_PWCH0_BASE + 0x58UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAA3_H",      S5II_IMPRO_PWCH0_BASE + 0x5CUL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAB0_L",      S5II_IMPRO_PWCH0_BASE + 0x60UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAB0_H",      S5II_IMPRO_PWCH0_BASE + 0x64UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAB1_L",      S5II_IMPRO_PWCH0_BASE + 0x68UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAB1_H",      S5II_IMPRO_PWCH0_BASE + 0x6CUL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAB2_L",      S5II_IMPRO_PWCH0_BASE + 0x70UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAB2_H",      S5II_IMPRO_PWCH0_BASE + 0x74UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAB3_L",      S5II_IMPRO_PWCH0_BASE + 0x78UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWSAB3_H",      S5II_IMPRO_PWCH0_BASE + 0x7CUL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWLSIZE",       S5II_IMPRO_PWCH0_BASE + 0x80UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWDW",          S5II_IMPRO_PWCH0_BASE + 0x84UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH0",  "PWBANKMONI",    S5II_IMPRO_PWCH0_BASE + 0x88UL,  LANTERN_REG_SRC_MMIO32, {0} },

    /* IM_PRO SEN PWCH ch1 (0x1600_7100) */
    { "PWCH1",  "TRG",           S5II_IMPRO_PWCH1_BASE + 0x00UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH1",  "PAEN",          S5II_IMPRO_PWCH1_BASE + 0x04UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH1",  "PWS",           S5II_IMPRO_PWCH1_BASE + 0x08UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH1",  "PWCHCTL",       S5II_IMPRO_PWCH1_BASE + 0x10UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH1",  "PWSA0_L",       S5II_IMPRO_PWCH1_BASE + 0x40UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH1",  "PWSA0_H",       S5II_IMPRO_PWCH1_BASE + 0x44UL,  LANTERN_REG_SRC_MMIO32, {0} },
    { "PWCH1",  "PWLSIZE",       S5II_IMPRO_PWCH1_BASE + 0x80UL,  LANTERN_REG_SRC_MMIO32, {0} },

    /* IM_PRO SRO0 TOP (0x1610_0000) */
    { "SROTOP", "SR",            S5II_IMPRO_SROTOP_BASE + 0x00UL, LANTERN_REG_SRC_MMIO32, {0} },
    { "SROTOP", "CLKSTP1",       S5II_IMPRO_SROTOP_BASE + 0x04UL, LANTERN_REG_SRC_MMIO32, {0} },
    { "SROTOP", "SROTOPCTL1",    S5II_IMPRO_SROTOP_BASE + 0x10UL, LANTERN_REG_SRC_MMIO32, {0} },

    /* IM_DISP Pipe-1 & Pipe-0 Masks */
    { "DISP",   "P1_BLEND",      S5II_DISP_PIPE1_BLEND,           LANTERN_REG_SRC_MMIO32, {0} },
    { "DISP",   "P1_GR0_L",      S5II_DISP_PIPE1_GR0_ADDR,        LANTERN_REG_SRC_MMIO32, {0} },
    { "DISP",   "P1_GR1_L",      S5II_DISP_PIPE1_GR1_ADDR,        LANTERN_REG_SRC_MMIO32, {0} },
    { "DISP",   "P0_REQ_MASK",   S5II_DISP_REQ_MASKS_VA,          LANTERN_REG_SRC_RAM32,  {0} },
    { "DISP",   "P0_EFF_MASK",   S5II_DISP_EFF_MASKS_VA,          LANTERN_REG_SRC_RAM32,  {0} },

    /* Cirrus CS47L35 Audio Codec (via OSAL broker) */
    { "CRUS",   "DEVID_0000",    0x0000UL,                        LANTERN_REG_SRC_CRUS16, {0} },
    { "CRUS",   "OUT_EN_0400",   0x0400UL,                        LANTERN_REG_SRC_CRUS16, {0} },
    { "CRUS",   "SPK_VOL_0429",  0x0429UL,                        LANTERN_REG_SRC_CRUS16, {0} },
    { "CRUS",   "AIF1_0507",     0x0507UL,                        LANTERN_REG_SRC_CRUS16, {0} },
    { "CRUS",   "AMP_GPIO_1700", 0x1700UL,                        LANTERN_REG_SRC_CRUS16, {0} },

    /* Milbeaut M20V GPIO PDR sample */
    { "GPIO",   "MAIN_P0",       S5II_GPIO_MAIN_PDR + 0x00UL,     LANTERN_REG_SRC_MMIO32, {0} },
    { "GPIO",   "PMC_P0",        S5II_GPIO_PMC_PDR  + 0x00UL,     LANTERN_REG_SRC_MMIO32, {0} },
};

#define PWCH_REG_COUNT (sizeof(g_pwch_reg_table) / sizeof(g_pwch_reg_table[0]))
_Static_assert(PWCH_REG_COUNT <= LANTERN_MAX_SNAP_REGS, "Too many PWCH registers");

typedef struct {
    uint32_t          magic;
    uint32_t          next_snap_id;
    uint32_t          next_export_idx;
    uint32_t          count;
    lantern_regsnap_t snaps[LANTERN_MAX_DATASETS];
} dataset_store_t;

static dataset_store_t *g_ds_store        = NULL;
static char            *g_export_buf      = NULL;
static size_t           g_export_cap      = 0;
static uint8_t         *g_frame_pool      = NULL;
static size_t           g_frame_pool_cap  = 0;
static size_t           g_frame_last_bytes = 0;

static lantern_job_t    g_jobs[LANTERN_MAX_JOBS];
static void            *g_job_view_bufs[LANTERN_MAX_JOBS]; /* A4: checked against view gen before write */
static uint32_t         g_job_count          = 0;
static uint32_t         g_next_job_id        = 1;
static uint32_t         g_next_gen_id        = 1;
static uint32_t         g_inject_missing_reg = 0xFFFFU;
static bool             g_sim_active_capture = false;

static inline bool is_bit_set(const uint64_t bm[2], uint32_t idx)
{
    return ((bm[idx >> 6] >> (idx & 63U)) & 1ULL) != 0;
}

static inline void set_bit(uint64_t bm[2], uint32_t idx)
{
    bm[idx >> 6] |= (1ULL << (idx & 63U));
}

static uint32_t simple_crc32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = -(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

void kern_inst_init(void *dataset_mem, size_t dataset_bytes,
                    void *export_mem, size_t export_bytes,
                    void *frame_pool, size_t frame_pool_bytes)
{
    g_ds_store         = (dataset_store_t *)dataset_mem;
    g_export_buf       = (char *)export_mem;
    g_export_cap       = export_bytes;
    g_frame_pool       = (uint8_t *)frame_pool;
    g_frame_pool_cap   = frame_pool_bytes;
    g_frame_last_bytes = 0;

    if (g_ds_store && dataset_bytes >= sizeof(dataset_store_t)) {
        memset(g_ds_store, 0, sizeof(dataset_store_t));
        g_ds_store->magic           = DATASET_STORE_MAGIC;
        g_ds_store->next_snap_id    = 1;
        g_ds_store->next_export_idx = 0;
        g_ds_store->count           = 0;
    }

    memset(g_jobs, 0, sizeof(g_jobs));
    memset(g_job_view_bufs, 0, sizeof(g_job_view_bufs));
    g_job_count          = 0;
    g_next_job_id        = 1;
    g_next_gen_id        = 1;
    g_inject_missing_reg = 0xFFFFU;
    g_sim_active_capture = false;
}

const lantern_reg_desc_t *kern_inst_reg_table(size_t *out_count)
{
    if (out_count) *out_count = PWCH_REG_COUNT;
    return g_pwch_reg_table;
}

void kern_inst_set_inject_missing(uint32_t reg_idx) { g_inject_missing_reg = reg_idx; }
void kern_inst_set_sim_active_capture(bool active)  { g_sim_active_capture = active; }

static lantern_job_t *alloc_job(lantern_job_kind_t kind, bool is_capture)
{
    uint32_t slot = g_job_count < LANTERN_MAX_JOBS ? g_job_count++ : (LANTERN_MAX_JOBS - 1U);
    if (g_job_count == LANTERN_MAX_JOBS && slot == LANTERN_MAX_JOBS - 1U) {
        memmove(&g_jobs[0], &g_jobs[1], sizeof(lantern_job_t) * (LANTERN_MAX_JOBS - 1U));
        memmove(&g_job_view_bufs[0], &g_job_view_bufs[1], sizeof(void *) * (LANTERN_MAX_JOBS - 1U));
    }
    lantern_job_t *j = &g_jobs[slot];
    g_job_view_bufs[slot] = NULL;
    memset(j, 0, sizeof(*j));
    j->id             = g_next_job_id++;
    j->generation_id  = g_next_gen_id++;
    j->owner_view_gen = kern_view_generation();
    j->kind           = (uint8_t)kind;
    j->state          = (uint8_t)LANTERN_JOB_RUNNING;
    j->is_capture     = is_capture ? 1U : 0U;
    j->export_state   = is_capture ? (uint8_t)LANTERN_EXPORT_CAPTURED_NOT_EXPORTED
                                   : (uint8_t)LANTERN_EXPORT_NONE;
    j->result_vocab   = (uint8_t)LANTERN_RES_INDETERMINATE;
    j->started_ms     = kern_time_ms();
    return j;
}

/* A3/A4: Background/async job submission carrying generation_id + owner_view_gen.
 * Closing a view increments kern_view_generation() and NEVER cancels the job;
 * when the job completes late, it updates kernel state ONLY and NEVER writes
 * into departed view_cb_buf! */
uint32_t kern_inst_submit_async_job(lantern_job_kind_t kind, bool is_capture,
                                    uint32_t owner_view_gen, void *view_cb_buf,
                                    uint32_t *out_gen_id)
{
    lantern_job_t *j = alloc_job(kind, is_capture);
    uint32_t slot = (uint32_t)(j - g_jobs);
    j->owner_view_gen     = owner_view_gen;
    g_job_view_bufs[slot] = view_cb_buf;
    if (out_gen_id) *out_gen_id = j->generation_id;
    return j->id;
}

bool kern_inst_complete_async_job(uint32_t job_id, uint32_t gen_id,
                                  uint32_t current_view_gen, int32_t rc,
                                  lantern_result_vocab_t vocab, const char *detail)
{
    for (uint32_t i = 0; i < g_job_count; i++) {
        lantern_job_t *j = &g_jobs[i];
        if (j->id != job_id || j->generation_id != gen_id)
            continue;
        j->state        = (rc == 0) ? (uint8_t)LANTERN_JOB_DONE : (uint8_t)LANTERN_JOB_FAILED;
        j->finished_ms  = kern_time_ms();
        j->result_code  = rc;
        j->result_vocab = (uint8_t)vocab;
        if (detail) {
            strncpy(j->detail, detail, sizeof(j->detail) - 1);
            j->detail[sizeof(j->detail) - 1] = '\0';
        }
        bool same_view = (j->owner_view_gen == current_view_gen);
        if (same_view && g_job_view_bufs[i] != NULL) {
            *(uint32_t *)g_job_view_bufs[i] = j->generation_id;
        } else {
            /* Late completion after view departed: drop view callback safely! */
            j->late_completed = 1U;
            g_job_view_bufs[i] = NULL;
        }
        return same_view;
    }
    return false;
}

int kern_inst_capture_regsnap(const char *label, uint32_t *out_job_id, uint32_t *out_snap_id)
{
    if (!g_ds_store || g_ds_store->magic != DATASET_STORE_MAGIC)
        return -1;

    lantern_job_t *job = alloc_job(LANTERN_JOB_KIND_REGSNAP, true);
    if (out_job_id) *out_job_id = job->id;

    uint32_t slot;
    if (g_ds_store->count < LANTERN_MAX_DATASETS) {
        slot = g_ds_store->count++;
    } else {
        memmove(&g_ds_store->snaps[0], &g_ds_store->snaps[1],
                sizeof(lantern_regsnap_t) * (LANTERN_MAX_DATASETS - 1U));
        slot = LANTERN_MAX_DATASETS - 1U;
    }

    lantern_regsnap_t *s = &g_ds_store->snaps[slot];
    memset(s, 0, sizeof(*s));
    s->id           = g_ds_store->next_snap_id++;
    s->magic        = SNAP_MAGIC;
    s->cntvct_ticks = lantern_cntvct();
    s->cntvct_hz    = (uint32_t)S5II_CNTVCT_HZ;
    s->uptime_ms    = kern_time_ms();
    s->job_id       = job->id;
    s->reg_count    = (uint8_t)PWCH_REG_COUNT;
    strncpy(s->fw_id, LANTERN_FW_ID_STR, sizeof(s->fw_id) - 1);
    strncpy(s->label, label ? label : "SNAP", sizeof(s->label) - 1);

    uint8_t missing = 0;
    for (size_t i = 0; i < PWCH_REG_COUNT; i++) {
        const lantern_reg_desc_t *d = &g_pwch_reg_table[i];
        bool ok = false;
        uint32_t val = 0;

        if (g_inject_missing_reg == (uint32_t)i) {
            ok = false;
        } else if (d->src == LANTERN_REG_SRC_MMIO32 || d->src == LANTERN_REG_SRC_RAM32) {
            val = lantern_mmio_read32((uintptr_t)d->addr);
            ok  = true;
        } else if (d->src == LANTERN_REG_SRC_CRUS16) {
            ok = (kern_broker_crus_read((uint32_t)d->addr, &val) == 0);
        }

        if (ok) {
            s->values[i] = val;
        } else {
            s->values[i] = 0xDEADBEEFU;
            set_bit(s->missing_bitmap, (uint32_t)i);
            missing++;
        }
    }

    s->missing_count = missing;
    if (missing == 0)                s->quality = (uint8_t)LANTERN_CAP_COMPLETE;
    else if (missing < s->reg_count) s->quality = (uint8_t)LANTERN_CAP_PARTIAL;
    else                             s->quality = (uint8_t)LANTERN_CAP_INVALID;

    s->crc32 = simple_crc32(s, offsetof(lantern_regsnap_t, crc32));

    job->state        = (uint8_t)LANTERN_JOB_DONE;
    job->finished_ms  = kern_time_ms();
    job->result_code  = 0;
    job->dataset_id   = s->id;
    job->result_vocab = (uint8_t)LANTERN_RES_OK;
    job->export_state = (uint8_t)LANTERN_EXPORT_CAPTURED_NOT_EXPORTED;
    snprintf(job->detail, sizeof(job->detail), "%s id=%u %s miss=%u",
             s->label, (unsigned)s->id,
             s->quality == LANTERN_CAP_COMPLETE ? "COMPLETE" :
             (s->quality == LANTERN_CAP_PARTIAL ? "PARTIAL" : "INVALID"),
             (unsigned)s->missing_count);

    if (out_snap_id) *out_snap_id = s->id;
    lantern_log_printf("INST: regsnap job=%u %s\n", (unsigned)job->id, job->detail);
    return 0;
}

uint32_t kern_inst_dataset_count(void)
{
    if (!g_ds_store || g_ds_store->magic != DATASET_STORE_MAGIC) return 0;
    return g_ds_store->count;
}

const lantern_regsnap_t *kern_inst_dataset_get(uint32_t index)
{
    if (!g_ds_store || g_ds_store->magic != DATASET_STORE_MAGIC) return NULL;
    if (index >= g_ds_store->count) return NULL;
    return &g_ds_store->snaps[index];
}

const lantern_regsnap_t *kern_inst_dataset_find_by_id(uint32_t snap_id)
{
    if (!g_ds_store || g_ds_store->magic != DATASET_STORE_MAGIC) return NULL;
    for (uint32_t i = 0; i < g_ds_store->count; i++) {
        if (g_ds_store->snaps[i].id == snap_id)
            return &g_ds_store->snaps[i];
    }
    return NULL;
}

int kern_inst_capture_regdiff(uint32_t base_id, uint32_t follow_id, lantern_regdiff_t *out_diff)
{
    if (!out_diff) return -1;
    memset(out_diff, 0, sizeof(*out_diff));
    out_diff->base_id   = base_id;
    out_diff->follow_id = follow_id;
    out_diff->quality   = (uint8_t)LANTERN_CAP_INVALID;

    const lantern_regsnap_t *b = kern_inst_dataset_find_by_id(base_id);
    const lantern_regsnap_t *f = kern_inst_dataset_find_by_id(follow_id);
    if (!b || !f || b->magic != SNAP_MAGIC || f->magic != SNAP_MAGIC) return -2;
    if (b->reg_count != f->reg_count || b->reg_count > LANTERN_MAX_SNAP_REGS) return -3;

    if (simple_crc32(b, offsetof(lantern_regsnap_t, crc32)) != b->crc32 ||
        simple_crc32(f, offsetof(lantern_regsnap_t, crc32)) != f->crc32) {
        out_diff->quality = (uint8_t)LANTERN_CAP_INVALID;
        return -4;
    }

    out_diff->reg_count = b->reg_count;
    uint8_t changed = 0, missing = 0;

    for (uint8_t i = 0; i < b->reg_count; i++) {
        bool mb = is_bit_set(b->missing_bitmap, i);
        bool mf = is_bit_set(f->missing_bitmap, i);
        out_diff->base_val[i]   = b->values[i];
        out_diff->follow_val[i] = f->values[i];

        if (mb && mf) {
            out_diff->kind[i] = (uint8_t)LANTERN_DIFF_MISSING_BOTH;
            missing++;
        } else if (mb) {
            out_diff->kind[i] = (uint8_t)LANTERN_DIFF_MISSING_BASE;
            missing++;
        } else if (mf) {
            out_diff->kind[i] = (uint8_t)LANTERN_DIFF_MISSING_FOLLOW;
            missing++;
        } else if (b->values[i] != f->values[i]) {
            out_diff->kind[i] = (uint8_t)LANTERN_DIFF_CHANGED;
            changed++;
        } else {
            out_diff->kind[i] = (uint8_t)LANTERN_DIFF_SAME;
        }
    }

    out_diff->changed_count = changed;
    out_diff->missing_count = missing;
    if (b->quality == LANTERN_CAP_INVALID || f->quality == LANTERN_CAP_INVALID)
        out_diff->quality = (uint8_t)LANTERN_CAP_INVALID;
    else if (missing > 0 || b->quality == LANTERN_CAP_PARTIAL || f->quality == LANTERN_CAP_PARTIAL)
        out_diff->quality = (uint8_t)LANTERN_CAP_PARTIAL;
    else
        out_diff->quality = (uint8_t)LANTERN_CAP_COMPLETE;

    return 0;
}

static const char *quality_str(uint8_t q)
{
    if (q == LANTERN_CAP_COMPLETE) return "COMPLETE";
    if (q == LANTERN_CAP_PARTIAL)  return "PARTIAL";
    return "INVALID";
}

size_t kern_inst_format_regs_csv(char *buf, size_t cap, uint32_t snap_a, uint32_t snap_b)
{
    if (!buf || cap < 256) return 0;
    lantern_regdiff_t diff;
    int rc = kern_inst_capture_regdiff(snap_a, snap_b, &diff);
    if (rc != 0) return 0;

    size_t pos = (size_t)snprintf(buf, cap, "idx,group,name,addr,base_val,follow_val,state\n");
    for (uint8_t i = 0; i < diff.reg_count && pos + 128U < cap; i++) {
        const lantern_reg_desc_t *d = &g_pwch_reg_table[i];
        const char *kstr = "SAME";
        char bstr[16], fstr[16];
        snprintf(bstr, sizeof(bstr), "0x%08x", (unsigned)diff.base_val[i]);
        snprintf(fstr, sizeof(fstr), "0x%08x", (unsigned)diff.follow_val[i]);
        if (diff.kind[i] == LANTERN_DIFF_CHANGED) kstr = "CHANGED";
        else if (diff.kind[i] == LANTERN_DIFF_MISSING_BASE)   { strcpy(bstr, "MISSING"); kstr = "MISSING_BASE"; }
        else if (diff.kind[i] == LANTERN_DIFF_MISSING_FOLLOW) { strcpy(fstr, "MISSING"); kstr = "MISSING_FOLLOW"; }
        else if (diff.kind[i] == LANTERN_DIFF_MISSING_BOTH)   { strcpy(bstr, "MISSING"); strcpy(fstr, "MISSING"); kstr = "MISSING_BOTH"; }
        pos += (size_t)snprintf(buf + pos, cap - pos, "%u,%s,%s,0x%08lx,%s,%s,%s\n",
                                (unsigned)i, d->group, d->name, (unsigned long)d->addr, bstr, fstr, kstr);
    }
    return pos;
}

int kern_inst_export_diff(uint32_t base_id, uint32_t follow_id, uint32_t *out_job_id,
                          char *out_path, size_t out_path_cap)
{
    if (!g_ds_store || !g_export_buf || g_export_cap < 4096U)
        return -1;

    lantern_job_t *job = alloc_job(LANTERN_JOB_KIND_EXPORT, false);
    if (out_job_id) *out_job_id = job->id;

    lantern_regdiff_t diff;
    int rc = kern_inst_capture_regdiff(base_id, follow_id, &diff);
    const lantern_regsnap_t *b = kern_inst_dataset_find_by_id(base_id);
    const lantern_regsnap_t *f = kern_inst_dataset_find_by_id(follow_id);
    if (rc != 0 || !b || !f) {
        job->state       = (uint8_t)LANTERN_JOB_FAILED;
        job->finished_ms = kern_time_ms();
        job->result_code = rc ? rc : -2;
        snprintf(job->detail, sizeof(job->detail), "EXPORT INVALID snap(%u,%u)",
                 (unsigned)base_id, (unsigned)follow_id);
        return job->result_code;
    }

    size_t pos = 0, cap = g_export_cap;
    pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
        "# LUMIX LIGHTBULB OS v0.3 — PWCH-BASELINE EXPORT\n"
        "FW_ID=%s\n"
        "TIMING_BASIS=CNTVCT_EL0:%uHz\n"
        "CAPTURE_STATUS=%s\n"
        "EXPORT_JOB_ID=%u\n"
        "BASE_SNAP_ID=%u BASE_JOB_ID=%u BASE_LABEL=%s BASE_TICKS=%lu BASE_MS=%u BASE_STATUS=%s BASE_MISSING_LO=0x%016lx BASE_MISSING_HI=0x%016lx\n"
        "FOLLOW_SNAP_ID=%u FOLLOW_JOB_ID=%u FOLLOW_LABEL=%s FOLLOW_TICKS=%lu FOLLOW_MS=%u FOLLOW_STATUS=%s FOLLOW_MISSING_LO=0x%016lx FOLLOW_MISSING_HI=0x%016lx\n"
        "SUMMARY_REGS=%u CHANGED=%u MISSING=%u\n"
        "# IDX GROUP NAME ADDR BASE_VAL FOLLOW_VAL STATUS\n",
        LANTERN_FW_ID_STR, (unsigned)S5II_CNTVCT_HZ, quality_str(diff.quality), (unsigned)job->id,
        (unsigned)b->id, (unsigned)b->job_id, b->label, (unsigned long)b->cntvct_ticks, (unsigned)b->uptime_ms,
        quality_str(b->quality), (unsigned long)b->missing_bitmap[0], (unsigned long)b->missing_bitmap[1],
        (unsigned)f->id, (unsigned)f->job_id, f->label, (unsigned long)f->cntvct_ticks, (unsigned)f->uptime_ms,
        quality_str(f->quality), (unsigned long)f->missing_bitmap[0], (unsigned long)f->missing_bitmap[1],
        (unsigned)diff.reg_count, (unsigned)diff.changed_count, (unsigned)diff.missing_count);

    for (uint8_t i = 0; i < diff.reg_count && pos + 160U < cap; i++) {
        const lantern_reg_desc_t *d = &g_pwch_reg_table[i];
        const char *kstr = "SAME";
        char bstr[16], fstr[16];
        snprintf(bstr, sizeof(bstr), "0x%08x", (unsigned)diff.base_val[i]);
        snprintf(fstr, sizeof(fstr), "0x%08x", (unsigned)diff.follow_val[i]);
        if (diff.kind[i] == LANTERN_DIFF_CHANGED) kstr = "CHANGED";
        else if (diff.kind[i] == LANTERN_DIFF_MISSING_BASE)   { strcpy(bstr, "MISSING"); kstr = "MISSING_BASE"; }
        else if (diff.kind[i] == LANTERN_DIFF_MISSING_FOLLOW) { strcpy(fstr, "MISSING"); kstr = "MISSING_FOLLOW"; }
        else if (diff.kind[i] == LANTERN_DIFF_MISSING_BOTH)   { strcpy(bstr, "MISSING"); strcpy(fstr, "MISSING"); kstr = "MISSING_BOTH"; }
        pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
            "%02u %-6s %-14s 0x%08lx %-10s %-10s %s\n",
            (unsigned)i, d->group, d->name, (unsigned long)d->addr, bstr, fstr, kstr);
    }

    uint32_t idx = g_ds_store->next_export_idx % 100U;
    char target_path[32];
    snprintf(target_path, sizeof(target_path), "\\DATA\\PWCH%02u.TXT", (unsigned)idx);

    char actual_path[64];
    actual_path[0] = '\0';
    rc = kern_broker_file_write(target_path, g_export_buf, pos, actual_path, sizeof(actual_path));
    if (rc != 0) {
        job->state        = (uint8_t)LANTERN_JOB_FAILED;
        job->finished_ms  = kern_time_ms();
        job->result_code  = rc;
        job->export_state = (uint8_t)LANTERN_EXPORT_FAILED;
        job->result_vocab = (uint8_t)LANTERN_RES_PIPELINE_ERROR;
        snprintf(job->detail, sizeof(job->detail), "EXPORT FAILED %s rc=%d", target_path, rc);
        return rc;
    }

    g_ds_store->next_export_idx++;
    kern_inc_wb_exports();
    job->state         = (uint8_t)LANTERN_JOB_DONE;
    job->finished_ms   = kern_time_ms();
    job->result_code   = 0;
    job->export_state  = (uint8_t)LANTERN_EXPORT_DONE;
    job->result_vocab  = (uint8_t)LANTERN_RES_OK;
    job->bytes_written = (uint32_t)pos;
    snprintf(job->detail, sizeof(job->detail), "OK %s (%u B)",
             actual_path[0] ? actual_path : target_path, (unsigned)pos);
    if (out_path && out_path_cap > 0) {
        strncpy(out_path, actual_path[0] ? actual_path : target_path, out_path_cap - 1);
        out_path[out_path_cap - 1] = '\0';
    }
    return 0;
}

/* ============================================================================
 * Passive Frame Probe + Read-Only 24 MHz vdtime (Requirement #11)
 *
 * NEVER starts PWCH, NEVER writes P2M or PWCH registers!
 * If PWCH0 TRG == 0 or PWSA0 == 0 or PWLSIZE == 0 -> returns UNAVAILABLE.
 * ============================================================================ */
int kern_inst_frame_probe(lantern_frame_probe_t *out)
{
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    out->cntvct_ticks = lantern_cntvct();
    out->status       = (uint8_t)LANTERN_FRAME_UNAVAILABLE;

    lantern_job_t *job = alloc_job(LANTERN_JOB_KIND_FRAME, true);

    uint32_t trg     = lantern_mmio_read32(S5II_IMPRO_PWCH0_BASE + 0x00UL);
    uint32_t pwsa_lo = lantern_mmio_read32(S5II_IMPRO_PWCH0_BASE + 0x40UL);
    uint32_t pwsa_hi = lantern_mmio_read32(S5II_IMPRO_PWCH0_BASE + 0x44UL);
    uint32_t lsize   = lantern_mmio_read32(S5II_IMPRO_PWCH0_BASE + 0x80UL);
    uint32_t p2m_vw  = lantern_mmio_read32(S5II_IMPRO_P2M0_BASE  + 0x58UL) & 0xFFFFU;
    uint32_t p2m_hw  = lantern_mmio_read32(S5II_IMPRO_P2M0_BASE  + 0x5CUL) & 0xFFFFU;

    uint64_t pwsa_phys = ((uint64_t)(pwsa_hi & 0xFFU) << 32) | (uint64_t)pwsa_lo;
    out->pwsa_phys    = pwsa_phys;
    out->width_px     = p2m_hw;
    out->height_lines = p2m_vw;
    out->stride_bytes = lsize;

    if ((trg & 1U) == 0 || pwsa_phys == 0 || lsize == 0 || p2m_vw == 0) {
        snprintf(out->detail, sizeof(out->detail), "UNAVAILABLE (PWCH0 not streaming: trg=%u)", (unsigned)trg);
        job->state       = (uint8_t)LANTERN_JOB_DONE;
        job->finished_ms = kern_time_ms();
        job->result_code = 1; /* passive unavailable */
        strncpy(job->detail, out->detail, sizeof(job->detail) - 1);
        g_frame_last_bytes = 0;
        return 1;
    }

    /* Measure read-only 24 MHz vdtime over a brief <= 60 ms observation window */
    uint64_t win_end = lantern_cntvct() + 60UL * S5II_TICKS_PER_MS;
    uint32_t prev_sa = pwsa_lo;
    uint64_t first_t = 0, last_t = 0;
    uint32_t trans   = 0;
#ifndef LANTERN_HOST_TEST
    while (lantern_cntvct() < win_end && trans < 3U) {
        uint32_t cur_sa = lantern_mmio_read32(S5II_IMPRO_PWCH0_BASE + 0x40UL);
        if (cur_sa != prev_sa) {
            uint64_t now = lantern_cntvct();
            if (trans == 0) first_t = now;
            last_t = now;
            trans++;
            prev_sa = cur_sa;
        }
        kern_sleep_ms(1);
    }
#else
    (void)win_end; (void)prev_sa;
    first_t = out->cntvct_ticks;
    last_t  = first_t + 16667ULL * S5II_TICKS_PER_US;
    trans   = 2;
#endif
    out->vd_samples = trans;
    if (trans >= 2U && last_t > first_t) {
        out->vd_period_us = (uint32_t)(((last_t - first_t) / (uint64_t)(trans - 1U)) / S5II_TICKS_PER_US);
    }

    size_t want_bytes = (size_t)lsize * (size_t)p2m_vw;
    if (!g_frame_pool || g_frame_pool_cap == 0) {
        out->status = (uint8_t)LANTERN_FRAME_ERROR;
        snprintf(out->detail, sizeof(out->detail), "ERROR no frame pool");
        job->state = (uint8_t)LANTERN_JOB_FAILED;
        job->finished_ms = kern_time_ms();
        job->result_code = -2;
        return -2;
    }
    if (want_bytes > g_frame_pool_cap) want_bytes = g_frame_pool_cap;

#ifndef LANTERN_HOST_TEST
    /* Translate physical 0x4_xxxx_xxxx DMA address -> cached 0x1_xxxx_xxxx VA safely */
    uintptr_t src_va = 0;
    if (pwsa_phys >= 0x400000000ULL && pwsa_phys + want_bytes <= 0x4E0000000ULL) {
        src_va = (uintptr_t)(pwsa_phys - LANTERN_UNCACHED_DELTA);
    } else if (pwsa_phys >= 0x100000000ULL && pwsa_phys + want_bytes <= 0x1E0000000ULL) {
        src_va = (uintptr_t)pwsa_phys;
    } else {
        out->status = (uint8_t)LANTERN_FRAME_UNAVAILABLE;
        snprintf(out->detail, sizeof(out->detail), "UNAVAILABLE (pwsa 0x%lx out of DRAM)", (unsigned long)pwsa_phys);
        job->state = (uint8_t)LANTERN_JOB_DONE;
        job->finished_ms = kern_time_ms();
        job->result_code = 1;
        return 1;
    }
    lantern_dc_ivac_range(src_va, want_bytes);
    memcpy(g_frame_pool, (const void *)src_va, want_bytes);
#else
    /* Synthesize deterministic 12-bit Bayer ramp in host mock frame pool */
    for (size_t i = 0; i < want_bytes; i++) {
        g_frame_pool[i] = (uint8_t)((i * 13U + 0x5AU) & 0xFFU);
    }
#endif

    out->status       = (uint8_t)LANTERN_FRAME_CAPTURED;
    out->bytes_copied = (uint32_t)want_bytes;
    out->crc32        = simple_crc32(g_frame_pool, want_bytes);
    g_frame_last_bytes = want_bytes;

    snprintf(out->detail, sizeof(out->detail), "CAPTURED %ux%u stride=%u %uB vd=%uus",
             (unsigned)p2m_hw, (unsigned)p2m_vw, (unsigned)lsize,
             (unsigned)want_bytes, (unsigned)out->vd_period_us);
    job->state         = (uint8_t)LANTERN_JOB_DONE;
    job->finished_ms   = kern_time_ms();
    job->result_code   = 0;
    job->bytes_written = (uint32_t)want_bytes;
    strncpy(job->detail, out->detail, sizeof(job->detail) - 1);
    lantern_log_printf("INST: frame_probe %s crc=0x%08x\n", out->detail, (unsigned)out->crc32);
    return 0;
}

const uint8_t *kern_inst_frame_pool_ptr(size_t *out_bytes)
{
    if (out_bytes) *out_bytes = g_frame_last_bytes;
    return g_frame_pool;
}

uint32_t kern_inst_job_count(void) { return g_job_count; }

bool kern_inst_job_get(uint32_t index, lantern_job_t *out)
{
    if (index >= g_job_count || !out) return false;
    *out = g_jobs[index];
    return true;
}

bool kern_inst_job_find(uint32_t job_id, lantern_job_t *out)
{
    for (uint32_t i = 0; i < g_job_count; i++) {
        if (g_jobs[i].id == job_id) {
            if (out) *out = g_jobs[i];
            return true;
        }
    }
    return false;
}

bool kern_inst_has_active_capture_job(void)
{
    if (g_sim_active_capture) return true;
    for (uint32_t i = 0; i < g_job_count; i++) {
        if (g_jobs[i].is_capture &&
            (g_jobs[i].state == LANTERN_JOB_QUEUED || g_jobs[i].state == LANTERN_JOB_RUNNING)) {
            return true;
        }
    }
    return false;
}

uint32_t kern_inst_active_job_count(void)
{
    uint32_t n = g_sim_active_capture ? 1U : 0U;
    for (uint32_t i = 0; i < g_job_count; i++) {
        if (g_jobs[i].state == LANTERN_JOB_QUEUED || g_jobs[i].state == LANTERN_JOB_RUNNING)
            n++;
    }
    return n;
}

void kern_inst_cancel_pending_jobs(void)
{
    g_sim_active_capture = false;
    for (uint32_t i = 0; i < g_job_count; i++) {
        if (g_jobs[i].state == LANTERN_JOB_QUEUED || g_jobs[i].state == LANTERN_JOB_RUNNING) {
            g_jobs[i].state       = (uint8_t)LANTERN_JOB_CANCELLED;
            g_jobs[i].finished_ms = kern_time_ms();
        }
    }
}

void kern_inst_timing_sample(lantern_timing_sample_t *out)
{
    if (!out) return;
    out->cntvct_ticks   = lantern_cntvct();
    out->disp_commit_us = kern_disp_last_commit_us();
    out->disp_commits   = kern_disp_commit_count();
    out->pwch0_trg      = lantern_mmio_read32(S5II_IMPRO_PWCH0_BASE + 0x00UL);
    out->pwch0_intflg   = lantern_mmio_read32(S5II_IMPRO_PWCH0_BASE + 0x20UL);
    out->pwch0_pwsa0_l  = lantern_mmio_read32(S5II_IMPRO_PWCH0_BASE + 0x40UL);
    out->pwch0_lsize    = lantern_mmio_read32(S5II_IMPRO_PWCH0_BASE + 0x80UL);
    out->disp_gr0_addr  = lantern_mmio_read32(S5II_DISP_PIPE1_GR0_ADDR);
}

/* ============================================================================
 * Direct Internal Bayer RAW — Gate G1 Read-Only Hardware Probe (\DATA\RAWPROBE.TXT)
 *
 * 100% READ-ONLY MMIO/RAM snapshot of IMX410 active mode, SENTOP, SRO0..2_TOP,
 * B2B0..2_TOP, all SEN/SRO/B2B P2M & PWCH channels, and B2R_PIPE0..1.
 * ============================================================================ */
static uint64_t read_mmio64_pair(uintptr_t addr)
{
    uint32_t lo = lantern_mmio_read32(addr);
    uint32_t hi = lantern_mmio_read32(addr + 4UL);
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static size_t append_p2m_row(char *buf, size_t pos, size_t cap, const char *name, uintptr_t base)
{
    if (pos + 160U >= cap) return pos;
    uint32_t trg  = lantern_mmio_read32(base + 0x00UL);
    uint32_t paen = lantern_mmio_read32(base + 0x04UL);
    uint32_t ctl  = lantern_mmio_read32(base + 0x08UL);
    uint32_t ofs  = lantern_mmio_read32(base + 0x0CUL);
    uint32_t vs   = lantern_mmio_read32(base + 0x50UL) & 0xFFFFU;
    uint32_t hs   = lantern_mmio_read32(base + 0x54UL) & 0xFFFFU;
    uint32_t vw   = lantern_mmio_read32(base + 0x58UL) & 0xFFFFU;
    uint32_t hw   = lantern_mmio_read32(base + 0x5CUL) & 0xFFFFU;
    return pos + (size_t)snprintf(buf + pos, cap - pos,
        "P2M %-10s base=0x%08lx trg=0x%x paen=0x%x ctl=0x%08x ofs=0x%x crop=%u,%u size=%ux%u\n",
        name, (unsigned long)base, (unsigned)trg, (unsigned)paen, (unsigned)ctl,
        (unsigned)ofs, (unsigned)hs, (unsigned)vs, (unsigned)hw, (unsigned)vw);
}

static size_t append_pwch_row(char *buf, size_t pos, size_t cap, const char *name, uintptr_t base,
                              uint8_t *active_cnt, lantern_raw_probe_summary_t *sum)
{
    if (pos + 240U >= cap) return pos;
    uint32_t trg   = lantern_mmio_read32(base + 0x00UL);
    uint32_t paen  = lantern_mmio_read32(base + 0x04UL);
    uint32_t pws   = lantern_mmio_read32(base + 0x08UL);
    uint32_t axctl = lantern_mmio_read32(base + 0x0CUL);
    uint32_t ctl   = lantern_mmio_read32(base + 0x10UL);
    uint32_t scctl = lantern_mmio_read32(base + 0x14UL);
    uint32_t abctl = lantern_mmio_read32(base + 0x18UL);
    uint32_t intf  = lantern_mmio_read32(base + 0x20UL);
    uint64_t sa0   = read_mmio64_pair(base + 0x40UL);
    uint64_t sa1   = read_mmio64_pair(base + 0x48UL);
    uint64_t sa2   = read_mmio64_pair(base + 0x50UL);
    uint64_t sa3   = read_mmio64_pair(base + 0x58UL);
    uint32_t lsize = lantern_mmio_read32(base + 0x80UL);
    uint32_t pwdw  = lantern_mmio_read32(base + 0x84UL);
    uint32_t bmoni = lantern_mmio_read32(base + 0x88UL);

    bool active = ((trg & 1U) != 0U) || (paen != 0U) || (lsize != 0U);
    if (active) {
        if (active_cnt) (*active_cnt)++;
        if (sum && !sum->first_active_name[0]) {
            strncpy(sum->first_active_name, name, sizeof(sum->first_active_name) - 1);
            sum->first_active_pwsa   = sa0;
            sum->first_active_stride = lsize;
        }
    }
    return pos + (size_t)snprintf(buf + pos, cap - pos,
        "PWCH %-10s base=0x%08lx act=%u trg=0x%x paen=0x%x pws=0x%x ax=0x%x ctl=0x%x "
        "sc=0x%x ab=0x%x iflg=0x%x lsize=%u dw=%u bmoni=0x%x "
        "sa0=0x%09lx sa1=0x%09lx sa2=0x%09lx sa3=0x%09lx\n",
        name, (unsigned long)base, active ? 1U : 0U, (unsigned)trg, (unsigned)paen,
        (unsigned)pws, (unsigned)axctl, (unsigned)ctl, (unsigned)scctl, (unsigned)abctl,
        (unsigned)intf, (unsigned)lsize, (unsigned)pwdw, (unsigned)bmoni,
        (unsigned long)sa0, (unsigned long)sa1, (unsigned long)sa2, (unsigned long)sa3);
}

int kern_inst_raw_probe_export(lantern_raw_probe_summary_t *out)
{
    if (!g_export_buf || g_export_cap < 8192U)
        return -1;

    lantern_raw_probe_summary_t sum;
    memset(&sum, 0, sizeof(sum));
    lantern_job_t *job = alloc_job(LANTERN_JOB_KIND_RAW_PROBE, true);

    uint64_t ticks      = lantern_cntvct();
    uint32_t uptime_ms  = kern_time_ms();
    uint64_t sensor_ptr = read_mmio64_pair(S5II_IMX410_MODE_PTR_VA);
    uint64_t b2r0_mmio  = read_mmio64_pair(S5II_B2R_PIPE0_MMIO);
    uint64_t b2r1_mmio  = read_mmio64_pair(S5II_B2R_PIPE1_MMIO);
    uint64_t b2r0_bss   = read_mmio64_pair(S5II_B2R_PIPE0_BSS);
    uint64_t b2r1_bss   = read_mmio64_pair(S5II_B2R_PIPE1_BSS);
    sum.sensor_ptr      = sensor_ptr;
    sum.b2r0_addr       = b2r0_mmio;

    size_t pos = 0, cap = g_export_cap;
    pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
        "# LUMIX LIGHTBULB OS — DIRECT BAYER RAW HW PROBE (READ-ONLY)\n"
        "SCHEMA=rawprobe-v1\n"
        "FW_ID=%s\n"
        "CNTVCT=%lu\n"
        "UPTIME_MS=%u\n"
        "SENSOR_PTR=0x%09lx\n"
        "B2R_PIPE0_MMIO=0x%09lx\n"
        "B2R_PIPE0_BSS=0x%09lx\n"
        "B2R_PIPE1_MMIO=0x%09lx\n"
        "B2R_PIPE1_BSS=0x%09lx\n",
        LANTERN_FW_ID_STR, (unsigned long)ticks, (unsigned)uptime_ms,
        (unsigned long)sensor_ptr,
        (unsigned long)b2r0_mmio, (unsigned long)b2r0_bss,
        (unsigned long)b2r1_mmio, (unsigned long)b2r1_bss);

    /* SENTOP (0x16000000) */
    pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
        "TOP SENTOP base=0x%08lx sr=0x%08x clkstp=0x%016lx macro1=0x%016lx macro2=0x%016lx "
        "ctl1_0=0x%016lx ctl1_1=0x%016lx ctl1_2=0x%016lx ctl2=0x%016lx "
        "chout=0x%08x ctl3=0x%016lx\n",
        (unsigned long)S5II_IMPRO_SENTOP_BASE,
        (unsigned)lantern_mmio_read32(S5II_IMPRO_SENTOP_BASE + 0x00UL),
        (unsigned long)read_mmio64_pair(S5II_IMPRO_SENTOP_BASE + 0x08UL),
        (unsigned long)read_mmio64_pair(S5II_IMPRO_SENTOP_BASE + 0x10UL),
        (unsigned long)read_mmio64_pair(S5II_IMPRO_SENTOP_BASE + 0x18UL),
        (unsigned long)read_mmio64_pair(S5II_IMPRO_SENTOP_BASE + 0x20UL),
        (unsigned long)read_mmio64_pair(S5II_IMPRO_SENTOP_BASE + 0x28UL),
        (unsigned long)read_mmio64_pair(S5II_IMPRO_SENTOP_BASE + 0x30UL),
        (unsigned long)read_mmio64_pair(S5II_IMPRO_SENTOP_BASE + 0x40UL),
        (unsigned)lantern_mmio_read32(S5II_IMPRO_SENTOP_BASE + 0x1DCUL),
        (unsigned long)read_mmio64_pair(S5II_IMPRO_SENTOP_BASE + 0x228UL));

    /* SRO[0..2].SROTOP (0x16100000 + u*0x8000) */
    for (uint32_t u = 0; u < 3U; u++) {
        uintptr_t tb = S5II_IMPRO_SROTOP_BASE + (uintptr_t)u * S5II_IMPRO_SRO_STRIDE;
        char tname[16];
        snprintf(tname, sizeof(tname), "SRO%u_TOP", (unsigned)u);
        if (pos + 200U < cap) {
            pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
                "TOP %-8s base=0x%08lx sr=0x%08x clkstp=0x%08x ctl1=0x%016lx "
                "ctl2=0x%08x dwctl=0x%08x chout=0x%08x ctl3=0x%08x cstop=0x%08x cmoni=0x%08x\n",
                tname, (unsigned long)tb,
                (unsigned)lantern_mmio_read32(tb + 0x00UL),
                (unsigned)lantern_mmio_read32(tb + 0x04UL),
                (unsigned long)read_mmio64_pair(tb + 0x10UL),
                (unsigned)lantern_mmio_read32(tb + 0x18UL),
                (unsigned)lantern_mmio_read32(tb + 0x1CUL),
                (unsigned)lantern_mmio_read32(tb + 0x50UL),
                (unsigned)lantern_mmio_read32(tb + 0x60UL),
                (unsigned)lantern_mmio_read32(tb + 0xA0UL),
                (unsigned)lantern_mmio_read32(tb + 0xA4UL));
        }
    }

    /* B2B[0..2].B2BTOP (0x16200000 + u*0x8000) */
    for (uint32_t u = 0; u < 3U; u++) {
        uintptr_t tb = S5II_IMPRO_B2BTOP_BASE + (uintptr_t)u * S5II_IMPRO_B2B_STRIDE;
        char tname[16];
        snprintf(tname, sizeof(tname), "B2B%u_TOP", (unsigned)u);
        if (pos + 160U < cap) {
            pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
                "TOP %-8s base=0x%08lx sr=0x%08x clkstp=0x%08x ctl1=0x%016lx ctl2=0x%08x\n",
                tname, (unsigned long)tb,
                (unsigned)lantern_mmio_read32(tb + 0x00UL),
                (unsigned)lantern_mmio_read32(tb + 0x04UL),
                (unsigned long)read_mmio64_pair(tb + 0x10UL),
                (unsigned)lantern_mmio_read32(tb + 0x18UL));
        }
    }

    /* SEN.P2M[0..7] & SEN.PWCH[0..7] */
    for (uint32_t ch = 0; ch < 8U; ch++) {
        char nm[16];
        snprintf(nm, sizeof(nm), "SEN_P2M%u", (unsigned)ch);
        pos = append_p2m_row(g_export_buf, pos, cap, nm, S5II_IMPRO_P2M0_BASE + (uintptr_t)ch * 0x100UL);
    }
    for (uint32_t ch = 0; ch < 8U; ch++) {
        char nm[16];
        snprintf(nm, sizeof(nm), "SEN_PWCH%u", (unsigned)ch);
        pos = append_pwch_row(g_export_buf, pos, cap, nm,
                              S5II_IMPRO_PWCH0_BASE + (uintptr_t)ch * 0x100UL,
                              &sum.sen_active_cnt, &sum);
    }

    /* SRO[0..2].P2M[0..1] & SRO[0..2].PWCH[0..1] */
    for (uint32_t u = 0; u < 3U; u++) {
        for (uint32_t ch = 0; ch < 2U; ch++) {
            char nm[16];
            snprintf(nm, sizeof(nm), "SRO%u_P2M%u", (unsigned)u, (unsigned)ch);
            pos = append_p2m_row(g_export_buf, pos, cap, nm,
                                 S5II_IMPRO_SRO0_P2M0_BASE + (uintptr_t)u * S5II_IMPRO_SRO_STRIDE + (uintptr_t)ch * 0x100UL);
        }
        for (uint32_t ch = 0; ch < 2U; ch++) {
            char nm[16];
            snprintf(nm, sizeof(nm), "SRO%u_PWCH%u", (unsigned)u, (unsigned)ch);
            pos = append_pwch_row(g_export_buf, pos, cap, nm,
                                  S5II_IMPRO_SRO0_PWCH0_BASE + (uintptr_t)u * S5II_IMPRO_SRO_STRIDE + (uintptr_t)ch * 0x100UL,
                                  &sum.sro_active_cnt, &sum);
        }
    }

    /* B2B[0..2].P2M[0..1] & B2B[0..2].PWCH[0..1] */
    for (uint32_t u = 0; u < 3U; u++) {
        for (uint32_t ch = 0; ch < 2U; ch++) {
            char nm[16];
            snprintf(nm, sizeof(nm), "B2B%u_P2M%u", (unsigned)u, (unsigned)ch);
            pos = append_p2m_row(g_export_buf, pos, cap, nm,
                                 S5II_IMPRO_B2B0_P2M0_BASE + (uintptr_t)u * S5II_IMPRO_B2B_STRIDE + (uintptr_t)ch * 0x100UL);
        }
        for (uint32_t ch = 0; ch < 2U; ch++) {
            char nm[16];
            snprintf(nm, sizeof(nm), "B2B%u_PWCH%u", (unsigned)u, (unsigned)ch);
            pos = append_pwch_row(g_export_buf, pos, cap, nm,
                                  S5II_IMPRO_B2B0_PWCH0_BASE + (uintptr_t)u * S5II_IMPRO_B2B_STRIDE + (uintptr_t)ch * 0x100UL,
                                  &sum.b2b_active_cnt, &sum);
        }
    }

    if (pos + 128U < cap) {
        pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
            "SUMMARY sen_active=%u sro_active=%u b2b_active=%u first=%s\n",
            (unsigned)sum.sen_active_cnt, (unsigned)sum.sro_active_cnt,
            (unsigned)sum.b2b_active_cnt,
            sum.first_active_name[0] ? sum.first_active_name : "NONE");
    }

    char actual[64];
    actual[0] = '\0';
    int rc = kern_broker_file_write("\\DATA\\RAWPROBE.TXT", g_export_buf, pos, actual, sizeof(actual));
    if (rc != 0) {
        job->state        = (uint8_t)LANTERN_JOB_FAILED;
        job->finished_ms  = kern_time_ms();
        job->result_code  = rc;
        job->export_state = (uint8_t)LANTERN_EXPORT_FAILED;
        job->result_vocab = (uint8_t)LANTERN_RES_PIPELINE_ERROR;
        snprintf(sum.detail, sizeof(sum.detail), "RAWPROBE write FAILED rc=%d", rc);
        strncpy(job->detail, sum.detail, sizeof(job->detail) - 1);
        if (out) *out = sum;
        return rc;
    }

    sum.bytes_written = (uint32_t)pos;
    strncpy(sum.out_path, actual[0] ? actual : "\\DATA\\RAWPROBE.TXT", sizeof(sum.out_path) - 1);
    snprintf(sum.detail, sizeof(sum.detail), "OK SEN:%u SRO:%u B2B:%u -> %s",
             (unsigned)sum.sen_active_cnt, (unsigned)sum.sro_active_cnt,
             (unsigned)sum.b2b_active_cnt, sum.out_path);

    job->state         = (uint8_t)LANTERN_JOB_DONE;
    job->finished_ms   = kern_time_ms();
    job->result_code   = 0;
    job->export_state  = (uint8_t)LANTERN_EXPORT_DONE;
    job->result_vocab  = (uint8_t)LANTERN_RES_OK;
    job->bytes_written = (uint32_t)pos;
    strncpy(job->detail, sum.detail, sizeof(job->detail) - 1);
    lantern_log_printf("INST: raw_probe %s (%u B)\n", sum.detail, (unsigned)pos);
    if (out) *out = sum;
    return 0;
}

/* ============================================================================
 * Direct Internal Bayer RAW — Gate G3 Multi-Chunk DFS SD Write Benchmark
 *
 * Sweeps direct dfs_write() chunk sizes: 64 KiB, 256 KiB, 1 MiB, 4 MiB
 * (16 MiB per pass on camera, bounded on host test). Pure integer math (0 FP!).
 * ============================================================================ */
int kern_inst_sd_bench_prog(uint32_t total_mib, lantern_sd_bench_result_t *out,
                            lantern_sd_bench_cb_t cb, void *cb_ctx)
{
    if (!g_frame_pool || g_frame_pool_cap < 65536U || !g_export_buf || g_export_cap < 4096U)
        return -1;

    lantern_sd_bench_result_t res;
    memset(&res, 0, sizeof(res));
    lantern_job_t *job = alloc_job(LANTERN_JOB_KIND_SD_BENCH, false);

    static const uint32_t k_sweep_kib[4] = { 64U, 256U, 1024U, 4096U };
    static const char *const k_sweep_lbl[4] = { "64K", "256K", "1M", "4M" };

    /* Fill up to 4 MiB (or g_frame_pool_cap on host) with non-compressible xorshift32 */
    uint32_t fill_bytes = (g_frame_pool_cap >= 4U * 1048576U) ? (4U * 1048576U) : (uint32_t)g_frame_pool_cap;
    uint32_t x = 0x13579BDFU;
    uint32_t *wptr = (uint32_t *)g_frame_pool;
    uint32_t words = fill_bytes / 4U;
    for (uint32_t i = 0; i < words; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        wptr[i] = x;
    }

    uint32_t pass_bytes = (total_mib == 0U) ? (16U * 1048576U) : (total_mib * 1048576U);
    if (pass_bytes > 32U * 1048576U) pass_bytes = 32U * 1048576U;
#ifdef LANTERN_HOST_TEST
    pass_bytes = 4U * 65536U; /* 256 KiB per pass for fast host tests */
#endif

    size_t pos = 0, cap = g_export_cap;
    pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
        "# LUMIX LIGHTBULB OS — MULTI-CHUNK & 64M SUSTAINED SD BENCHMARK (GATE G3)\n"
        "SCHEMA=sdbench-v3\n"
        "FW_ID=%s\n"
        "PASS_BYTES=%u\n"
        "# SWEEP LABEL DFS_CHUNK_B BYTES TOTAL_MS MBPS MIN_MS AVG_MS MAX_MS RC\n",
        LANTERN_FW_ID_STR, (unsigned)pass_bytes);

    int any_ok = 0;
    uint32_t best_mbps10 = 0;
    uint32_t best_kib    = 64U;
    uint32_t best_min_ms = 0, best_avg_ms = 0, best_max_ms = 0;
    uint32_t best_total_ms = 0, best_chunks = 0, best_bytes = 0;

    for (uint32_t s = 0; s < 4U; s++) {
        if (cb) cb(s, 5U, k_sweep_lbl[s], 0U, false, cb_ctx);
        uint32_t dfs_chunk = k_sweep_kib[s] * 1024U;
        uint32_t io_bytes  = (dfs_chunk >= 1048576U) ? dfs_chunk : 1048576U;
        if (io_bytes > fill_bytes) io_bytes = fill_bytes;
        uint32_t iters = pass_bytes / io_bytes;
        if (iters == 0U) iters = 1U;
        if (iters > 64U) iters = 64U;

        char bin_path[64];
        bin_path[0] = '\0';
        int fd = kern_broker_file_open("\\DATA\\SDBENCH.BIN", LANTERN_FMODE_WRITE, bin_path, sizeof(bin_path));
        if (fd < 1) {
            if (pos + 96U < cap) {
                pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
                    "SWEEP %-4s %u 0 0 0.0 0 0 0 %d\n",
                    k_sweep_lbl[s], (unsigned)dfs_chunk, fd);
            }
            if (cb) cb(s, 5U, k_sweep_lbl[s], 0U, true, cb_ctx);
            continue;
        }

        uint64_t t_start   = lantern_cntvct();
        uint64_t min_ticks = UINT64_MAX;
        uint64_t max_ticks = 0;
        uint64_t sum_ticks = 0;
        uint32_t wrote_tot = 0;
        uint32_t done_cnt  = 0;
        int rc = 0;

        for (uint32_t i = 0; i < iters; i++) {
            uint64_t c0 = lantern_cntvct();
            size_t wrote = 0;
            rc = kern_broker_file_write_fd_chunk(fd, g_frame_pool, io_bytes, dfs_chunk, &wrote);
            uint64_t c1 = lantern_cntvct();
            uint64_t dt = (c1 > c0) ? (c1 - c0) : 1ULL;
            if (dt < min_ticks) min_ticks = dt;
            if (dt > max_ticks) max_ticks = dt;
            sum_ticks += dt;
            wrote_tot += (uint32_t)wrote;
#ifndef LANTERN_HOST_TEST
            kern_disp_anti_clear_tick();
#endif
            if (rc != 0 || wrote != io_bytes) {
                if (rc == 0) rc = -6;
                break;
            }
            done_cnt++;
        }

        int crc = kern_broker_file_close(fd);
        uint64_t t_end = lantern_cntvct();
        if (rc == 0 && crc != 0) rc = crc;

        uint64_t total_ticks = (t_end > t_start) ? (t_end - t_start) : 1ULL;
        uint32_t total_ms = (uint32_t)(total_ticks / S5II_TICKS_PER_MS);
        uint32_t min_ms   = done_cnt ? (uint32_t)(min_ticks / S5II_TICKS_PER_MS) : 0U;
        uint32_t avg_ms   = done_cnt ? (uint32_t)((sum_ticks / (uint64_t)done_cnt) / S5II_TICKS_PER_MS) : 0U;
        uint32_t max_ms   = done_cnt ? (uint32_t)(max_ticks / S5II_TICKS_PER_MS) : 0U;
        uint64_t mbps10_u64 = (rc == 0) ? (((uint64_t)wrote_tot * 240ULL) / total_ticks) : 0ULL;
        uint32_t mbps10 = (mbps10_u64 > 99999ULL) ? 99999U : (uint32_t)mbps10_u64;
        res.sweep_mbps_x10[s] = mbps10;
        if (cb) cb(s, 5U, k_sweep_lbl[s], mbps10, true, cb_ctx);

        if (pos + 120U < cap) {
            pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
                "SWEEP %-4s %u %u %u %u.%u %u %u %u %d\n",
                k_sweep_lbl[s], (unsigned)dfs_chunk, (unsigned)wrote_tot, (unsigned)total_ms,
                (unsigned)(mbps10 / 10U), (unsigned)(mbps10 % 10U),
                (unsigned)min_ms, (unsigned)avg_ms, (unsigned)max_ms, rc);
        }

        if (rc == 0) {
            any_ok = 1;
            if (mbps10 >= best_mbps10) {
                best_mbps10   = mbps10;
                best_kib      = k_sweep_kib[s];
                best_min_ms   = min_ms;
                best_avg_ms   = avg_ms;
                best_max_ms   = max_ms;
                best_total_ms = total_ms;
                best_chunks   = done_cnt;
                best_bytes    = wrote_tot;
            }
        }
    }

    /* Pass 5: Sustained 64 MiB Endurance Stress Test (16 x 4 MiB chunks) to verify
     * honest post-SLC-cache sustained speed and worst-case card GC stall! */
    if (any_ok) {
        if (cb) cb(4U, 5U, "64M", 0U, false, cb_ctx);
        uint32_t dfs_chunk = best_kib * 1024U;
        uint32_t io_bytes  = fill_bytes;
        uint32_t sust_iters = 16U; /* 16 x 4 MiB = 64 MiB on camera */
#ifdef LANTERN_HOST_TEST
        sust_iters = 4U;
#endif
        char bin_path[64];
        bin_path[0] = '\0';
        int fd = kern_broker_file_open("\\DATA\\SDBENCH.BIN", LANTERN_FMODE_WRITE, bin_path, sizeof(bin_path));
        if (fd >= 1) {
            uint64_t t_start = lantern_cntvct();
            uint64_t max_ticks = 0, tail_ticks = 0;
            uint32_t wrote_tot = 0, tail_bytes = 0, done_cnt = 0;
            int rc = 0;
            for (uint32_t i = 0; i < sust_iters; i++) {
                uint64_t c0 = lantern_cntvct();
                size_t wrote = 0;
                rc = kern_broker_file_write_fd_chunk(fd, g_frame_pool, io_bytes, dfs_chunk, &wrote);
                uint64_t c1 = lantern_cntvct();
                uint64_t dt = (c1 > c0) ? (c1 - c0) : 1ULL;
                if (dt > max_ticks) max_ticks = dt;
                wrote_tot += (uint32_t)wrote;
                /* First 4 chunks (16 MiB) warm/fill SLC cache; measure tail on remaining chunks */
                if (i >= (sust_iters / 4U)) {
                    tail_ticks += dt;
                    tail_bytes += (uint32_t)wrote;
                }
#ifndef LANTERN_HOST_TEST
                kern_disp_anti_clear_tick();
#endif
                if (rc != 0 || wrote != io_bytes) { if (rc == 0) rc = -6; break; }
                done_cnt++;
            }
            int crc = kern_broker_file_close(fd);
            uint64_t t_end = lantern_cntvct();
            if (rc == 0 && crc != 0) rc = crc;

            if (rc == 0 && done_cnt > 0U) {
                uint64_t tot_t = (t_end > t_start) ? (t_end - t_start) : 1ULL;
                uint64_t s64   = ((uint64_t)wrote_tot * 240ULL) / tot_t;
                uint64_t stail = (tail_ticks > 0ULL && tail_bytes > 0U)
                                     ? (((uint64_t)tail_bytes * 240ULL) / tail_ticks) : s64;
                uint64_t smin  = (max_ticks > 0ULL) ? (((uint64_t)io_bytes * 240ULL) / max_ticks) : s64;
                res.sustained_64m_mbps_x10       = (s64   > 99999ULL) ? 99999U : (uint32_t)s64;
                res.sustained_tail_mbps_x10      = (stail > 99999ULL) ? 99999U : (uint32_t)stail;
                res.sustained_min_chunk_mbps_x10 = (smin  > 99999ULL) ? 99999U : (uint32_t)smin;
                res.sustained_max_ms             = (uint32_t)(max_ticks / S5II_TICKS_PER_MS);
                if (res.sustained_max_ms > best_max_ms) best_max_ms = res.sustained_max_ms;
                /* Use honest post-SLC sustained speed if lower than quick 16M sweep! */
                if (res.sustained_tail_mbps_x10 > 0U && res.sustained_tail_mbps_x10 < best_mbps10) {
                    best_mbps10 = res.sustained_tail_mbps_x10;
                }
                if (pos + 220U < cap) {
                    pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
                        "SUSTAINED_64M_BYTES=%u\n"
                        "SUSTAINED_64M_MBPS=%u.%u\n"
                        "SUSTAINED_TAIL_MBPS=%u.%u\n"
                        "SUSTAINED_MIN_CHUNK_MBPS=%u.%u\n"
                        "SUSTAINED_MAX_MS=%u\n",
                        (unsigned)wrote_tot,
                        (unsigned)(res.sustained_64m_mbps_x10 / 10U), (unsigned)(res.sustained_64m_mbps_x10 % 10U),
                        (unsigned)(res.sustained_tail_mbps_x10 / 10U), (unsigned)(res.sustained_tail_mbps_x10 % 10U),
                        (unsigned)(res.sustained_min_chunk_mbps_x10 / 10U), (unsigned)(res.sustained_min_chunk_mbps_x10 % 10U),
                        (unsigned)res.sustained_max_ms);
                }
                if (cb) cb(4U, 5U, "64M", res.sustained_64m_mbps_x10, true, cb_ctx);
            } else {
                if (cb) cb(4U, 5U, "64M", 0U, true, cb_ctx);
            }
        } else {
            if (cb) cb(4U, 5U, "64M", 0U, true, cb_ctx);
        }
    }

    if (!any_ok) {
        job->state        = (uint8_t)LANTERN_JOB_FAILED;
        job->finished_ms  = kern_time_ms();
        job->result_code  = -5;
        job->result_vocab = (uint8_t)LANTERN_RES_PIPELINE_ERROR;
        snprintf(res.detail, sizeof(res.detail), "SDBENCH all chunk sizes FAILED");
        strncpy(job->detail, res.detail, sizeof(job->detail) - 1);
        if (out) *out = res;
        return -5;
    }

    res.total_bytes    = best_bytes;
    res.chunk_bytes    = best_kib * 1024U;
    res.chunks_written = best_chunks;
    res.total_ms       = best_total_ms;
    res.mbps_x10       = best_mbps10;
    res.best_chunk_kib = best_kib;
    res.min_chunk_ms   = best_min_ms;
    res.avg_chunk_ms   = best_avg_ms;
    res.max_chunk_ms   = best_max_ms;

    const char *rating = (best_mbps10 >= 1050U) ? "EXCELLENT_V90" :
                         (best_mbps10 >= 500U)  ? "GREAT_V60" :
                         (best_mbps10 >= 320U)  ? "GOOD_V30" :
                         (best_mbps10 >= 200U)  ? "FAIR_BASIC" : "TOO_SLOW";
    const char *v2k_scope = (best_mbps10 >= 210U) ? "PASS" : "BURST_ONLY";
    const char *v2k_log8  = (best_mbps10 >= 330U) ? "PASS" : "BURST_ONLY";
    const char *v2k_loss  = (best_mbps10 >= 490U) ? "PASS" : "BURST_ONLY";
    const char *v3k_cont  = (best_mbps10 >= 730U) ? "PASS" : "BURST_ONLY";

    if (pos + 320U < cap) {
        pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
            "BEST_CHUNK_KIB=%u\n"
            "SUSTAINED_MBPS=%u.%u\n"
            "CARD_RATING=%s\n"
            "MAX_CHUNK_MS=%u\n"
            "VERDICT_2K_SCOPE_24P=%s\n"
            "VERDICT_2K_OG_LOG8_24P=%s\n"
            "VERDICT_2K_OG_LOSSLESS_24P=%s\n"
            "VERDICT_3K_OG_24P=%s\n"
            "# END_SDBENCH\n",
            (unsigned)best_kib,
            (unsigned)(best_mbps10 / 10U), (unsigned)(best_mbps10 % 10U),
            rating, (unsigned)best_max_ms,
            v2k_scope, v2k_log8, v2k_loss, v3k_cont);
    }

    char rep_path[64];
    rep_path[0] = '\0';
    int wrc = kern_broker_file_write("\\DATA\\SDBENCH.TXT", g_export_buf, pos, rep_path, sizeof(rep_path));
    strncpy(res.out_path, rep_path[0] ? rep_path : "\\DATA\\SDBENCH.TXT", sizeof(res.out_path) - 1);
    snprintf(res.detail, sizeof(res.detail), "Best %u.%uMB/s @%uK (64K:%u.%u 256K:%u.%u 1M:%u.%u 4M:%u.%u)",
             (unsigned)(best_mbps10 / 10U), (unsigned)(best_mbps10 % 10U), (unsigned)best_kib,
             (unsigned)(res.sweep_mbps_x10[0] / 10U), (unsigned)(res.sweep_mbps_x10[0] % 10U),
             (unsigned)(res.sweep_mbps_x10[1] / 10U), (unsigned)(res.sweep_mbps_x10[1] % 10U),
             (unsigned)(res.sweep_mbps_x10[2] / 10U), (unsigned)(res.sweep_mbps_x10[2] % 10U),
             (unsigned)(res.sweep_mbps_x10[3] / 10U), (unsigned)(res.sweep_mbps_x10[3] % 10U));

    job->state         = (wrc == 0) ? (uint8_t)LANTERN_JOB_DONE : (uint8_t)LANTERN_JOB_FAILED;
    job->finished_ms   = kern_time_ms();
    job->result_code   = wrc;
    job->export_state  = (wrc == 0) ? (uint8_t)LANTERN_EXPORT_DONE : (uint8_t)LANTERN_EXPORT_FAILED;
    job->result_vocab  = (wrc == 0) ? (uint8_t)LANTERN_RES_OK : (uint8_t)LANTERN_RES_PIPELINE_ERROR;
    job->bytes_written = best_bytes;
    strncpy(job->detail, res.detail, sizeof(job->detail) - 1);
    lantern_log_printf("INST: sd_bench %s\n", res.detail);
    if (out) *out = res;
    return wrc;
}

int kern_inst_sd_bench(uint32_t total_mib, lantern_sd_bench_result_t *out)
{
    return kern_inst_sd_bench_prog(total_mib, out, NULL, NULL);
}

/* ============================================================================
 * Linux image dump (USB-SSD research, step S0-1 in docs/raw/USB_SSD_RAW_PIPE.md)
 *
 * The Linux core boots from images that stay in RAM for the whole session:
 * zboot + Image.gz, the DTB, and the two RAM-backed squashfs root file systems
 * (slram0/slram1). This copies them to \DATA\LX*.BIN plus a manifest, so the
 * USB host modules (dwc3-milbeaut.ko, xhci-plat-hcd.ko, uhadev.ko) and the
 * kernel configuration can be studied on a computer.
 *
 * Read-only: nothing outside the frame pool and the export buffer is written.
 * Every 4 KiB page is checked with AT S1E1R first; a page that is not mapped
 * as normal memory stops that region before it is touched. After each chunk
 * is written, the source is compared with the copy again, so a region that
 * changed while it was copied is reported instead of silently mixed.
 * ============================================================================ */

#define LXD_SPAN_VA     0x100180000ULL                   /* first byte any region can use */
#define LXD_SPAN_END    0x103700000ULL                   /* Linux RAM starts here */
#define LXD_VA_TO_PA    0x300000000ULL                   /* 0x1_xxxx_xxxx -> 0x4_xxxx_xxxx */
#define LXD_CHUNK       (4U * 1048576U)

typedef enum { LXD_FIXED = 0, LXD_FDT = 1, LXD_SQFS = 2 } lxd_kind_t;

typedef struct {
    const char *name;
    const char *path;
    uint64_t    va;
    uint32_t    max_len;
    uint8_t     kind;
} lxd_region_t;

/* Addresses: docs/S5II_MEMORY_MAP.md (Linux boot images rows). */
static const lxd_region_t k_lxd_regions[] = {
    { "kernel",  "\\DATA\\LXKERN.BIN", 0x100180000ULL, 0x01110000U, LXD_FIXED }, /* zboot + Image.gz */
    { "dtb",     "\\DATA\\LXDTB.BIN",  0x101290000ULL, 0x00010000U, LXD_FDT   },
    { "rootfs1", "\\DATA\\LXRFS1.BIN", 0x1012A0000ULL, 0x00400000U, LXD_SQFS  }, /* slram0 */
    { "rootfs2", "\\DATA\\LXRFS2.BIN", 0x1016A0000ULL, 0x02060000U, LXD_SQFS  }, /* slram1 */
};
#define LXD_REGION_COUNT (sizeof(k_lxd_regions) / sizeof(k_lxd_regions[0]))

#ifdef LANTERN_HOST_TEST
static const uint8_t *g_lxd_test_base = NULL;
static size_t         g_lxd_test_len  = 0;

void kern_inst_linux_dump_set_test_image(const uint8_t *base, size_t len)
{
    g_lxd_test_base = base;
    g_lxd_test_len  = len;
}
#endif

/* Pointer to read `va` through, or NULL when it is outside the dump span. */
static const uint8_t *lxd_src(uint64_t va)
{
    if (va < LXD_SPAN_VA || va >= LXD_SPAN_END) return NULL;
#ifdef LANTERN_HOST_TEST
    if (!g_lxd_test_base || va - LXD_SPAN_VA >= g_lxd_test_len) return NULL;
    return g_lxd_test_base + (va - LXD_SPAN_VA);
#else
    return (const uint8_t *)(uintptr_t)va;
#endif
}

/* True when every 4 KiB page of [va, va + len) translates to normal memory. */
static bool lxd_pages_normal(uint64_t va, uint64_t len)
{
    if (len == 0 || va + len < va || va + len > LXD_SPAN_END) return false;
#ifdef LANTERN_HOST_TEST
    return lxd_src(va) != NULL && lxd_src(va + len - 1U) != NULL;
#else
    for (uint64_t p = va & ~0xFFFULL; p < va + len; p += 0x1000ULL) {
        uint64_t par;
        __asm__ volatile("at s1e1r, %1\n\tisb\n\tmrs %0, par_el1" : "=r"(par) : "r"(p) : "memory");
        if (par & 1ULL) return false;                   /* translation fault */
        if (((par >> 56) & 0xF0ULL) == 0ULL) return false; /* device memory */
    }
    return true;
#endif
}

static uint32_t g_lxd_crc_tab[256];

static uint32_t lxd_crc32_update(uint32_t crc, const uint8_t *p, size_t n)
{
    if (g_lxd_crc_tab[1] == 0U) {
        for (uint32_t i = 0; i < 256U; i++) {
            uint32_t c = i;
            for (int b = 0; b < 8; b++) c = (c >> 1) ^ (0xEDB88320U & (uint32_t)-(int32_t)(c & 1U));
            g_lxd_crc_tab[i] = c;
        }
    }
    crc = ~crc;
    for (size_t i = 0; i < n; i++) crc = g_lxd_crc_tab[(crc ^ p[i]) & 0xFFU] ^ (crc >> 8);
    return ~crc;
}

static inline uint32_t lxd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static inline uint64_t lxd_le64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

/* Bytes to copy for one region; 0 when its header is missing. `magic` gets a short note for the manifest. */
static uint32_t lxd_region_len(const lxd_region_t *r, char *magic, size_t magic_cap)
{
    if (!lxd_pages_normal(r->va, 0x1000U)) {
        snprintf(magic, magic_cap, "unmapped");
        return 0;
    }
    const uint8_t *h = lxd_src(r->va);
    if (r->kind == LXD_FDT) {
        uint32_t size = lxd_be32(h + 4);
        if (lxd_be32(h) != 0xD00DFEEDU || size < 0x40U || size > r->max_len) {
            snprintf(magic, magic_cap, "no-fdt(%08x,%u)", (unsigned)lxd_be32(h), (unsigned)size);
            return 0;
        }
        snprintf(magic, magic_cap, "fdt");
        return size;
    }
    if (r->kind == LXD_SQFS) {
        uint64_t used = lxd_le64(h + 0x28);
        if (memcmp(h, "hsqs", 4) != 0 || used < 0x60U || used > r->max_len) {
            snprintf(magic, magic_cap, "no-squashfs(%02x%02x%02x%02x,%llu)",
                     h[0], h[1], h[2], h[3], (unsigned long long)used);
            return 0;
        }
        snprintf(magic, magic_cap, "squashfs:%llu", (unsigned long long)used);
        return (uint32_t)((used + 0xFFFULL) & ~0xFFFULL); /* squashfs pads to 4 KiB */
    }
    /* Fixed span: zboot at +0, Image.gz at +0x80000. Dumped either way; the manifest says
     * whether the gzip header was still there. */
    const uint8_t *gz = lxd_pages_normal(r->va + 0x80000ULL, 4U) ? lxd_src(r->va + 0x80000ULL) : NULL;
    snprintf(magic, magic_cap, "%s", (gz && gz[0] == 0x1FU && gz[1] == 0x8BU) ? "gzip@0x80000" : "no-gzip@0x80000");
    return r->max_len;
}

int kern_inst_linux_dump(lantern_linux_dump_result_t *out, lantern_progress_cb_t cb, void *ctx)
{
    lantern_linux_dump_result_t res;
    memset(&res, 0, sizeof(res));
    res.regions_total = (uint32_t)LXD_REGION_COUNT;
    /* 4 MiB chunks on the camera; smaller when the pool is smaller (host tests). */
    uint32_t chunk = (g_frame_pool_cap >= LXD_CHUNK) ? LXD_CHUNK : (uint32_t)(g_frame_pool_cap & ~0xFFFFUL);
    if (!g_frame_pool || chunk < 0x10000U || !g_export_buf || g_export_cap < 4096U) {
        snprintf(res.detail, sizeof(res.detail), "LINUX DUMP ERR: no buffers");
        if (out) *out = res;
        return -1;
    }
    lantern_job_t *job = alloc_job(LANTERN_JOB_KIND_LINUX_DUMP, false);

    /* Sizes first, so progress covers the whole job. */
    uint32_t lens[LXD_REGION_COUNT];
    char     magic[LXD_REGION_COUNT][40];
    uint64_t all_bytes = 0;
    for (uint32_t i = 0; i < LXD_REGION_COUNT; i++) {
        lens[i] = lxd_region_len(&k_lxd_regions[i], magic[i], sizeof(magic[i]));
        all_bytes += lens[i];
    }

    size_t pos = 0, cap = g_export_cap;
    pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
        "# Lightbulb: Linux images kept in RAM (USB-SSD research S0-1)\n"
        "SCHEMA=lxdump-v1\n"
        "FW_ID=%s\n"
        "# REGION NAME FILE VA PA BYTES HEADER CRC32 STATUS\n",
        LANTERN_FW_ID_STR);

    uint64_t t0 = lantern_cntvct();
    uint64_t done_all = 0;
    int first_err = 0;
    for (uint32_t i = 0; i < LXD_REGION_COUNT; i++) {
        const lxd_region_t *r = &k_lxd_regions[i];
        const char *status = "OK";
        uint32_t crc = 0, wrote_tot = 0;
        int rc = 0;
        bool changed = false;
        char used_path[64];
        used_path[0] = '\0';

        if (lens[i] == 0U) {
            status = "SKIPPED";
            rc = -2;
        } else {
            int fd = kern_broker_file_open(r->path, LANTERN_FMODE_WRITE, used_path, sizeof(used_path));
            if (fd < 1) {
                status = "OPEN_FAILED";
                rc = fd ? fd : -1;
            } else {
                for (uint32_t off = 0; off < lens[i]; off += chunk) {
                    uint32_t n = lens[i] - off;
                    if (n > chunk) n = chunk;
                    uint64_t va = r->va + off;
                    if (!lxd_pages_normal(va, n)) { status = "UNMAPPED"; rc = -14; break; }
                    const uint8_t *src = lxd_src(va);
                    memcpy(g_frame_pool, src, n);
                    crc = lxd_crc32_update(crc, g_frame_pool, n);
                    size_t wrote = 0;
                    rc = kern_broker_file_write_fd_chunk(fd, g_frame_pool, n, chunk, &wrote);
                    if (rc == 0 && wrote != n) rc = -6;
                    if (rc != 0) { status = "WRITE_FAILED"; break; }
                    wrote_tot += (uint32_t)wrote;
                    if (memcmp(src, g_frame_pool, n) != 0) changed = true;
                    done_all += n;
                    if (cb) cb((size_t)done_all, (size_t)all_bytes, ctx);
#ifndef LANTERN_HOST_TEST
                    kern_disp_anti_clear_tick();
#endif
                }
                int crc_rc = kern_broker_file_close(fd);
                if (rc == 0 && crc_rc != 0) { rc = crc_rc; status = "CLOSE_FAILED"; }
            }
        }
        if (rc == 0 && changed) {
            status = "CHANGED_WHILE_COPYING";
            res.regions_changed++;
        } else if (rc == 0) {
            res.regions_ok++;
        }
        if (rc != 0 && rc != -2 && first_err == 0) first_err = rc;
        res.total_bytes += wrote_tot;
        if (pos + 200U < cap) {
            pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
                "REGION %s %s 0x%llx 0x%llx %u %s 0x%08x %s\n",
                r->name, used_path[0] ? used_path : r->path,
                (unsigned long long)r->va, (unsigned long long)(r->va + LXD_VA_TO_PA),
                (unsigned)wrote_tot, magic[i], (unsigned)crc, status);
        }
        lantern_log_printf("INST: linux_dump %s %u B %s rc=%d\n", r->name, (unsigned)wrote_tot, status, rc);
    }
    uint64_t t1 = lantern_cntvct();
    res.total_ms = (uint32_t)(((t1 > t0) ? (t1 - t0) : 1ULL) / S5II_TICKS_PER_MS);
    if (pos + 96U < cap) {
        pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
            "TOTAL_BYTES=%u\nTOTAL_MS=%u\nREGIONS_OK=%u/%u\n# END_LXDUMP\n",
            (unsigned)res.total_bytes, (unsigned)res.total_ms,
            (unsigned)res.regions_ok, (unsigned)res.regions_total);
    }

    char rep_path[64];
    rep_path[0] = '\0';
    int wrc = kern_broker_file_write("\\DATA\\LXDUMP.TXT", g_export_buf, pos, rep_path, sizeof(rep_path));
    strncpy(res.out_path, rep_path[0] ? rep_path : "\\DATA\\LXDUMP.TXT", sizeof(res.out_path) - 1);
    int result = wrc ? wrc : first_err;
    if (wrc != 0) {
        snprintf(res.detail, sizeof(res.detail), "LINUX DUMP ERR: manifest rc=%d", wrc);
    } else if (res.regions_ok == res.regions_total) {
        snprintf(res.detail, sizeof(res.detail), "LINUX DUMP OK %u/%u %uMB %ums",
                 (unsigned)res.regions_ok, (unsigned)res.regions_total,
                 (unsigned)(res.total_bytes >> 20), (unsigned)res.total_ms);
    } else {
        snprintf(res.detail, sizeof(res.detail), "LINUX DUMP FAIL %u/%u ok, %u changed: LXDUMP.TXT",
                 (unsigned)res.regions_ok, (unsigned)res.regions_total, (unsigned)res.regions_changed);
        if (result == 0) result = -5;
    }

    if (job) {
        job->state         = (result == 0) ? (uint8_t)LANTERN_JOB_DONE : (uint8_t)LANTERN_JOB_FAILED;
        job->finished_ms   = kern_time_ms();
        job->result_code   = result;
        job->export_state  = (wrc == 0) ? (uint8_t)LANTERN_EXPORT_DONE : (uint8_t)LANTERN_EXPORT_FAILED;
        job->result_vocab  = (result == 0) ? (uint8_t)LANTERN_RES_OK : (uint8_t)LANTERN_RES_PIPELINE_ERROR;
        job->bytes_written = res.total_bytes;
        strncpy(job->detail, res.detail, sizeof(job->detail) - 1);
    }
    lantern_log_printf("INST: linux_dump %s\n", res.detail);
    if (out) *out = res;
    return result;
}

/* ============================================================================
 * Memory snapshot (ISO probe): the RTOS memory the camera keeps its settings in, copied to
 * \DATA\MEMSNnn.BIN with a manifest \DATA\MEMSNnn.TXT. Taken at several ISOs (changed on the
 * camera in between), tools/memsnap_diff.py finds the words that follow the ISO.
 * Read-only: every 4 KiB page is checked with AT S1E1R first; a page that is not normal
 * memory is written as zeros and counted.
 * ============================================================================ */
#define MSNAP_CHUNK (4U * 1048576U)

/* docs/S5II_MEMORY_MAP.md, RTOS rows. */
static const lantern_memsnap_region_t k_msnap_regions[] = {
    { "eeprom",  0x10F810000ULL, 0x00080000U },  /* ow / ow_b / adj / fix setting mirrors */
    { "program", 0x10F926000ULL, 0x04D28280U },  /* RTOS image with .data (pq_drv contexts) */
    { "bss",     0x11464E280ULL, 0x036E6570U },
    { "heap",    0x117D34800ULL, 0x0425BD00U },
    { "app",     0x11CA39000ULL, 0x03297000U },  /* app code and driver state (IMX410 mode_ptr) */
};
static const lantern_memsnap_region_t *g_msnap_regions  = k_msnap_regions;
static size_t                          g_msnap_nregions = sizeof(k_msnap_regions) / sizeof(k_msnap_regions[0]);

#ifdef LANTERN_HOST_TEST
static const uint8_t *g_msnap_img     = NULL;
static uint64_t       g_msnap_img_va  = 0;
static size_t         g_msnap_img_len = 0;
static uint64_t       g_msnap_hole_va = 0;

void kern_inst_memsnap_set_test(const lantern_memsnap_region_t *regions, size_t count,
                                const uint8_t *img, uint64_t img_va, size_t img_len, uint64_t hole_page_va)
{
    g_msnap_regions  = regions ? regions : k_msnap_regions;
    g_msnap_nregions = regions ? count : sizeof(k_msnap_regions) / sizeof(k_msnap_regions[0]);
    g_msnap_img      = img;
    g_msnap_img_va   = img_va;
    g_msnap_img_len  = img_len;
    g_msnap_hole_va  = hole_page_va;
}
#endif

/* The 4 KiB page at page_va to read through, or NULL when it is not normal memory. */
static const uint8_t *msnap_page(uint64_t page_va)
{
#ifdef LANTERN_HOST_TEST
    if (page_va == g_msnap_hole_va || !g_msnap_img || page_va < g_msnap_img_va ||
        page_va - g_msnap_img_va + 0x1000U > g_msnap_img_len)
        return NULL;
    return g_msnap_img + (page_va - g_msnap_img_va);
#else
    uint64_t par;
    __asm__ volatile("at s1e1r, %1\n\tisb\n\tmrs %0, par_el1" : "=r"(par) : "r"(page_va) : "memory");
    if (par & 1ULL) return NULL;                       /* translation fault */
    if (((par >> 56) & 0xF0ULL) == 0ULL) return NULL;   /* device memory */
    return (const uint8_t *)(uintptr_t)page_va;
#endif
}

/* The ISO the camera is set to, from the RTOS exposure state (FW 3.7; found with memory
 * snapshots at ISO 640 / 800 / 1000 / 4000 / 640 on 2026-12-08, tools/memsnap_diff.py):
 * the ISO twice at 0x1_15CA_5EAC / 5EB0, once more at 0x1_15CA_B704, and at 0x1_15CA_5EC0 its
 * 1/6-stop index from ISO 40 (= 2 x the s5r2 model id). Returns 0 unless all four agree on a
 * 1/3-stop ISO (Auto ISO in between steps, another firmware or a moved structure: not trusted). */
#define CAM_ISO_VA_A   0x115CA5EACULL
#define CAM_ISO_VA_B   0x115CA5EB0ULL
#define CAM_ISO_VA_C   0x115CAB704ULL
#define CAM_ISO_VA_IDX 0x115CA5EC0ULL

static bool cam_read_u32(uint64_t va, uint32_t *out)
{
    const uint8_t *page = msnap_page(va & ~0xFFFULL);
    if (!page) return false;
    const volatile uint32_t *p = (const volatile uint32_t *)(const void *)(page + (va & 0xFFFULL));
    *out = *p;
    return true;
}

uint32_t kern_inst_camera_iso(void)
{
    uint32_t a = 0, b = 0, c = 0, idx = 0;
    if (!cam_read_u32(CAM_ISO_VA_A, &a) || !cam_read_u32(CAM_ISO_VA_B, &b) ||
        !cam_read_u32(CAM_ISO_VA_C, &c) || !cam_read_u32(CAM_ISO_VA_IDX, &idx))
        return 0U;
    if (a != b || a != c) return 0U;
    uint8_t m = s5r2_iso_model_of(a);
    if (m == 0U || s5r2_iso_of_model(m) != a || idx != 2U * m) return 0U;
    return a;
}

int kern_inst_memsnap(uint32_t iso_label, lantern_memsnap_result_t *out, lantern_progress_cb_t cb, void *ctx)
{
    lantern_memsnap_result_t res;
    memset(&res, 0, sizeof(res));
    uint32_t chunk = (g_frame_pool_cap >= MSNAP_CHUNK) ? MSNAP_CHUNK : (uint32_t)(g_frame_pool_cap & ~0xFFFUL);
    if (!g_frame_pool || chunk < 0x10000U || !g_export_buf || g_export_cap < 4096U) {
        snprintf(res.detail, sizeof(res.detail), "MEM SNAP ERR: no buffers");
        if (out) *out = res;
        return -1;
    }

    /* First free MEMSNnn. */
    uint32_t idx = 100U;
    char bin_path[32], txt_path[32];
    for (uint32_t n = 0; n < 100U; n++) {
        snprintf(txt_path, sizeof(txt_path), "\\DATA\\MEMSN%02u.TXT", (unsigned)n);
        bool exists = false;
        if (kern_broker_file_has_size(txt_path, 1ULL, &exists) == 0 && !exists) { idx = n; break; }
    }
    if (idx >= 100U) {
        snprintf(res.detail, sizeof(res.detail), "MEM SNAP ERR: MEMSN00..99 all used");
        if (out) *out = res;
        return -17;
    }
    snprintf(bin_path, sizeof(bin_path), "\\DATA\\MEMSN%02u.BIN", (unsigned)idx);
    snprintf(txt_path, sizeof(txt_path), "\\DATA\\MEMSN%02u.TXT", (unsigned)idx);
    res.index     = idx;
    res.iso_label = iso_label;

    lantern_job_t *job = alloc_job(LANTERN_JOB_KIND_MEMSNAP, true);
    uint64_t all_bytes = 0;
    for (size_t i = 0; i < g_msnap_nregions; i++) all_bytes += g_msnap_regions[i].len;

    size_t pos = 0, cap = g_export_cap;
    pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
        "# Lightbulb memory snapshot (ISO probe): RTOS memory as it was at this ISO\n"
        "SCHEMA=memsnap-v1\n"
        "FW_ID=%s\n"
        "INDEX=%u\n"
        "ISO=%u\n"
        "UPTIME_MS=%u\n"
        "FILE=MEMSN%02u.BIN\n"
        "# REGION NAME VA FILE_OFFSET BYTES ZERO_PAGES\n",
        LANTERN_FW_ID_STR, (unsigned)idx, (unsigned)iso_label, (unsigned)kern_time_ms(), (unsigned)idx);

    uint64_t t0 = lantern_cntvct();
    int rc = 0;
    char used_path[64];
    used_path[0] = '\0';
    int fd = kern_broker_file_open(bin_path, LANTERN_FMODE_WRITE, used_path, sizeof(used_path));
    if (fd < 1) rc = fd ? fd : -1;
    uint64_t file_off = 0, done_all = 0;
    for (size_t ri = 0; rc == 0 && ri < g_msnap_nregions; ri++) {
        const lantern_memsnap_region_t *r = &g_msnap_regions[ri];
        uint32_t zero_pages = 0;
        for (uint32_t off = 0; rc == 0 && off < r->len; off += chunk) {
            uint32_t n = r->len - off;
            if (n > chunk) n = chunk;
            /* Page by page into the bounce buffer: a region may start or end inside a page. */
            uint64_t va = r->va + off, end = va + n;
            while (va < end) {
                uint64_t page = va & ~0xFFFULL;
                uint64_t stop = page + 0x1000ULL;
                if (stop > end) stop = end;
                const uint8_t *src = msnap_page(page);
                uint8_t *dst = g_frame_pool + (va - (r->va + off));
                if (src) {
                    memcpy(dst, src + (va - page), (size_t)(stop - va));
                } else {
                    memset(dst, 0, (size_t)(stop - va));
                    zero_pages++;
                }
                va = stop;
            }
            size_t wrote = 0;
            rc = kern_broker_file_write_fd_chunk(fd, g_frame_pool, n, chunk, &wrote);
            if (rc == 0 && wrote != n) rc = -6;
            done_all += n;
            if (cb) cb((size_t)done_all, (size_t)all_bytes, ctx);
#ifndef LANTERN_HOST_TEST
            kern_disp_anti_clear_tick();
#endif
        }
        if (pos + 160U < cap)
            pos += (size_t)snprintf(g_export_buf + pos, cap - pos, "REGION %s 0x%llx %llu %u %u\n",
                                    r->name, (unsigned long long)r->va, (unsigned long long)file_off,
                                    (unsigned)r->len, (unsigned)zero_pages);
        file_off += r->len;
        res.zero_pages += zero_pages;
    }
    if (fd >= 1) {
        int crc = kern_broker_file_close(fd);
        if (rc == 0 && crc != 0) rc = crc;
    }
    res.total_bytes = (uint32_t)((rc == 0) ? file_off : done_all);
    uint64_t t1 = lantern_cntvct();
    res.total_ms = (uint32_t)(((t1 > t0) ? (t1 - t0) : 1ULL) / S5II_TICKS_PER_MS);
    if (pos + 96U < cap)
        pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
                                "TOTAL_BYTES=%u\nZERO_PAGES=%u\nTOTAL_MS=%u\nSTATUS=%s\n# END_MEMSNAP\n",
                                (unsigned)res.total_bytes, (unsigned)res.zero_pages, (unsigned)res.total_ms,
                                rc == 0 ? "OK" : "FAILED");
    /* The manifest last: a MEMSNnn.TXT means its .BIN is complete (or says it failed). */
    char rep_path[64];
    rep_path[0] = '\0';
    int wrc = kern_broker_file_write(txt_path, g_export_buf, pos, rep_path, sizeof(rep_path));
    strncpy(res.out_path, used_path[0] ? used_path : bin_path, sizeof(res.out_path) - 1);
    int result = rc ? rc : wrc;
    if (result == 0)
        snprintf(res.detail, sizeof(res.detail), "MEM SNAP OK MEMSN%02u ISO %u %uMB %ums",
                 (unsigned)idx, (unsigned)iso_label, (unsigned)(res.total_bytes >> 20), (unsigned)res.total_ms);
    else
        snprintf(res.detail, sizeof(res.detail), "MEM SNAP FAIL MEMSN%02u rc=%d", (unsigned)idx, result);

    if (job) {
        job->state         = (result == 0) ? (uint8_t)LANTERN_JOB_DONE : (uint8_t)LANTERN_JOB_FAILED;
        job->finished_ms   = kern_time_ms();
        job->result_code   = result;
        job->export_state  = (wrc == 0) ? (uint8_t)LANTERN_EXPORT_DONE : (uint8_t)LANTERN_EXPORT_FAILED;
        job->result_vocab  = (result == 0) ? (uint8_t)LANTERN_RES_OK : (uint8_t)LANTERN_RES_PIPELINE_ERROR;
        job->bytes_written = res.total_bytes;
        strncpy(job->detail, res.detail, sizeof(job->detail) - 1);
    }
    lantern_log_printf("INST: memsnap %s zero_pages=%u\n", res.detail, (unsigned)res.zero_pages);
    if (out) *out = res;
    return result;
}

/* ============================================================================
 * Direct Internal Bayer RAW — Gate G2 Safe 1-Frame Parallel Bayer Tap
 *
 * Tests idle SRO0_P2M0/1 + SRO0_PWCH0/1 first (then idle SEN_P2M0/1 + PWCH0/1)
 * WITHOUT touching live B2B0/SRO0_TOP/SENTOP! Restores every modified register
 * immediately after 1 frame or 180 ms timeout. Saves \DATA\RAWTEST.TXT and, if
 * non-sentinel sensor pixels arrived, \DATA\RAWTEST.BIN!
 * ============================================================================ */
typedef struct {
    uint32_t p2m_ctl, p2m_ofs, p2m_v, p2m_h, p2m_vw, p2m_hw;
    uint32_t pw_pws, pw_ax, pw_ctl, pw_sc, pw_ab, pw_sa0_l, pw_sa0_h, pw_lsize, pw_dw;
} raw_tap_saved_ch_t;

typedef struct {
    uint32_t intflg0, intflg1;
    uint32_t bresp0, bresp1;
    uint32_t elapsed_ms;
    uint32_t non_sentinel;
    uint8_t  skipped_busy;
} raw_tap_attempt_t;

static void save_p2m_pwch_ch(uintptr_t p2m, uintptr_t pwch, raw_tap_saved_ch_t *s)
{
    s->p2m_ctl  = lantern_mmio_read32(p2m  + 0x08UL);
    s->p2m_ofs  = lantern_mmio_read32(p2m  + 0x0CUL);
    s->p2m_v    = lantern_mmio_read32(p2m  + 0x50UL);
    s->p2m_h    = lantern_mmio_read32(p2m  + 0x54UL);
    s->p2m_vw   = lantern_mmio_read32(p2m  + 0x58UL);
    s->p2m_hw   = lantern_mmio_read32(p2m  + 0x5CUL);
    s->pw_pws   = lantern_mmio_read32(pwch + 0x08UL);
    s->pw_ax    = lantern_mmio_read32(pwch + 0x0CUL);
    s->pw_ctl   = lantern_mmio_read32(pwch + 0x10UL);
    s->pw_sc    = lantern_mmio_read32(pwch + 0x14UL);
    s->pw_ab    = lantern_mmio_read32(pwch + 0x18UL);
    s->pw_sa0_l = lantern_mmio_read32(pwch + 0x40UL);
    s->pw_sa0_h = lantern_mmio_read32(pwch + 0x44UL);
    s->pw_lsize = lantern_mmio_read32(pwch + 0x80UL);
    s->pw_dw    = lantern_mmio_read32(pwch + 0x84UL);
}

static void restore_p2m_pwch_ch(uintptr_t p2m, uintptr_t pwch, const raw_tap_saved_ch_t *s)
{
    lantern_mmio_write32(p2m  + 0x00UL, 2U); /* stop */
    lantern_mmio_write32(pwch + 0x00UL, 2U); /* stop */
    lantern_mmio_write32(p2m  + 0x04UL, 0U); /* PAEN=0 */
    lantern_mmio_write32(pwch + 0x04UL, 0U); /* PAEN=0 */
    lantern_mmio_write32(p2m  + 0x08UL, s->p2m_ctl);
    lantern_mmio_write32(p2m  + 0x0CUL, s->p2m_ofs);
    lantern_mmio_write32(p2m  + 0x50UL, s->p2m_v);
    lantern_mmio_write32(p2m  + 0x54UL, s->p2m_h);
    lantern_mmio_write32(p2m  + 0x58UL, s->p2m_vw);
    lantern_mmio_write32(p2m  + 0x5CUL, s->p2m_hw);
    lantern_mmio_write32(pwch + 0x08UL, s->pw_pws);
    lantern_mmio_write32(pwch + 0x0CUL, s->pw_ax);
    lantern_mmio_write32(pwch + 0x10UL, s->pw_ctl);
    lantern_mmio_write32(pwch + 0x14UL, s->pw_sc);
    lantern_mmio_write32(pwch + 0x18UL, s->pw_ab);
    lantern_mmio_write32(pwch + 0x40UL, s->pw_sa0_l);
    lantern_mmio_write32(pwch + 0x44UL, s->pw_sa0_h);
    lantern_mmio_write32(pwch + 0x80UL, s->pw_lsize);
    lantern_mmio_write32(pwch + 0x84UL, s->pw_dw);
    lantern_mmio_write32(pwch + 0x20UL, 0x111U); /* W1C intflg */
}

static void run_parallel_tap_pair(uintptr_t p2m0, uintptr_t pwch0,
                                  uint32_t p2m_ctl, uint32_t p2m_ofs,
                                  uint32_t vstart, uint32_t hstart,
                                  uint32_t h_half, uint32_t w_px,
                                  uint32_t pw_ax, uint32_t pw_ctl,
                                  uint32_t lsize, uint32_t pw_dw,
                                  size_t frame_bytes, raw_tap_attempt_t *att)
{
    memset(att, 0, sizeof(*att));
    uintptr_t p2m1  = p2m0  + 0x100UL;
    uintptr_t pwch1 = pwch0 + 0x100UL;

    /* Fail closed if channel is already active! */
    if ((lantern_mmio_read32(pwch0 + 0x00UL) & 1U) != 0U ||
        lantern_mmio_read32(pwch0 + 0x04UL) != 0U ||
        (lantern_mmio_read32(pwch1 + 0x00UL) & 1U) != 0U ||
        lantern_mmio_read32(pwch1 + 0x04UL) != 0U) {
        att->skipped_busy = 1U;
        return;
    }

    /* Prefill frame pool with 0xA5 sentinel and flush/invalidate D-cache */
    memset(g_frame_pool, 0xA5, frame_bytes);
#ifndef LANTERN_HOST_TEST
    lantern_dc_cvac_range((uintptr_t)g_frame_pool, frame_bytes);
    lantern_dc_ivac_range((uintptr_t)g_frame_pool, frame_bytes);
    uint64_t pa0 = (uint64_t)(uintptr_t)g_frame_pool + LANTERN_UNCACHED_DELTA;
#else
    uint64_t pa0 = 0x4C8D60000ULL;
#endif
    uint64_t pa1 = pa0 + (uint64_t)(lsize / 2U);

    raw_tap_saved_ch_t sv0, sv1;
    save_p2m_pwch_ch(p2m0, pwch0, &sv0);
    save_p2m_pwch_ch(p2m1, pwch1, &sv1);

    /* Configure P2M0/1 + PWCH0/1 in linear single-bank mode into FRAME_POOL PA */
    uintptr_t p2ms[2]  = { p2m0,  p2m1  };
    uintptr_t pwchs[2] = { pwch0, pwch1 };
    uint64_t  pas[2]   = { pa0,   pa1   };
    for (int i = 0; i < 2; i++) {
        lantern_mmio_write32(p2ms[i]  + 0x08UL, p2m_ctl);
        lantern_mmio_write32(p2ms[i]  + 0x0CUL, p2m_ofs);
        lantern_mmio_write32(p2ms[i]  + 0x50UL, vstart);
        lantern_mmio_write32(p2ms[i]  + 0x54UL, hstart);
        lantern_mmio_write32(p2ms[i]  + 0x58UL, h_half);
        lantern_mmio_write32(p2ms[i]  + 0x5CUL, w_px);

        lantern_mmio_write32(pwchs[i] + 0x08UL, 0U);      /* PWS = 0 */
        lantern_mmio_write32(pwchs[i] + 0x0CUL, pw_ax);
        lantern_mmio_write32(pwchs[i] + 0x10UL, pw_ctl);
        lantern_mmio_write32(pwchs[i] + 0x14UL, 0U);      /* SCCTL = 0 (linear!) */
        lantern_mmio_write32(pwchs[i] + 0x18UL, 0U);      /* ABCTL = 0 (single bank!) */
        lantern_mmio_write32(pwchs[i] + 0x40UL, (uint32_t)(pas[i] & 0xFFFFFFFFULL));
        lantern_mmio_write32(pwchs[i] + 0x44UL, (uint32_t)(pas[i] >> 32));
        lantern_mmio_write32(pwchs[i] + 0x80UL, lsize);
        lantern_mmio_write32(pwchs[i] + 0x84UL, pw_dw);
        lantern_mmio_write32(pwchs[i] + 0x20UL, 0x111U);  /* Clear PWF/PWEF/PWXF */
    }

    /* Exact Panasonic start sequence: PAEN=1 then TRG=1 (PWCH then P2M) */
    lantern_mmio_write32(pwch0 + 0x04UL, 1U);
    lantern_mmio_write32(p2m0  + 0x04UL, 1U);
    lantern_mmio_write32(pwch1 + 0x04UL, 1U);
    lantern_mmio_write32(p2m1  + 0x04UL, 1U);

    uint64_t t0 = lantern_cntvct();
    lantern_mmio_write32(pwch0 + 0x00UL, 1U);
    lantern_mmio_write32(p2m0  + 0x00UL, 1U);
    lantern_mmio_write32(pwch1 + 0x00UL, 1U);
    lantern_mmio_write32(p2m1  + 0x00UL, 1U);

    uint64_t deadline = t0 + 180ULL * S5II_TICKS_PER_MS;
    uint32_t f0 = 0, f1 = 0;
#ifndef LANTERN_HOST_TEST
    while (lantern_cntvct() < deadline) {
        f0 = lantern_mmio_read32(pwch0 + 0x20UL);
        f1 = lantern_mmio_read32(pwch1 + 0x20UL);
        if (((f0 | f1) & 0x111U) != 0U) break;
        kern_sleep_ms(2);
    }
#else
    (void)deadline;
    f0 = lantern_mmio_read32(pwch0 + 0x20UL);
    f1 = lantern_mmio_read32(pwch1 + 0x20UL);
    if ((f0 & 1U) != 0U) {
        /* Host test simulation: write deterministic non-0xA5 Bayer pattern */
        for (size_t i = 0; i < frame_bytes; i++) {
            g_frame_pool[i] = (uint8_t)((i * 29U + 0x11U) & 0xFFU);
        }
    }
#endif
    uint64_t t1 = lantern_cntvct();
    att->intflg0    = f0;
    att->intflg1    = f1;
    att->bresp0     = lantern_mmio_read32(pwch0 + 0x24UL);
    att->bresp1     = lantern_mmio_read32(pwch1 + 0x24UL);
    att->elapsed_ms = (uint32_t)((t1 > t0 ? (t1 - t0) : 0ULL) / S5II_TICKS_PER_MS);

    /* Stop & restore all registers cleanly! */
    restore_p2m_pwch_ch(p2m0, pwch0, &sv0);
    restore_p2m_pwch_ch(p2m1, pwch1, &sv1);

#ifndef LANTERN_HOST_TEST
    lantern_dc_ivac_range((uintptr_t)g_frame_pool, frame_bytes);
#endif
    uint32_t non_sent = 0;
    for (size_t i = 0; i < frame_bytes; i++) {
        if (g_frame_pool[i] != 0xA5U) non_sent++;
    }
    att->non_sentinel = non_sent;
}

int kern_inst_raw_tap_1frame(lantern_raw_tap_result_t *out)
{
    if (!g_frame_pool || g_frame_pool_cap < 65536U || !g_export_buf || g_export_cap < 4096U)
        return -1;

    lantern_raw_tap_result_t res;
    memset(&res, 0, sizeof(res));
    lantern_job_t *job = alloc_job(LANTERN_JOB_KIND_RAW_TAP, true);

    /* Borrow live geometry & format from active B2B0_P2M0 / B2B0_PWCH0 (or proven 2K OG defaults) */
    uint32_t w_px    = lantern_mmio_read32(S5II_IMPRO_B2B0_P2M0_BASE + 0x5CUL) & 0xFFFFU;
    uint32_t h_half  = lantern_mmio_read32(S5II_IMPRO_B2B0_P2M0_BASE + 0x58UL) & 0xFFFFU;
    uint32_t vstart  = lantern_mmio_read32(S5II_IMPRO_B2B0_P2M0_BASE + 0x50UL) & 0xFFFFU;
    uint32_t hstart  = lantern_mmio_read32(S5II_IMPRO_B2B0_P2M0_BASE + 0x54UL) & 0xFFFFU;
    uint32_t p2m_ctl = lantern_mmio_read32(S5II_IMPRO_B2B0_P2M0_BASE + 0x08UL);
    uint32_t p2m_ofs = lantern_mmio_read32(S5II_IMPRO_B2B0_P2M0_BASE + 0x0CUL);
    uint32_t pw_ax   = lantern_mmio_read32(S5II_IMPRO_B2B0_PWCH0_BASE + 0x0CUL);
    uint32_t pw_ctl  = lantern_mmio_read32(S5II_IMPRO_B2B0_PWCH0_BASE + 0x10UL);
    uint32_t lsize   = lantern_mmio_read32(S5II_IMPRO_B2B0_PWCH0_BASE + 0x80UL);
    uint32_t pw_dw   = lantern_mmio_read32(S5II_IMPRO_B2B0_PWCH0_BASE + 0x84UL);

    if (w_px < 64U || h_half < 16U || lsize < 128U) {
        w_px    = 2008U;
        h_half  = 672U;
        vstart  = 16U;
        hstart  = 0U;
        p2m_ctl = 0x00000300U;
        p2m_ofs = 0x00000200U;
        pw_ax   = 0x00000203U;
        pw_ctl  = 0x00000101U;
        lsize   = 9216U;
        pw_dw   = 1U;
    }

    size_t frame_bytes = (size_t)lsize * (size_t)h_half;
    if (frame_bytes > g_frame_pool_cap) {
        h_half      = (uint32_t)(g_frame_pool_cap / (size_t)lsize);
        frame_bytes = (size_t)lsize * (size_t)h_half;
    }

    res.width_px     = w_px;
    res.height_lines = h_half * 2U;
    res.stride_bytes = lsize / 2U; /* per-row stride (even+odd interleaved) */
    res.frame_bytes  = (uint32_t)frame_bytes;

    raw_tap_attempt_t att_sro, att_sen;
    memset(&att_sro, 0, sizeof(att_sro));
    memset(&att_sen, 0, sizeof(att_sen));

    /* Attempt A: idle SRO0_P2M0/1 + SRO0_PWCH0/1 */
    run_parallel_tap_pair(S5II_IMPRO_SRO0_P2M0_BASE, S5II_IMPRO_SRO0_PWCH0_BASE,
                          p2m_ctl, p2m_ofs, vstart, hstart, h_half, w_px,
                          pw_ax, pw_ctl, lsize, pw_dw, frame_bytes, &att_sro);
    res.sro_intflg = att_sro.intflg0 | (att_sro.intflg1 << 16);

    if (att_sro.non_sentinel > 0U) {
        res.captured           = 1U;
        res.source             = 1U; /* SRO0 */
        res.non_sentinel_bytes = att_sro.non_sentinel;
        res.elapsed_ms         = att_sro.elapsed_ms;
    } else {
        /* Attempt B: idle SEN_P2M0/1 + SEN_PWCH0/1 */
        run_parallel_tap_pair(S5II_IMPRO_P2M0_BASE, S5II_IMPRO_PWCH0_BASE,
                              p2m_ctl, p2m_ofs, vstart, hstart, h_half, w_px,
                              pw_ax, pw_ctl, lsize, pw_dw, frame_bytes, &att_sen);
        res.sen_intflg = att_sen.intflg0 | (att_sen.intflg1 << 16);
        if (att_sen.non_sentinel > 0U) {
            res.captured           = 1U;
            res.source             = 2U; /* SEN */
            res.non_sentinel_bytes = att_sen.non_sentinel;
            res.elapsed_ms         = att_sen.elapsed_ms;
        } else {
            res.elapsed_ms = att_sro.elapsed_ms + att_sen.elapsed_ms;
        }
    }

    if (res.captured) {
        res.crc32 = simple_crc32(g_frame_pool, frame_bytes);
        char bin_path[64];
        bin_path[0] = '\0';
        int fd = kern_broker_file_open("\\DATA\\RAWTEST.BIN", LANTERN_FMODE_WRITE, bin_path, sizeof(bin_path));
        if (fd >= 1) {
            size_t wrote = 0;
            (void)kern_broker_file_write_fd_chunk(fd, g_frame_pool, frame_bytes, 1048576U, &wrote);
            (void)kern_broker_file_close(fd);
            strncpy(res.out_path, bin_path[0] ? bin_path : "\\DATA\\RAWTEST.BIN", sizeof(res.out_path) - 1);
        }
    }

    size_t pos = 0, cap = g_export_cap;
    const char *src_name = (res.source == 1U) ? "SRO0" : ((res.source == 2U) ? "SEN" : "NONE");
    pos += (size_t)snprintf(g_export_buf + pos, cap - pos,
        "# LUMIX LIGHTBULB OS — GATE G2 1-FRAME PARALLEL BAYER TAP\n"
        "SCHEMA=rawtap-v1\n"
        "FW_ID=%s\n"
        "CAPTURED=%u\n"
        "SOURCE=%s\n"
        "GEOM=%ux%u\n"
        "ROW_STRIDE=%u\n"
        "PAIR_LSIZE=%u\n"
        "FRAME_BYTES=%u\n"
        "NON_SENTINEL=%u\n"
        "CRC32=0x%08x\n"
        "SRO0 busy=%u iflg0=0x%x iflg1=0x%x bresp0=0x%x bresp1=0x%x ms=%u non_a5=%u\n"
        "SEN  busy=%u iflg0=0x%x iflg1=0x%x bresp0=0x%x bresp1=0x%x ms=%u non_a5=%u\n"
        "FIRST32=",
        LANTERN_FW_ID_STR, (unsigned)res.captured, src_name,
        (unsigned)res.width_px, (unsigned)res.height_lines,
        (unsigned)res.stride_bytes, (unsigned)lsize,
        (unsigned)res.frame_bytes, (unsigned)res.non_sentinel_bytes, (unsigned)res.crc32,
        (unsigned)att_sro.skipped_busy, (unsigned)att_sro.intflg0, (unsigned)att_sro.intflg1,
        (unsigned)att_sro.bresp0, (unsigned)att_sro.bresp1, (unsigned)att_sro.elapsed_ms, (unsigned)att_sro.non_sentinel,
        (unsigned)att_sen.skipped_busy, (unsigned)att_sen.intflg0, (unsigned)att_sen.intflg1,
        (unsigned)att_sen.bresp0, (unsigned)att_sen.bresp1, (unsigned)att_sen.elapsed_ms, (unsigned)att_sen.non_sentinel);
    for (size_t i = 0; i < 32U && i < frame_bytes && pos + 8U < cap; i++) {
        pos += (size_t)snprintf(g_export_buf + pos, cap - pos, "%02x", (unsigned)g_frame_pool[i]);
    }
    if (pos + 2U < cap) g_export_buf[pos++] = '\n';

    char txt_path[64];
    txt_path[0] = '\0';
    int wrc = kern_broker_file_write("\\DATA\\RAWTEST.TXT", g_export_buf, pos, txt_path, sizeof(txt_path));
    if (!res.out_path[0]) {
        strncpy(res.out_path, txt_path[0] ? txt_path : "\\DATA\\RAWTEST.TXT", sizeof(res.out_path) - 1);
    }
    if (res.captured) {
        snprintf(res.detail, sizeof(res.detail), "CAPTURED via %s %ux%u (%u B) -> RAWTEST.BIN",
                 src_name, (unsigned)res.width_px, (unsigned)res.height_lines,
                 (unsigned)res.non_sentinel_bytes);
    } else {
        snprintf(res.detail, sizeof(res.detail), "NO PIXELS (SRO iflg=0x%x SEN iflg=0x%x) -> RAWTEST.TXT",
                 (unsigned)res.sro_intflg, (unsigned)res.sen_intflg);
    }

    job->state         = (wrc == 0) ? (uint8_t)LANTERN_JOB_DONE : (uint8_t)LANTERN_JOB_FAILED;
    job->finished_ms   = kern_time_ms();
    job->result_code   = wrc;
    job->export_state  = (wrc == 0) ? (uint8_t)LANTERN_EXPORT_DONE : (uint8_t)LANTERN_EXPORT_FAILED;
    job->result_vocab  = res.captured ? (uint8_t)LANTERN_RES_OK : (uint8_t)LANTERN_RES_UNAVAILABLE;
    job->bytes_written = res.captured ? res.frame_bytes : (uint32_t)pos;
    strncpy(job->detail, res.detail, sizeof(job->detail) - 1);
    lantern_log_printf("INST: raw_tap %s\n", res.detail);
    if (out) *out = res;
    return wrc;
}
