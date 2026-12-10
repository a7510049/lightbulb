/*
 * Lumix Lightbulb OS — Display commit probe and the "own GR0" experiment
 * (kernel/kern_disp_own.c)
 *
 * Why: Lightbulb draws into the stock Port-2 GR0 buffers, which the firmware also writes (its
 * ~2 Hz clear, AF boxes). The repair code that fights those writes is what flickers. The
 * fundamental fix is a single writer: the firmware keeps its buffers, but the GR0 plane scans
 * out a private Lightbulb buffer the firmware does not know about.
 *
 * How: every GR plane address change goes through 0x11DA40A70 (set descriptor) or 0x11DA40BC0
 * (set address), and only four `bl` sites call them. Those sites are pointed at a 16-byte
 * cave stub that jumps here; the caller's return address says which function was meant.
 *   - Probe: count the calls per pipe and plane and keep the addresses (always on once hooked).
 *   - Own GR0 (opt in): while on, a GR0 commit of a stock Port-2 buffer is rewritten to the
 *     private buffer before the firmware sees it, so its shadow table, its re-commits and the
 *     address register all hold ours. Off puts the last address the firmware asked for back.
 * Everything is checked word by word before patching and put back on exit.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include "lantern_internal.h"

#define PA_DELTA     0x100000000ULL  /* GR0 register value = buffer VA - 4 GiB (Port-2 A..C) */
/* The firmware commits GR0 of pipe 0 through the uncached alias of the buffer, VA + 12 GiB
 * (0x4_23DFE000 for Port-2 C, seen ~60x/s at 0x11DA4E950 on the camera 2026-12-09); the
 * register takes the low 32 bits of either form. */
#define UC_DELTA     0x300000000ULL
#define PORT2_SPAN   ((uint64_t)S5II_PORT2_NUM_BUFS * S5II_PORT2_BUF_STRIDE)

static lantern_disp_probe_t g_pr;
static volatile uint32_t    g_own_on    = 0U;
static volatile int32_t     g_in_hook   = 0;
static uint64_t             g_fw_addr[4];        /* last GR0 address the firmware asked for */
static uint8_t              g_redirected_pipes = 0U;

/* Rewrites a stock Port-2 buffer address (VA or VA - 4 GiB form) to the private buffer in the
 * same form, keeping the offset inside the buffer. Anything else is left alone. */
bool kern_disp_own_map(uint64_t addr, uint64_t *out)
{
    const uint64_t va = S5II_PORT2_BASE_A, pa = S5II_PORT2_BASE_A - PA_DELTA, uc = S5II_PORT2_BASE_A + UC_DELTA;
    if (addr >= va && addr < va + PORT2_SPAN) {
        *out = LANTERN_DISP_OWN_BASE + (addr - va) % S5II_PORT2_BUF_STRIDE;
        return true;
    }
    if (addr >= uc && addr < uc + PORT2_SPAN) {   /* the same form back: uncached alias */
        *out = LANTERN_DISP_OWN_BASE + UC_DELTA + (addr - uc) % S5II_PORT2_BUF_STRIDE;
        return true;
    }
    if (addr >= pa && addr < pa + PORT2_SPAN) {
        *out = LANTERN_DISP_OWN_BASE - PA_DELTA + (addr - pa) % S5II_PORT2_BUF_STRIDE;
        return true;
    }
    return false;
}

bool kern_disp_own_effective(void) { return g_pr.own_effective != 0U; }
bool kern_disp_own_requested(void) { return g_own_on != 0U; }
uint8_t *kern_disp_own_buffer(void) { return (uint8_t *)LANTERN_DISP_OWN_BASE; }

#ifndef LANTERN_HOST_TEST

typedef uint64_t (*disp_set_fn)(uint64_t pipe, uint64_t plane, uint64_t arg);

static const struct {
    uintptr_t site;
    uint32_t  stock;
    uintptr_t fn;
    bool      desc;
} k_sites[4] = {
    { S5II_DISP_SITE_DESC_A_VA, S5II_DISP_SITE_DESC_A_STOCK, S5II_DISP_SET_DESC_VA, true  },
    { S5II_DISP_SITE_DESC_B_VA, S5II_DISP_SITE_DESC_B_STOCK, S5II_DISP_SET_DESC_VA, true  },
    { S5II_DISP_SITE_ADDR_A_VA, S5II_DISP_SITE_ADDR_A_STOCK, S5II_DISP_SET_ADDR_VA, false },
    { S5II_DISP_SITE_ADDR_B_VA, S5II_DISP_SITE_ADDR_B_STOCK, S5II_DISP_SET_ADDR_VA, false },
};

