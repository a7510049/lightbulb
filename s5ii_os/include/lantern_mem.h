#ifndef LANTERN_MEM_H
#define LANTERN_MEM_H

#include <stdint.h>
#include <stddef.h>

/* ============================================================================
 * Lumix Lightbulb OS v0.3 — Proven S5 II (MC8223 FW 3.7) Memory Map & HW Anchors
 *
 * Every DRAM region is strictly contained inside the live-proven 180 MiB idle
 * shared_commem video ring [0x1_C27E_0000 .. 0x1_CDBE_0000] (L2[14], RWX) and
 * its uncached alias [0x4_C27E_0000 .. 0x4_CDBE_0000] (L2[38]).
 * Write checks: volatile as of now, no op 0x9C, no writes
 * to 0x1FCF0400+ or 0x1FCF2230, zero op 0x48 reads in high ring.
 * ============================================================================ */

#define LANTERN_FW_ID_STR            "MC8223-FW3.7"
#define LANTERN_VERSION_STR          "Lightbulb OS v1.8"
#ifndef LANTERN_BUILD_SHA
#define LANTERN_BUILD_SHA            "mc8223-fw37-v13p0"
#endif
#define LANTERN_SD_BIN_NAME          "\\BULB.TXT"
#define LANTERN_CFG_SD_PATH          "\\DATA\\BULBCFG.TXT"
#define LANTERN_LOADER_MAGIC_U32     0xD2805A0BU /* first word of lantern_loader_payload.bin */

/* Proven idle video ring outer bounds */
#define LANTERN_RING_START           0x1C27E0000UL
#define LANTERN_RING_END             0x1CDBE0000UL
#define LANTERN_UNCACHED_DELTA       0x300000000UL

/* --- Partitioned DRAM regions (verified disjoint by _Static_assert + verify_layout.py) --- */
#define LANTERN_WAD_BASE             0x1C27E0000UL  /* 28 MiB: Doom WAD window (optional RAM cache) */
#define LANTERN_WAD_SIZE             0x01C00000UL   /* ends 0x1_C43E_0000 (+128 KiB guard gap) */

#define LANTERN_IMAGE_BASE           0x1C4400000UL  /* 4 MiB slot (Stage-1 loader cap = 3 MiB) */
#define LANTERN_IMAGE_SLOT_SIZE      0x00400000UL   /* ends 0x1_C480_0000 */
#define LANTERN_LOADER_MAX_BYTES     0x00300000UL   /* 3 MiB Stage-1 DFS read cap */

#define LANTERN_STACK_BASE           0x1C4800000UL  /* 4 MiB stacks (kernel + task) */
#define LANTERN_STACK_SIZE           0x00400000UL   /* ends 0x1_C4C0_0000 */
#define LANTERN_STACK_TOP            0x1C4BFFFF0UL

#define LANTERN_KHEAP_BASE           0x1C4C00000UL  /* 8 MiB resident kernel heap */
#define LANTERN_KHEAP_SIZE           0x00800000UL   /* ends 0x1_C540_0000 */

#define LANTERN_DATASET_BASE         0x1C5400000UL  /* 16 MiB persistent dataset store (survives Doom!) */
#define LANTERN_DATASET_SIZE         0x01000000UL   /* ends 0x1_C640_0000 */

#define LANTERN_SAMPLE_RING_BASE     0x1C6400000UL  /* 4 MiB active capture job sample ring */
#define LANTERN_SAMPLE_RING_SIZE     0x00400000UL   /* ends 0x1_C680_0000 */

#define LANTERN_EXPORT_BASE          0x1C6800000UL  /* 8 MiB export assembly staging buffer */
#define LANTERN_EXPORT_SIZE          0x00800000UL   /* ends 0x1_C700_0000 */

#define LANTERN_DOOM_ARENA_BASE      0x1C7000000UL  /* 28 MiB Doom arena (reclaimed on exit) */
#define LANTERN_DOOM_ARENA_SIZE      0x01C00000UL   /* ends 0x1_C8C0_0000 */

/* Uncached telemetry / log / USB command / IPC pages (host reads via op 0x75 ONLY!) */
#define LANTERN_LOG_CACHED           0x1C8C00000UL
#define LANTERN_LOG_UNCACHED         0x4C8C00000UL  /* 56 KiB ASCII log ring */
#define LANTERN_LOG_SIZE             0x0000E000UL

#define LANTERN_STATUS_CACHED        0x1C8C0F000UL
#define LANTERN_STATUS_UNCACHED      0x4C8C0F000UL  /* 256 B status page */
#define LANTERN_STATUS_SIZE          0x00000100UL

#define LANTERN_CMD_CACHED           0x1C8C0F100UL
#define LANTERN_CMD_UNCACHED         0x4C8C0F100UL  /* 3,840 B USB RIG! command page */
#define LANTERN_CMD_SIZE             0x00000F00UL

#define LANTERN_IPC_CACHED           0x1C8C10000UL
#define LANTERN_IPC_UNCACHED         0x4C8C10000UL  /* 256 KiB cross-context IPC */
#define LANTERN_IPC_SIZE             0x00040000UL   /* ends 0x1_C8C5_0000 */

