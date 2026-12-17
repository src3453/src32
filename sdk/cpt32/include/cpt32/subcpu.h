#ifndef CPT32_SUBCPU_H
#define CPT32_SUBCPU_H
#include <cpt32/mmio.h>
#include <stdint.h>
/* サブCPUのメイン側レジスタ（doc/spec_SubCPU.md §7）。
 * 使う前に bmc_has_subcpu() で有無を確かめてください。無い構成では未割り当て領域です。 */
#define SUBCPU_BASE 0x80070000u
#define SUBCPU_ID (SUBCPU_BASE + 0x000u)
#define SUBCPU_CONTROL (SUBCPU_BASE + 0x004u) /* bit 0: RUN */
#define SUBCPU_STATUS (SUBCPU_BASE + 0x008u)  /* bit 0 RUNNING, 1 SLEEPING, 2 BUS_ERROR(W1C) */
#define SUBCPU_FAULT_ADDR (SUBCPU_BASE + 0x00Cu)
#define SUBCPU_DOORBELL (SUBCPU_BASE + 0x010u) /* bit n: サブ側のIRQ 8+n */
#define SUBCPU_S2M_STATUS (SUBCPU_BASE + 0x014u)
#define SUBCPU_S2M_ACK (SUBCPU_BASE + 0x018u)
#define SUBCPU_S2M_IRQ_ENABLE (SUBCPU_BASE + 0x01Cu)
#define SUBCPU_M2S(n) (SUBCPU_BASE + 0x020u + 4u * (n))
#define SUBCPU_S2M(n) (SUBCPU_BASE + 0x040u + 4u * (n))
#define SUBCPU_WINDOW(n) (SUBCPU_BASE + 0x100u + 16u * (n)) /* SUB_BASE, BUS_BASE, SIZE, FLAGS */
#define SUBCPU_SRAM_SIZE (SUBCPU_BASE + 0x200u)
#define SUBCPU_CLOCK_HZ (SUBCPU_BASE + 0x204u)
#define SUBCPU_WINDOW_COUNT (SUBCPU_BASE + 0x208u)
/* 専用SRAM（64 KiB）のメイン側の窓。 */
#define SUBCPU_SRAM_BASE 0x80080000u
#define SUBCPU_ID_VALUE 0x53554201u
#define SUBCPU_WINDOW_R 1u
#define SUBCPU_WINDOW_W 2u
#endif