/* Runs in the firmware's display context: no logging, no locks, a small stack. */
__attribute__((noinline, used))
static uint64_t lantern_disp_hook(uint64_t pipe, uint64_t plane, uint64_t arg)
{
    uintptr_t ret = (uintptr_t)__builtin_return_address(0);
    int s = -1;
    for (int i = 0; i < 4; i++)
        if (k_sites[i].site + 4U == ret) { s = i; break; }
    if (s < 0)
        return 0;   /* cannot happen: only the four sites branch here */

    __atomic_fetch_add(&g_in_hook, 1, __ATOMIC_ACQ_REL);
    disp_set_fn fn = (disp_set_fn)k_sites[s].fn;
    bool desc = k_sites[s].desc;
    g_pr.site_hits[s]++;

    uint32_t p = (uint32_t)pipe, pl = (uint32_t)plane;
    uint64_t addr = 0;
    const uint32_t *dw = NULL;
    if (desc && arg >= 0x100000000ULL && arg < 0x200000000ULL && (arg & 7U) == 0U) {
        dw   = (const uint32_t *)(uintptr_t)arg;
        addr = *(const uint64_t *)(uintptr_t)arg;
    } else if (!desc) {
        addr = arg;
    }
    if (p < 4U && (pl == 4U || pl == 8U) && (dw || !desc)) {
        lantern_disp_plane_t *e = &g_pr.plane[p][pl == 4U ? 0 : 1];
        e->hits++;
        e->last_ms = kern_time_ms();
        e->addr    = addr;
        e->caller  = (uint32_t)k_sites[s].site;
        if (dw) { e->stride = dw[2]; e->w = dw[3]; e->h = dw[4]; }
        if (pl == 4U) g_pr.pipes_seen |= (uint8_t)(1U << p);
    }

    uint64_t rc;
    uint64_t own;
    if (g_own_on && p < 4U && pl == 4U && (dw || !desc) && kern_disp_own_map(addr, &own)) {
        g_fw_addr[p] = addr;
        g_redirected_pipes |= (uint8_t)(1U << p);
        g_pr.redirected++;
        if (desc) {
            uint64_t copy[5];
            memcpy(copy, (const void *)(uintptr_t)arg, sizeof(copy));
            copy[0] = own;
            rc = fn(pipe, plane, (uint64_t)(uintptr_t)copy);
        } else {
            rc = fn(pipe, plane, own);
        }
    } else {
        if (g_own_on && p < 4U && pl == 4U && addr != 0U) {
            uint64_t dummy;
            if (!kern_disp_own_map(addr, &dummy) &&
                addr != LANTERN_DISP_OWN_BASE && addr != LANTERN_DISP_OWN_BASE - PA_DELTA &&
                addr != LANTERN_DISP_OWN_BASE + UC_DELTA)
                g_pr.unmapped++;
        }
        if (p < 4U && pl == 4U && !g_own_on)
            g_fw_addr[p] = addr;
        rc = fn(pipe, plane, arg);
    }
    __atomic_fetch_sub(&g_in_hook, 1, __ATOMIC_ACQ_REL);
    return rc;
}

static int hook_install(void)
{
    if (g_pr.hooked) return 0;
    if (*(volatile uint32_t *)S5II_DISP_SET_DESC_VA != S5II_DISP_SET_DESC_W0 ||
        *(volatile uint32_t *)S5II_DISP_SET_ADDR_VA != S5II_DISP_SET_ADDR_W0)
        return -2;  /* not FW 3.7 as dumped */
    for (int i = 0; i < 4; i++)
        if (*(volatile uint32_t *)k_sites[i].site != k_sites[i].stock)
            return -3;
    volatile uint32_t *cave = (volatile uint32_t *)S5II_CAVE_TRAMP_DISP_VA;
    for (int i = 0; i < 4; i++)
        if (cave[i] != 0U)
            return -4;

    volatile uint64_t *cave64 = (volatile uint64_t *)(S5II_CAVE_TRAMP_DISP_VA + 8U);
    cave[0]   = 0x58000050U;   /* ldr x16, #8 */
    cave[1]   = 0xD61F0200U;   /* br  x16     */
    cave64[0] = (uint64_t)(uintptr_t)&lantern_disp_hook;
    lantern_flush_code_smp(S5II_CAVE_TRAMP_DISP_VA, 16);

    for (int i = 0; i < 4; i++) {
        int64_t delta = (int64_t)S5II_CAVE_TRAMP_DISP_VA - (int64_t)k_sites[i].site;
        *(volatile uint32_t *)k_sites[i].site = 0x94000000U | (((uint32_t)(delta >> 2)) & 0x03FFFFFFU);
        lantern_flush_code_smp(k_sites[i].site, 4);
    }
    g_pr.hooked = 1U;
    lantern_log_printf("DPROBE: display commit hooked (4 sites)\n");
    return 0;
}