#define LANTERN_DISP_BACKBUF_BASE    0x1C8C50000UL  /* 1 MiB offscreen CLUT8 shadow + prev_fb */
#define LANTERN_DISP_BACKBUF_SIZE    0x00100000UL   /* ends 0x1_C8D5_0000 (+64 KiB guard) */

#define LANTERN_FRAME_POOL_BASE      0x1C8D60000UL  /* 76 MiB DMA-safe RAW capture ring + 4 MiB async SD staging */
#define LANTERN_FRAME_POOL_SIZE      0x04C00000UL   /* ends 0x1_CD96_0000 (2.5 MiB margin inside 0x1_CDBE_0000) */

/* Private GR0 scanout buffer for the "own display" experiment (Display Probe): one stock-sized
 * Port-2 buffer in the margin after the frame pool, which the firmware never knows about. */
#define LANTERN_DISP_OWN_BASE        0x1CD960000UL
#define LANTERN_DISP_OWN_SIZE        0x00130000UL   /* = S5II_PORT2_BUF_STRIDE, ends 0x1_CDA9_0000 */

/* Compile-time layout disjointness and bounds assertions */
_Static_assert(LANTERN_WAD_BASE >= LANTERN_RING_START, "WAD below video ring");
_Static_assert(LANTERN_WAD_BASE + LANTERN_WAD_SIZE <= LANTERN_IMAGE_BASE, "WAD overlaps image");
_Static_assert(LANTERN_IMAGE_BASE + LANTERN_IMAGE_SLOT_SIZE <= LANTERN_STACK_BASE, "Image overlaps stack");
_Static_assert(LANTERN_STACK_BASE + LANTERN_STACK_SIZE <= LANTERN_KHEAP_BASE, "Stack overlaps kheap");
_Static_assert(LANTERN_KHEAP_BASE + LANTERN_KHEAP_SIZE <= LANTERN_DATASET_BASE, "kheap overlaps dataset");
_Static_assert(LANTERN_DATASET_BASE + LANTERN_DATASET_SIZE <= LANTERN_SAMPLE_RING_BASE, "dataset overlaps sample ring");
_Static_assert(LANTERN_SAMPLE_RING_BASE + LANTERN_SAMPLE_RING_SIZE <= LANTERN_EXPORT_BASE, "sample ring overlaps export");
_Static_assert(LANTERN_EXPORT_BASE + LANTERN_EXPORT_SIZE <= LANTERN_DOOM_ARENA_BASE, "export overlaps doom arena");
_Static_assert(LANTERN_DOOM_ARENA_BASE + LANTERN_DOOM_ARENA_SIZE <= LANTERN_LOG_CACHED, "doom arena overlaps log");
_Static_assert(LANTERN_LOG_CACHED + LANTERN_LOG_SIZE <= LANTERN_STATUS_CACHED, "log overlaps status");
_Static_assert(LANTERN_STATUS_CACHED + LANTERN_STATUS_SIZE <= LANTERN_CMD_CACHED, "status overlaps cmd");
_Static_assert(LANTERN_CMD_CACHED + LANTERN_CMD_SIZE <= LANTERN_IPC_CACHED, "cmd overlaps ipc");
_Static_assert(LANTERN_IPC_CACHED + LANTERN_IPC_SIZE <= LANTERN_DISP_BACKBUF_BASE, "ipc overlaps disp backbuf");
_Static_assert(LANTERN_DISP_BACKBUF_BASE + LANTERN_DISP_BACKBUF_SIZE <= LANTERN_FRAME_POOL_BASE, "backbuf overlaps frame pool");
_Static_assert(LANTERN_FRAME_POOL_BASE + LANTERN_FRAME_POOL_SIZE <= LANTERN_RING_END, "frame pool exceeds video ring");
_Static_assert(LANTERN_FRAME_POOL_BASE + LANTERN_FRAME_POOL_SIZE <= LANTERN_DISP_OWN_BASE, "frame pool overlaps own GR0 buffer");
_Static_assert(LANTERN_DISP_OWN_BASE + LANTERN_DISP_OWN_SIZE <= LANTERN_RING_END, "own GR0 buffer exceeds video ring");

/* ============================================================================
 * Proven Hardware Addresses (MC8223 FW 3.7 — strictly verified)
 * ============================================================================ */

/* Timing: CNTVCT_EL0 is proven 24.0 MHz (T8 live-verified) */
#define S5II_CNTVCT_HZ               24000000UL
#define S5II_TICKS_PER_MS            24000UL
#define S5II_TICKS_PER_US            24UL

/* Port-2 CLUT8 Display Hardware Buffers (A/B/C triple buffer) */
#define S5II_PORT2_BASE_A            0x123B9E000UL
#define S5II_PORT2_BUF_STRIDE        0x00130000UL
#define S5II_PORT2_NUM_BUFS          3
#define S5II_PORT2_PITCH             1280
#define S5II_PORT2_WIN_W             720
#define S5II_PORT2_WIN_H             480
#define S5II_PORT2_TRANSPARENT       0xFA

/* OSAL DISP Pipe-0/1 GR1+GR2 hide/restore API (OSAL tasks only!) */
#define S5II_DISP_SET_MASK_VA        0x11DA3ED30UL
#define S5II_DISP_REQ_MASKS_VA       0x117CE18C0UL
#define S5II_DISP_EFF_MASKS_VA       0x117CE18E0UL
#define S5II_DISP_MASK_GR1           0x00000010U
#define S5II_DISP_MASK_GR2           0x00000020U
#define S5II_DISP_MASK_HUD_OVERLAY   (S5II_DISP_MASK_GR1 | S5II_DISP_MASK_GR2)

