/*
 * Bare-metal AArch64 entry & low-level helpers for Lumix Lantern OS v0.1.
 * Compiled with -mgeneral-regs-only (zero FP/NEON register touches).
 */

.section .text.boot, "ax"
.global _start
_start:
    stp  x29, x30, [sp, #-32]!
    mov  x29, sp
    stp  x0, x1, [sp, #16]

    /* Zero kernel .bss */
    adrp x2, __bss_start
    add  x2, x2, :lo12:__bss_start
    adrp x3, __bss_end
    add  x3, x3, :lo12:__bss_end
1:
    cmp  x2, x3
    b.hs 2f
    str  xzr, [x2], #8
    b    1b
2:
    /* Zero Doom .doom_bss */
    adrp x2, __start_doom_bss
    add  x2, x2, :lo12:__start_doom_bss
    adrp x3, __stop_doom_bss
    add  x3, x3, :lo12:__stop_doom_bss
3:
    cmp  x2, x3
    b.hs 4f
    str  xzr, [x2], #8
    b    3b
4:
    ldp  x0, x1, [sp, #16]
    bl   lantern_main

    ldp  x29, x30, [sp], #32
    ret

.section .text, "ax"

/* uint64_t lantern_cntvct(void) */
.global lantern_cntvct
lantern_cntvct:
    mrs  x0, cntvct_el0
    ret

/* uint32_t lantern_mmio_read32(uintptr_t addr)
 * Strictly single 32-bit ldr + dsb ld (never ldp/stp on Device-nGnRnE MMIO). */
.global lantern_mmio_read32
lantern_mmio_read32:
    ldr  w0, [x0]
    dsb  ld
    ret

/* void lantern_mmio_write32(uintptr_t addr, uint32_t val)
 * Strictly single 32-bit str + dsb st on Device-nGnRnE MMIO. */
.global lantern_mmio_write32
lantern_mmio_write32:
    str  w1, [x0]
    dsb  st
    ret

/* void lantern_dc_ivac_range(uintptr_t addr, size_t len) */
.global lantern_dc_ivac_range
lantern_dc_ivac_range:
    cbz  x1, 2f
    add  x2, x0, x1
    bic  x0, x0, #63
1:
    dc   ivac, x0
    add  x0, x0, #64
    cmp  x0, x2
    b.lo 1b
    dsb  sy
2:
    ret

/* void lantern_dc_cvac_range(uintptr_t addr, size_t len) */
.global lantern_dc_cvac_range
lantern_dc_cvac_range:
    cbz  x1, 2f
    add  x2, x0, x1
    bic  x0, x0, #63
1:
    dc   cvac, x0
    add  x0, x0, #64
    cmp  x0, x2
    b.lo 1b
    dsb  sy
2:
    ret

/* void lantern_flush_code_smp(uintptr_t addr, size_t len) */
.global lantern_flush_code_smp
lantern_flush_code_smp:
    cbz  x1, 2f
    add  x2, x0, x1
    bic  x0, x0, #63
1:
    dc   cvac, x0
    add  x0, x0, #64
    cmp  x0, x2
    b.lo 1b
    dsb  ish
    ic   ialluis
    dsb  ish
    isb
2:
    ret

/* int lantern_setjmp(lantern_jmp_buf env) */
.global lantern_setjmp
lantern_setjmp:
    stp  x19, x20, [x0, #0]
    stp  x21, x22, [x0, #16]
    stp  x23, x24, [x0, #32]
    stp  x25, x26, [x0, #48]
    stp  x27, x28, [x0, #64]
    stp  x29, x30, [x0, #80]
    mov  x1, sp
    str  x1, [x0, #96]
    mov  w0, #0
    ret

/* void lantern_longjmp(lantern_jmp_buf env, int val) */
.global lantern_longjmp
lantern_longjmp:
    ldp  x19, x20, [x0, #0]
    ldp  x21, x22, [x0, #16]
    ldp  x23, x24, [x0, #32]
    ldp  x25, x26, [x0, #48]
    ldp  x27, x28, [x0, #64]
    ldp  x29, x30, [x0, #80]
    ldr  x2, [x0, #96]
    mov  sp, x2
    cmp  w1, #0
    csinc w0, w1, wzr, ne
    ret