static void hook_remove(void)
{
    if (!g_pr.hooked) return;
    for (int i = 0; i < 4; i++) {
        *(volatile uint32_t *)k_sites[i].site = k_sites[i].stock;
        lantern_flush_code_smp(k_sites[i].site, 4);
    }
    uint64_t deadline = lantern_cntvct() + 500UL * S5II_TICKS_PER_MS;
    while (g_in_hook > 0 && lantern_cntvct() < deadline) {}
    uint64_t end = lantern_cntvct() + 20UL * S5II_TICKS_PER_MS;   /* a call between load and add */
    while (lantern_cntvct() < end) {}
    volatile uint32_t *cave = (volatile uint32_t *)S5II_CAVE_TRAMP_DISP_VA;
    for (int i = 0; i < 4; i++)
        cave[i] = 0U;
    lantern_flush_code_smp(S5II_CAVE_TRAMP_DISP_VA, 16);
    g_pr.hooked = 0U;
    lantern_log_printf("DPROBE: display commit unhooked, call sites stock\n");
}

void kern_disp_own_refresh(void)
{
    uint32_t own_reg = (uint32_t)((LANTERN_DISP_OWN_BASE - PA_DELTA) & 0xFFFFFFFFU);
    uint8_t mask = (uint8_t)(g_pr.pipes_seen | 0x02U);
    bool eff = false;
    for (uint32_t p = 0; p < 4U; p++) {
        if (!(mask & (1U << p))) continue;   /* never touch the registers of an unused pipe */
        g_pr.gr0_reg[p] = lantern_mmio_read32(S5II_DISP_GR0_ADDR_REG(p));
        if ((g_pr.gr0_reg[p] & 0xFFFFF000U) == own_reg) eff = true;
    }
    g_pr.own_effective = eff ? 1U : 0U;
}

int kern_disp_own_probe(lantern_disp_probe_t *out)
{
    if (!g_pr.hooked && g_pr.hook_rc == 0)
        g_pr.hook_rc = hook_install();
    kern_disp_own_refresh();
    for (uint32_t p = 0; p < 4U; p++) {
        const uint8_t *sh = (const uint8_t *)(uintptr_t)(S5II_DISP_SHADOW_VA + p * 0x30U);
        const uint8_t *cm = (const uint8_t *)(uintptr_t)(S5II_DISP_COMMITTED_VA + p * 0x28U);
        g_pr.shadow_plane[p] = *(const volatile uint32_t *)sh;
        g_pr.shadow_addr[p]  = *(const volatile uint64_t *)(sh + 8);
        g_pr.committed[p][0] = *(const volatile uint64_t *)cm;
        g_pr.committed[p][1] = *(const volatile uint64_t *)(cm + 8);
    }
    g_pr.own_on    = g_own_on ? 1U : 0U;
    g_pr.uptime_ms = kern_time_ms();
    g_pr.own_addr  = LANTERN_DISP_OWN_BASE;
    if (out) *out = g_pr;
    return g_pr.hook_rc;
}

/* Switch every pipe that showed a Port-2 GR0 buffer now, instead of at its next own commit. */
static void force_pipes(bool own)
{
    disp_set_fn set_addr = (disp_set_fn)S5II_DISP_SET_ADDR_VA;
    for (uint32_t p = 0; p < 4U; p++) {
        if (!(g_pr.pipes_seen & (1U << p))) continue;
        uint64_t fw = g_fw_addr[p], target;
        if (fw == 0U) continue;
        if (own) {
            if (!kern_disp_own_map(fw, &target)) continue;
        } else {
            if (!(g_redirected_pipes & (1U << p))) continue;
            target = fw;
        }
        (void)set_addr(p, 4U, target);
        g_pr.forced++;
    }
}