/* Panasonic's per-display layer vote table (FW 3.7, research 2026-12-07).
 * set_mask (above) has a single caller, 0x11CE2F270, and that is reached only
 * through the vote setter 0x11CE2F6C0(disp, slot, vote, cb) (167 call sites):
 * it stores votes[disp*20 + slot] = vote, ANDs the 20 slots and calls set_mask
 * when the result changes. A layer is shown only if every slot allows it.
 * Vote bit 3 -> mask 0x10 (GR1), bit 2 -> 0x20 (GR2), bit 0 -> 0x04 (GR0, the
 * Port-2 OSD Lightbulb draws in). Slot 19 is never named by FW 3.7 code, so a
 * vote there keeps GR1/GR2 off through every later Panasonic layer change
 * instead of re-hiding after each one. Display index == DISP pipe (0..3). */
#define S5II_DISP_LAYER_VOTE_VA      0x11CE2F6C0UL
#define S5II_DISP_LAYER_VOTE_SIG0    0xA9BD53F3U   /* stp x19, x20, [sp, #-0x30]! */
#define S5II_DISP_LAYER_VOTE_SIG3    0x12001C55U   /* and w21, w2, #0xff */
#define S5II_DISP_LAYER_VOTE_TBL_LIT 0x11CE2F688UL /* literal holding the table address */
#define S5II_DISP_LAYER_VOTES_VA     0x115CF2870UL /* 4 displays x 20 slots, u8 */
#define S5II_DISP_LAYER_DISPLAYS     4U
#define S5II_DISP_LAYER_SLOTS        20U
#define S5II_DISP_LAYER_VOTE_SLOT    19U
#define S5II_DISP_VOTE_ALLOW_ALL     0xFFU
#define S5II_DISP_VOTE_HIDE_GR1_GR2  0xF3U

/* Proven MC8223 FW 3.7 body/FW identity & live ISP/IMX410 anchors (B18-B22) */
#define S5II_MODEL_VA                0x10F93601CUL
#define S5II_FW_VA                   0x10F936008UL
#define S5II_MODEL_EXPECTED          0x0157U
#define S5II_FW_LOW16_EXPECTED       0x0374U

/* Live-proven volatile pq_3dnr movie NR scale table (21 x u16, idx 0..20 = NR 0..10) */
#define S5II_TDNR_MOVIE_TBL_VA       0x10F883E7EUL
#define S5II_TDNR_MOVIE_FLOOR_SLOTS  15U         /* idx 0..14 (NR 0..7) stock 0x8080 */
#define S5II_TDNR_MOVIE_NR10_VA      0x10F883EA6UL
#define S5II_TDNR_MOVIE_NR10_STOCK   0xA680U
/* Live-proven volatile TDNR BLDOF temporal blend floor table (8 x u16, stock [0,0,0,0,0x30,0x80,0xC0,0xF0]) */
#define S5II_TDNR_BLDOF_TBL_VA       0x10F881BD8UL
#define S5II_TDNR_BLDOF_SLOTS        8U
#define S5II_PQ_B2B_ELF_EN_VA        0x110C85C9CUL

/* Silicon-verified 6-stage ISP processing/NR/sharpening MMIO registers (rtdump.bin) */
#define S5II_B2R_HPF_CTL_MMIO        0x16220970UL /* IM_B2R_Fb2r_Ctrl_HighPassFilter */
#define S5II_LTM_HF_STR_MMIO         0x16240A3CUL /* LTM HF strength */
#define S5II_TDNR0_WGHT0_MMIO        0x162C04B0UL /* TDNR0 Ch0 Wght[0..1] */
#define S5II_TDNR0_SPNR0_EN_MMIO     0x162C0680UL /* TDNR0 SPNR0EN */
#define S5II_TDNR0_SPNR1_EN_MMIO     0x162C0700UL /* TDNR0 SPNR1EN */
#define S5II_TDNR0_ALPHASEL_MMIO     0x162C0780UL /* IM_3DNR_Set_Alpha: 0=auto, 1=manual */
#define S5II_TDNR0_ALPHAVAL_MMIO     0x162C0784UL /* IM_3DNR_Set_Alpha: 0x00FFFFFF=100% curr */
#define S5II_R2Y_YNR_CTL_MMIO        0x16302F00UL /* IM_R2Y_Ctrl_Ynr (Pipe 0, +0x80000 Pipe 1) */
#define S5II_R2Y_EDGENR_CTL_MMIO     0x16302F40UL /* IM_R2Y_Ctrl_Edge_NoiseReduction */
#define S5II_R2Y_HIGH_EDGE_MMIO      0x16302F80UL /* IM_R2Y_Ctrl_HighEdge (bit 0 = en) */
#define S5II_R2Y_MED_EDGE_MMIO       0x16303000UL /* IM_R2Y_Ctrl_MediumEdge (bit 0 = en) */
#define S5II_R2Y_LOW_EDGE_MMIO       0x16303080UL /* IM_R2Y_Ctrl_LowEdge (bit 0 = en) */
#define S5II_R2Y_COLOR_NR_MMIO       0x16303400UL /* IM_R2Y_Ctrl_Color_NR (bit 0 = en) */
#define S5II_R2Y_CHROMA_SUP_MMIO     0x163034B8UL /* IM_R2Y_Ctrl_Chroma_Suppress (bit 0 = en) */
#define S5II_R2Y_PIPE1_STRIDE        0x00080000UL
#define S5II_CNR_OTF_C_EN_MMIO       0x16405000UL /* IM_CNR_OTF_Ctrl_C master en (bit 0) */
#define S5II_CNR_OTF_Y_EN_MMIO       0x16405D00UL /* IM_CNR_OTF_Ctrl_Y master en (bit 0) */

