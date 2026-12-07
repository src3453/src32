#ifndef FOUNDATION_CON_WIDE_H
#define FOUNDATION_CON_WIDE_H
#include <stdint.h>

/* The wide (2 cell) font of PCG mode 3 (doc/spec_VDP.md, WIDE_FONT_BASE). The
 * glyph of code unit u is at VRAM CON_WIDE_FONT_BASE + u * 32, the layout of the
 * Unifont ROM. Built in: the characters of JIS X 0208 and U+FFFD (generated at
 * build time by boot/wide_font.py). The rest of the BMP is loaded lazily, one block of
 * CON_WIDE_BLOCK_UNITS code units at a time, from CON_WIDE_FILE on the disk when
 * CON_WIDE_DISK is defined (con_wide_disk.c). */
#define CON_WIDE_FONT_BASE 0x00200000u
#define CON_WIDE_VRAM 0x10000000u

#define CON_WIDE_FILE "/lib/unifont.lzb"
#define CON_WIDE_BLOCK_UNITS 1024u

/* 1 if the BMP code unit has a glyph in the wide font (loading its block if needed). */
int con_wide_has(uint32_t unit);
/* Writes the glyphs into VRAM and sets WIDE_FONT_BASE, once. */
void con_wide_install(void);
/* con_wide_disk.c: makes block `block` of the file present in the wide font area; 1 if it is,
 * 0 if the file or the block is unavailable (a block that is bad is not tried again). */
int con_wide_load_block(uint32_t block);

#endif