int kern_disp_own_set(bool on)
{
    if (on == (g_own_on != 0U)) return 0;
    if (on) {
        if (!g_pr.hooked) {
            g_pr.hook_rc = hook_install();
            if (g_pr.hook_rc != 0) return g_pr.hook_rc;
        }
        kern_disp_own_prime();          /* private buffer = what Lightbulb shows now */
        g_redirected_pipes = 0U;
        __atomic_store_n(&g_own_on, 1U, __ATOMIC_RELEASE);
        force_pipes(true);
        lantern_log_printf("DPROBE: own GR0 ON (pipes seen 0x%x, buffer 0x%llx)\n",
                           (unsigned)g_pr.pipes_seen, (unsigned long long)LANTERN_DISP_OWN_BASE);
    } else {
        __atomic_store_n(&g_own_on, 0U, __ATOMIC_RELEASE);
        force_pipes(false);
        g_redirected_pipes = 0U;
        kern_disp_invalidate();         /* repaint the stock buffers on the next commit */
        lantern_log_printf("DPROBE: own GR0 OFF (redirected %u, forced %u)\n",
                           (unsigned)g_pr.redirected, (unsigned)g_pr.forced);
    }
    kern_disp_own_refresh();
    return 0;
}

void kern_disp_own_shutdown(void)
{
    (void)kern_disp_own_set(false);
    hook_remove();
}

void kern_disp_own_log(void)
{
    lantern_disp_probe_t s;
    (void)kern_disp_own_probe(&s);
    lantern_log_printf("DPROBE: rc=%d hooked=%u own=%u eff=%u sites=%u/%u/%u/%u redir=%u unmapped=%u forced=%u\n",
                       (int)s.hook_rc, s.hooked, s.own_on, s.own_effective,
                       (unsigned)s.site_hits[0], (unsigned)s.site_hits[1],
                       (unsigned)s.site_hits[2], (unsigned)s.site_hits[3],
                       (unsigned)s.redirected, (unsigned)s.unmapped, (unsigned)s.forced);
    for (uint32_t p = 0; p < 4U; p++) {
        for (uint32_t k = 0; k < 2U; k++) {
            const lantern_disp_plane_t *e = &s.plane[p][k];
            if (!e->hits) continue;
            lantern_log_printf("DPROBE: pipe%u %s hits=%u addr=0x%llx stride=%u %ux%u site=%08x age=%ums\n",
                               (unsigned)p, k ? "GR1" : "GR0", (unsigned)e->hits,
                               (unsigned long long)e->addr, (unsigned)e->stride,
                               (unsigned)e->w, (unsigned)e->h, (unsigned)e->caller,
                               (unsigned)(s.uptime_ms - e->last_ms));
        }
        lantern_log_printf("DPROBE: pipe%u reg=%08x shadow plane=%u addr=0x%llx committed=%016llx %016llx\n",
                           (unsigned)p, (unsigned)s.gr0_reg[p], (unsigned)s.shadow_plane[p],
                           (unsigned long long)s.shadow_addr[p],
                           (unsigned long long)s.committed[p][0], (unsigned long long)s.committed[p][1]);
    }
}

#else /* LANTERN_HOST_TEST: no firmware to hook; the own buffer and the mapping are simulated */

static uint8_t g_host_own[S5II_PORT2_PITCH * S5II_PORT2_WIN_H];

int kern_disp_own_probe(lantern_disp_probe_t *out)
{
    g_pr.hook_rc   = -1;
    g_pr.own_on    = g_own_on ? 1U : 0U;
    g_pr.uptime_ms = kern_time_ms();
    g_pr.own_addr  = LANTERN_DISP_OWN_BASE;
    if (out) *out = g_pr;
    return -1;
}

int kern_disp_own_set(bool on)
{
    if (on) return -1;   /* nothing to redirect on the host */
    g_own_on = 0U;
    return 0;
}

void kern_disp_own_shutdown(void) { g_own_on = 0U; }
void kern_disp_own_refresh(void) {}
void kern_disp_own_log(void) {}
uint8_t *kern_disp_own_host_buffer(void) { return g_host_own; }

#endif