/* Proven MC8223 FW 3.7 ARM64 ISP driver software-bypass sites (rtdump.bin)
 * Zero async MMIO banging — forces disables cleanly inside Panasonic's own PCLK-locked drivers!
 * v1.3: Replaced broken FMDEN=0 (which locked max temporal blur!) with TRUE 0% 3DNR inside
 * IM_3DNR_Set_Alpha: ALPHASEL=1, ALPHAVAL=0x00FFFFFF (100% incoming frame, 0% temporal lag!). */
#define S5II_SW_TDNR_ALPHA_SEL_VA    0x11DA61544UL /* IM_3DNR_Set_Alpha: ldrb w3,[x1] -> mov w3,#1 */
#define S5II_SW_TDNR_ALPHA_SEL_STOCK 0x39400023U
#define S5II_SW_TDNR_ALPHA_LO_VA     0x11DA61570UL /* IM_3DNR_Set_Alpha: ldrb w1,[x1,#3] -> mov w2,#0xFFFF */
#define S5II_SW_TDNR_ALPHA_LO_STOCK  0x39400C21U
#define S5II_SW_TDNR_ALPHA_HI_VA     0x11DA61574UL /* IM_3DNR_Set_Alpha: bfi w2,w1,#16,#8 -> movk w2,#0xFF,lsl #16 */
#define S5II_SW_TDNR_ALPHA_HI_STOCK  0x33101C22U
#define S5II_SW_R2Y_YNR_VA           0x11DABEEC8UL /* IM_R2Y_Ctrl_Ynr: bfxil w3,w2,#0,#2 -> nop */
#define S5II_SW_R2Y_YNR_STOCK        0x33000443U
#define S5II_SW_R2Y_EDGENR_VA        0x11DABF048UL /* IM_R2Y_Ctrl_Edge_NoiseReduction: bfxil w2,w3,#0,#1 -> and w2,w2,#~1 */
#define S5II_SW_R2Y_EDGENR_STOCK     0x33000062U
#define S5II_SW_R2Y_HIGHEDGE_VA      0x11DABF618UL /* IM_R2Y_Fr2y_IQ_Ctrl_HighEdge (pq): bfxil w2,w6,#0,#1 -> and w2,w2,#~1 */
#define S5II_SW_R2Y_HIGHEDGE_STOCK   0x330000C2U
#define S5II_SW_R2Y_MEDEDGE_VA       0x11DABFE28UL /* IM_R2Y_Fr2y_IQ_Ctrl_MediumEdge (pq): bfxil w2,w6,#0,#1 -> and w2,w2,#~1 */
#define S5II_SW_R2Y_MEDEDGE_STOCK    0x330000C2U
#define S5II_SW_R2Y_LOWEDGE_VA       0x11DAC0654UL /* IM_R2Y_Fr2y_IQ_Ctrl_LowEdge (pq): bfxil w2,w5,#0,#1 -> and w2,w2,#~1 */
#define S5II_SW_R2Y_LOWEDGE_STOCK    0x330000A2U
/* B25: the setup path (ce_imgpipe_r2y_set_config -> IM_R2Y_Ctrl_*Edge, IM_R2Y_Ctrl_Chroma_Suppress)
 * sets the same enable bits from its own settings. These four sites clear them there too. */
#define S5II_SW_R2Y_HIGHEDGE_CFG_VA     0x11DABF28CUL /* IM_R2Y_Ctrl_HighEdge: bfxil w2,w17,#0,#1 -> and w2,w2,#~1 */
#define S5II_SW_R2Y_HIGHEDGE_CFG_STOCK  0x33000222U
#define S5II_SW_R2Y_MEDEDGE_CFG_VA      0x11DABFA9CUL /* IM_R2Y_Ctrl_MediumEdge: bfxil w2,w17,#0,#1 -> and w2,w2,#~1 */
#define S5II_SW_R2Y_MEDEDGE_CFG_STOCK   0x33000222U
#define S5II_SW_R2Y_LOWEDGE_CFG_VA      0x11DAC02B8UL /* IM_R2Y_Ctrl_LowEdge: bfxil w2,w9,#0,#1 -> and w2,w2,#~1 */
#define S5II_SW_R2Y_LOWEDGE_CFG_STOCK   0x33000122U
#define S5II_SW_R2Y_CSY_VA              0x11DAC1698UL /* IM_R2Y_Fr2y_IQ_Ctrl_Chroma_Suppress: bfxil -> nop */
#define S5II_SW_R2Y_CSY_STOCK           0x33000062U
#define S5II_SW_R2Y_CSY_CFG_VA          0x11DAC148CUL /* IM_R2Y_Ctrl_Chroma_Suppress: bfxil w7,w2,#0,#1 -> and w7,w7,#~1 */
#define S5II_SW_R2Y_CSY_CFG_STOCK       0x33000047U
/* B25: pq_3dnr.c reads every movie-mode 3DNR weight through one `and w0,w0,#0xff`.
 * `mov w0,#0` takes the branch that clamps all weights to 0x7FF, at every NR setting.
 * Code only: replaces the removed eep_fix table patch (tdnr_wght, B24). */
