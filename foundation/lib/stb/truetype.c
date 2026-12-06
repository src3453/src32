#include <math.h>
#include <stddef.h>
/* The default STBTT_ifloor/iceil are casts of floor/ceil: they use libm.c. */
#include "stb_rect_pack.h" /* declarations: truetype packs with rect_pack.c */
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
