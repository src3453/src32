#ifndef CPT32_BMC_H
#define CPT32_BMC_H
#include <cpt32/mmio.h>
#include <stdint.h>
/* BMC MMIO (doc/spec_BMC_DMAC.md §1.4). */
#define BMC_BASE 0x80060000u
#define BMC_ID (BMC_BASE + 0x000u)
#define BMC_MAIN_RAM_SIZE (BMC_BASE + 0x080u)
#define BMC_VRAM_SIZE (BMC_BASE + 0x084u)
#define BMC_PCMRAM_SIZE (BMC_BASE + 0x088u)
/* 実装されている機能。bit 0: サブCPU（doc/spec_SubCPU.md）。旧BMCでは0。 */
#define BMC_FEATURES (BMC_BASE + 0x08Cu)
#define BMC_FEATURE_SUBCPU 0x1u
/* システムクロックの周波数（Hz）。旧BMCでは0。 */
#define BMC_SYSTEM_CLOCK (BMC_BASE + 0x090u)
#define BMC_SYSTEM_CLOCK_DEFAULT 48000000u
/* 実装されているMain RAMのbyte数を返します。0は未報告（古いハードウェア）。 */
#define bmc_main_ram_bytes() CPT32_MMIO32(BMC_MAIN_RAM_SIZE)
/* 実装されているVRAMのbyte数を返します。0は未報告。 */
#define bmc_vram_bytes() CPT32_MMIO32(BMC_VRAM_SIZE)
/* 実装されているPCMRAMのbyte数を返します。0は未報告。 */
#define bmc_pcmram_bytes() CPT32_MMIO32(BMC_PCMRAM_SIZE)
/* サブCPUが実装されていれば0以外を返します。 */
#define bmc_has_subcpu() ((CPT32_MMIO32(BMC_FEATURES) & BMC_FEATURE_SUBCPU) != 0u)
/* システムクロックの周波数をHzで返します。PeCタイマとCPUサイクルの基準です。
 * 未報告（0）のハードウェアでは48 MHzを返します。 */
static inline uint32_t bmc_system_clock_hz(void) {
  uint32_t hz = CPT32_MMIO32(BMC_SYSTEM_CLOCK);
  return hz ? hz : BMC_SYSTEM_CLOCK_DEFAULT;
}
#endif