#define S5II_SW_TDNR_WGHT_VA            0x11D217654UL
#define S5II_SW_TDNR_WGHT_STOCK         0x12001C00U
#define S5II_R2Y_HIGHEDGE_SHDW_VA    0x117D1A518UL /* IM_R2Y HighEdge shadow word (.bss) */
#define S5II_R2Y_LOWEDGE_SHDW_VA     0x117D1A520UL /* IM_R2Y LowEdge shadow word (.bss) */
#define S5II_R2Y_MEDEDGE_SHDW_VA     0x117D1A528UL /* IM_R2Y MedEdge shadow word (.bss) */
#define S5II_SW_CNR_OTFC_0_VA        0x11DA69C78UL /* IM_CNR_OTF_Ctrl_C +0x5000 en: bfxil -> nop */
#define S5II_SW_CNR_OTFC_0_STOCK     0x33000002U
#define S5II_SW_CNR_OTFC_1_VA        0x11DA69C94UL /* IM_CNR_OTF_Ctrl_C +0x5008 en: bfxil -> nop */
#define S5II_SW_CNR_OTFC_1_STOCK     0x33000062U
#define S5II_SW_CNR_OTFC_2_VA        0x11DA69CA4UL /* IM_CNR_OTF_Ctrl_C +0x5020 en: bfxil -> nop */
#define S5II_SW_CNR_OTFC_2_STOCK     0x33000062U
#define S5II_SW_CNR_OTFC_P0_VA       0x11DA698E4UL /* IM_CNR_OFL_Ctrl_C (offline) main: bfxil -> nop */
#define S5II_SW_CNR_OTFC_P0_STOCK    0x33000003U
#define S5II_SW_CNR_OTFC_P1_VA       0x11DA69908UL /* IM_CNR_OFL_Ctrl_C (offline) +8: bfxil -> nop */
#define S5II_SW_CNR_OTFC_P1_STOCK    0x33000062U
#define S5II_SW_CNR_OTFC_P2_VA       0x11DA69918UL /* IM_CNR_OFL_Ctrl_C (offline) +20: bfxil -> nop */
#define S5II_SW_CNR_OTFC_P2_STOCK    0x33000062U

/* Proven MC8223 FW 3.7 HEVC Bitrate Structs (low 32 bits of 0x1_1DC2_xxxx ptrs) */
#define S5II_HEVC_BR_50M_LO32        0x1DC227F8U
#define S5II_HEVC_BR_100M_LO32       0x1DC226A8U
#define S5II_HEVC_BR_150M_LO32       0x1DC22718U
#define S5II_HEVC_BR_200M_LO32       0x1DC22768U
#define S5II_HEVC_BR_300M_LO32       0x1DC227C8U
#define S5II_HEVC_BR_300M_VAL0_VA    0x11DC227D0UL /* stock 300,000,000 bps */
#define S5II_HEVC_BR_300M_VAL1_VA    0x11DC227D4UL /* stock 300,000,000 bps */

/* Cave base & volatile button-boot guard + live telemetry breadcrumbs (outside 180 MiB video ring!) */
#define S5II_CAVE_BASE_VA            0x11FCF0000UL
#define S5II_CAVE_BTN_BUSY_VA        0x11FCF0280UL
#define S5II_CAVE_BTN_MAGIC_VA       0x11FCF0284UL /* 0x424F4F54 ('BOOT') when armed */
#define S5II_CAVE_BTN_K19_VA         0x11FCF0288UL /* total k19 key packets observed by stub */
#define S5II_CAVE_BTN_TRIG_VA        0x11FCF028CUL /* times AF-ON+DISP chord triggered */
#define S5II_CAVE_BTN_OPEN_RC_VA     0x11FCF0290UL /* last DFS_Open rc */
#define S5II_CAVE_BTN_READ_B_VA      0x11FCF0294UL /* last BULB.TXT bytes read */
#define S5II_CAVE_BTN_MAIN_RC_VA     0x11FCF0298UL /* last lantern_main rc */
#define S5II_CAVE_BTN_MAGIC_VAL      0x424F4F54U

/* Live-proven .bss IMX410 active mode_ptr (0x1_1EAD_94B0 + mode_idx * 0xC0) */
#define S5II_IMX410_MODE_PTR_VA      0x1172B1220UL
#define S5II_IMX410_MODES_BASE_VA    0x11EAD94B0UL
#define S5II_IMX410_MODE_STRIDE      0xC0UL
#define S5II_IMX410_MODE_COUNT       24U

/* DISP Pipe-1 MMIO (read-only) */
#define S5II_DISP_PIPE1_BLEND        0x16485480UL
#define S5II_DISP_PIPE1_GR0_ADDR     0x16486440UL
#define S5II_DISP_PIPE1_GR1_ADDR     0x16487440UL

/* TSK4302 native input hook & cave anchors */
#define S5II_OP66_HANDLER_VA         0x11FCF02D0UL
#define S5II_OP66_HANDLER_STOCK      0xAA0003E4U
#define S5II_TSK4302_IN_VA           0x11D0ABA10UL
#define S5II_TSK4302_IN_STOCK        0x97FFFCACU
#define S5II_TSK4302_ORIG_IN_VA      0x11D0AACC0UL
#define S5II_TSK4302_SITE_B_VA       0x11D0ABB80UL
#define S5II_TSK4302_SITE_B_STOCK    0x97F09EBCU
#define S5II_CAVE_TRAMP_IN_VA        0x11FCF0270UL
#define S5II_CAVE_TRAMP_DISP_VA      0x11FCF0230UL /* 16 B the Stage-1 loader never touches; must be zero */

/* Display commit path (FW 3.7, from the runtime dump). Both functions return early for
 * pipe > 3 or a plane other than 4 (GR0) / 8 (GR1), copy the request into the per-pipe shadow
 * (0x30 B: +0 plane, +8 buffer address, ...) and, when the pipe is idle, commit it. Only these
 * four call sites reach them; the hook sends the calls through one cave stub. */
#define S5II_DISP_SET_DESC_VA        0x11DA40A70UL /* (pipe, plane, desc*): desc+0 = buffer address */
#define S5II_DISP_SET_DESC_W0        0xF100005FU   /* cmp x2, #0 */
#define S5II_DISP_SET_ADDR_VA        0x11DA40BC0UL /* (pipe, plane, address) */
#define S5II_DISP_SET_ADDR_W0        0x71000C1FU   /* cmp w0, #3 */
#define S5II_DISP_SITE_DESC_A_VA     0x11DA3B7D0UL /* deferred-request apply */
#define S5II_DISP_SITE_DESC_A_STOCK  0x940014A8U
#define S5II_DISP_SITE_DESC_B_VA     0x11DA4E950UL /* display task command dispatch */
#define S5II_DISP_SITE_DESC_B_STOCK  0x97FFC848U
#define S5II_DISP_SITE_ADDR_A_VA     0x11DA3B7B4UL
#define S5II_DISP_SITE_ADDR_A_STOCK  0x94001503U
#define S5II_DISP_SITE_ADDR_B_VA     0x11DA4E964UL
#define S5II_DISP_SITE_ADDR_B_STOCK  0x97FFC897U
#define S5II_DISP_SHADOW_VA          0x117CE1F30UL /* 0x30 B per pipe */
#define S5II_DISP_COMMITTED_VA       0x117CE1D30UL /* 0x28 B per pipe */
#define S5II_DISP_GR0_ADDR_REG(p)    (0x16482440UL + (uintptr_t)(p) * 0x4000UL)

/* RTOS DFS API (OSAL tasks only! x3 is uint32_t *actual_bytes_out) */
#define S5II_DFS_VOL_TBL             0x115D48A38UL
#define S5II_DFS_OPEN_VA             0x11CF325D0UL
#define S5II_DFS_CLOSE_VA            0x11CF32750UL
#define S5II_DFS_READ_VA             0x11CF32880UL
#define S5II_DFS_WRITE_VA            0x11CF32A40UL
#define S5II_DFS_SEEK_VA             0x11CF32C10UL

/* T-Kernel 2.0 SMP & OSAL task APIs */
#define S5II_TK_CRE_TSK_VA           0x10F9595A0UL
#define S5II_TK_STA_TSK_VA           0x10F959D80UL
#define S5II_TK_EXD_TSK_VA           0x10F959840UL
#define S5II_TK_SLP_TSK_VA           0x10F959CE0UL
#define S5II_OSAL_DLY_TSK_VA         0x11CA37064UL

/* Panasonic OSAL Audio Service API */
#define S5II_AUD_ACQUIRE_VA          0x11CE18890UL
#define S5II_AUD_RELEASE_VA          0x11CE188C0UL
#define S5II_AUD_PLAY_INIT_VA        0x11CE183E0UL
#define S5II_AUD_PLAY_START_SRV      0x11CE18530UL
#define S5II_AUD_PLAY_STOP_SRV       0x11CE185C0UL
#define S5II_AUD_PLAY_MUTE_VA        0x11CE18600UL
#define S5II_AUD_SET_VOL_VA          0x11CE18930UL
#define S5II_AUD_FSM_MODE_VA         0x115CE948CUL
#define S5II_AUD_FSM_BUSY_VA         0x115CE9494UL
#define S5II_AUD_SPK_VOL_VA          0x115CB858DUL
#define S5II_AUD_MGR_CB0_VA          0x117D02E28UL
#define S5II_AUD_CH0_STATE_VA        0x10FA6F808UL

/* Panasonic OSAL Audio Recording API (verified FW 3.7 disassembly) */
#define S5II_AUD_REC_INIT_VA         0x11CE18200UL  /* AVIO_AUDIO_Rec_Init(fs, bits, fil, fade) */
#define S5II_AUD_REC_START_VA        0x11CE18300UL  /* AVIO_AUDIO_Rec_Start(base, buf, page, cb, fil) */
#define S5II_AUD_REC_STOP_VA         0x11CE18390UL  /* AVIO_AUDIO_Rec_Stop(fil) */
#define S5II_AUD_REC_CB_VA           0x117D02EB8UL  /* Manager Rec DMA cb slot (0 when idle) */
#define S5II_AUD_AIF_FLAGS_VA        0x10FAABDD0UL  /* AIF state flags (0x40001 ready, 0x20000 active) */

/* Cirrus CS47L35 RO register read API */
#define S5II_CRUS_BUS_LOCK_VA        0x11D16A3B0UL
#define S5II_CRUS_REG_READ_VA        0x11D16A600UL
#define S5II_CRUS_BUS_UNLOCK_VA      0x11D16A420UL

/* Milbeaut M20V GPIO & IM_PRO SEN/P2M/PWCH/SRO MMIO (read-only 32-bit ldr + dsb ld) */
#define S5II_GPIO_MAIN_PDR           0x0D151000UL
#define S5II_GPIO_MAIN_PORTS         26
#define S5II_GPIO_PMC_PDR            0x0DFFB000UL
#define S5II_GPIO_PMC_PORTS          8

#define S5II_IMPRO_SENTOP_BASE       0x16000000UL
#define S5II_IMPRO_P2M0_BASE         0x16006800UL  /* FW 3.7 SEN.P2M[0..7], stride 0x100 */
#define S5II_IMPRO_PWCH0_BASE        0x16007000UL  /* FW 3.7 SEN.PWCH[0..7], stride 0x100 */
#define S5II_IMPRO_PWCH1_BASE        0x16007100UL  /* SEN.PWCH[1] = PWCH0 + 0x100 */
#define S5II_IMPRO_SROTOP_BASE       0x16100000UL  /* FW 3.7 SRO[0..2].SROTOP (verified dump_SRO_SROTOP) */
#define S5II_IMPRO_SRO_STRIDE        0x00008000UL
#define S5II_IMPRO_SRO0_P2M0_BASE    0x16103C00UL  /* FW 3.7 SRO[u].P2M[0..1], +u*0x8000 +ch*0x100 */
#define S5II_IMPRO_SRO0_PWCH0_BASE   0x16103E00UL  /* FW 3.7 SRO[u].PWCH[0..1], +u*0x8000 +ch*0x100 */
#define S5II_IMPRO_B2BTOP_BASE       0x16200000UL  /* FW 3.7 B2B[0..2].B2BTOP, +u*0x8000 */
#define S5II_IMPRO_B2B_STRIDE        0x00008000UL
#define S5II_IMPRO_B2B0_P2M0_BASE    0x16202500UL  /* FW 3.7 B2B[u].P2M[0..1], +u*0x8000 +ch*0x100 */
#define S5II_IMPRO_B2B0_PWCH0_BASE   0x16202A00UL  /* FW 3.7 B2B[u].PWCH[0..1], +u*0x8000 +ch*0x100 */
#define S5II_B2R_PIPE0_MMIO          0x16220A90UL  /* 64-bit B2R Pipe-0 DDR input addr */
#define S5II_B2R_PIPE1_MMIO          0x16221A90UL  /* 64-bit B2R Pipe-1 DDR input addr */
#define S5II_B2R_PIPE0_BSS           0x117D18BC0UL /* B2R Pipe-0 .bss shadow */
#define S5II_B2R_PIPE1_BSS           0x117D18C18UL /* B2R Pipe-1 .bss shadow */

/* ============================================================================
 * param0 Boot Control Bits (passed via cave 0x4_1FCF_0200)
 * ============================================================================ */
#define LANTERN_PARAM_DUR_MASK       0x0000FFFFUL  /* 0 = unlimited */
#define LANTERN_PARAM_DOOM_WARP      (1UL << 16)
#define LANTERN_PARAM_BG_MODE        (1UL << 18)   /* return to op 0x66 immediately (USB-live mode) */
#define LANTERN_PARAM_NO_SUPPRESS    (1UL << 19)
#define LANTERN_PARAM_NO_NATIVE_KEY  (1UL << 20)
#define LANTERN_PARAM_HIDE_GR1       (1UL << 21)
#define LANTERN_PARAM_AUDIO_ENABLE   (1UL << 22)
#define LANTERN_PARAM_AUTOLAUNCH_WB  (1UL << 24)
#define LANTERN_PARAM_AUTOLAUNCH_DM  (1UL << 25)
#define LANTERN_PARAM_AUTORECIPE     (1UL << 26)   /* run \DATA\RECIPE.TXT on boot */

/* ============================================================================
 * USB RIG! Status Page (0x4_C8C0_F000) & Command Page (0x4_C8C0_F100)
 * ============================================================================ */
#define LANTERN_STATUS_MAGIC_RUN     0x4C424F01U   /* "LBO\x01" running */
#define LANTERN_STATUS_MAGIC_EXIT    0x4C424F02U   /* "LBO\x02" clean exit */
#define LANTERN_STATUS_MAGIC_ERR     0x4C424FEEU   /* "LBO\xEE" error */

#define LANTERN_CMD_MAGIC            0x52494721U   /* "RIG!" */

typedef enum {
    RIG_CMD_NONE               = 0,
    RIG_CMD_MOD_LIST           = 1,
    RIG_CMD_MOD_LAUNCH         = 2,   /* arg0 = module index */
    RIG_CMD_MOD_STOP           = 3,   /* stop active module -> return to Home */
    RIG_CMD_JOB_LIST           = 4,
    RIG_CMD_JOB_RESULT         = 5,   /* arg0 = job_id */
    RIG_CMD_KEY_EVENT          = 6,   /* arg0 = button_id, arg1 = pressed(1/0) */
    RIG_CMD_INJECT_EXPORT_FAIL = 7,   /* arg0 = 1/0 */
    RIG_CMD_INJECT_MISSING_REG = 8,   /* arg0 = reg_idx (0xFFFF = clear) */
    RIG_CMD_RECIPE_RUN_SD      = 9,   /* run \DATA\RECIPE.TXT */
    RIG_CMD_RECIPE_RUN_BUF     = 10,  /* run ASCII recipe stored in cmd->payload[] */
    RIG_CMD_FRAME_PROBE        = 11,  /* passive read-only PWCH0 frame probe + vdtime */
    RIG_CMD_RECOVERY_AUDIT     = 12,  /* read-only anchor/GR1/audio/Port2 health JSON */
    RIG_CMD_DUMP_STOP          = 13,  /* request safe stop after current dump chunk */
    RIG_CMD_QUIT               = 99,  /* ordered full shutdown */
} lantern_rig_cmd_t;

typedef struct {
    volatile uint32_t magic;           /* +0x00: LANTERN_STATUS_MAGIC_* */
    volatile uint32_t heartbeat;       /* +0x04 */
    volatile uint32_t uptime_ms;       /* +0x08: 24 MHz CNTVCT ms */
    volatile uint32_t active_mod_id;   /* +0x0C: 0xFFFFFFFF = Home */
    volatile uint32_t active_mod_state;/* +0x10 */
    volatile uint32_t active_jobs;     /* +0x14 */
    volatile uint32_t total_jobs;      /* +0x18 */
    volatile uint32_t dataset_count;   /* +0x1C */
    volatile uint32_t log_len;         /* +0x20 */
    volatile uint32_t loaded_size;     /* +0x24 */
    volatile uint32_t param0;          /* +0x28 */
    volatile uint32_t shell_tskid;     /* +0x2C */
    volatile uint32_t kheap_used;      /* +0x30 */
    volatile uint32_t doom_arena_peak; /* +0x34 */
    volatile uint32_t gr1_hidden;      /* +0x38 */
    volatile uint32_t tsk4302_hooked;  /* +0x3C */
    volatile uint32_t audio_active;    /* +0x40 */
    volatile uint32_t last_cmd_seq;    /* +0x44 */
    volatile int32_t  last_cmd_rc;     /* +0x48 */
    volatile uint32_t exit_code;       /* +0x4C */
    volatile uint32_t anchor_audit_ok; /* +0x50 */
    volatile uint32_t doom_launches;   /* +0x54 */
    volatile uint32_t wb_exports;      /* +0x58 */
    volatile uint32_t err_count;       /* +0x5C */
    volatile uint32_t recipe_runs;     /* +0x60 */
    volatile uint32_t last_frame_status;/* +0x64 */
    volatile uint32_t home_active_ms;  /* +0x68: Home active-mode ms (A9 budget) */
    volatile uint32_t home_idle_ms;    /* +0x6C: Home low-power idle ms (A9 budget) */
    volatile uint32_t audio_cb_hits;   /* +0x70: Audio DMA callback count */
    volatile uint32_t runtime_degraded;/* +0x74: 1 if settle deadline missed (A2) */
    volatile uint32_t dump_active;     /* +0x78: P0 dump active (1=running, 0=idle) */
    volatile uint32_t dump_chunks;     /* +0x7C: P0 completed dump chunks */
    volatile uint64_t dump_bytes;      /* +0x80: P0 bytes written/verified so far */
    volatile uint64_t dump_total;      /* +0x88: P0 total planned dump bytes */
    volatile uint32_t dump_errors;     /* +0x90: P0 dump error count */
    volatile uint32_t dump_eta_ms;     /* +0x94: P0 estimated remaining ms */
} lantern_status_page_t;

typedef struct {
    volatile uint32_t magic;            /* +0x00: LANTERN_CMD_MAGIC ("RIG!") */
    volatile uint32_t seq;              /* +0x04: host increments after writing cmd/args/payload */
    volatile uint32_t ack_seq;          /* +0x08: kernel sets = seq when handled */
    volatile uint32_t cmd;              /* +0x0C: lantern_rig_cmd_t */
    volatile uint32_t arg0;             /* +0x10 */
    volatile uint32_t arg1;             /* +0x14 */
    volatile int32_t  result_rc;        /* +0x18: 0 = OK, <0 = error */
    volatile uint32_t result_len;       /* +0x1C: ASCII bytes in result_buf */
    volatile char     result_buf[1024]; /* +0x20: JSON / ASCII response */
    volatile uint32_t payload_len;      /* +0x420: optional recipe payload bytes */
    volatile char     payload[2048];    /* +0x424: host->camera recipe text */
} lantern_cmd_page_t;

_Static_assert(sizeof(lantern_status_page_t) == 152, "status page layout mismatch (update rig.py/rigd.py)");
_Static_assert(sizeof(lantern_status_page_t) <= LANTERN_STATUS_SIZE, "status page > 256B");
_Static_assert(sizeof(lantern_cmd_page_t) <= LANTERN_CMD_SIZE, "cmd page > 3840B");

#endif /* LANTERN_MEM_H */
