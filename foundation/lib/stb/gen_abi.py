"""Generate the libstb ABI files from the vendored stb prototypes.

    python gen_abi.py

writes stb.exports (WAL "stb"), wrappers.c (library side) and
../../include/foundation/libstb_abi.h (client side). Run it after changing a
list below or updating vendor/; tests/stb checks the files are up to date.

Call ABI 1 (doc/spec_WAX_v3.md §6) cannot pass float, char, a struct by value
or a callback. A function with only integers and pointers is exported under its
own name. One with float/char arguments or a float/struct result is exported as
cpt_<name> with bits and pointers, and the header maps <name> to an inline
function that converts.
"""
from pathlib import Path
import re

HERE = Path(__file__).resolve().parent
VENDOR = HERE / "vendor"
EXPORTS = HERE / "stb.exports"
WRAPPERS = HERE / "wrappers.c"
HEADER = HERE.parents[1] / "include/foundation/libstb_abi.h"

# header file -> public functions
FUNCTIONS = {
    "stb_image.h": """
        stbi_load_from_memory stbi_load_16_from_memory stbi_loadf_from_memory stbi_load_gif_from_memory
        stbi_info_from_memory stbi_info2_from_memory stbi_is_16_bit_from_memory stbi_is_hdr_from_memory
        stbi_failure_reason stbi_image_free stbi_set_flip_vertically_on_load stbi_set_unpremultiply_on_load
        stbi_convert_iphone_png_to_rgb stbi_hdr_to_ldr_gamma stbi_hdr_to_ldr_scale stbi_ldr_to_hdr_gamma
        stbi_ldr_to_hdr_scale stbi_zlib_decode_malloc stbi_zlib_decode_malloc_guesssize
        stbi_zlib_decode_malloc_guesssize_headerflag stbi_zlib_decode_buffer stbi_zlib_decode_noheader_malloc
        stbi_zlib_decode_noheader_buffer""",
    "stb_image_write.h": "stbi_flip_vertically_on_write",
    "stb_rect_pack.h": "stbrp_pack_rects stbrp_init_target stbrp_setup_allow_out_of_mem stbrp_setup_heuristic",
    "stb_truetype.h": """
        stbtt_BakeFontBitmap stbtt_GetBakedQuad stbtt_GetScaledFontVMetrics stbtt_PackBegin stbtt_PackEnd
        stbtt_PackFontRange stbtt_PackFontRanges stbtt_PackSetOversampling stbtt_PackSetSkipMissingCodepoints
        stbtt_GetPackedQuad stbtt_PackFontRangesGatherRects stbtt_PackFontRangesPackRects
        stbtt_PackFontRangesRenderIntoRects stbtt_GetNumberOfFonts stbtt_GetFontOffsetForIndex stbtt_InitFont
        stbtt_FindGlyphIndex stbtt_ScaleForPixelHeight stbtt_ScaleForPixelWidth stbtt_ScaleForMappingEmToPixels
        stbtt_GetFontVMetrics stbtt_GetFontHMetrics stbtt_GetFontVMetricsOS2 stbtt_GetFontBoundingBox
        stbtt_GetFontUnderlineMetrics stbtt_GetCodepointHMetrics stbtt_GetCodepointKernAdvance
        stbtt_GetCodepointBox stbtt_GetGlyphHMetrics stbtt_GetGlyphVMetrics stbtt_GetGlyphKernAdvance
        stbtt_GetGlyphBox stbtt_GetKerningTableLength stbtt_GetKerningTable stbtt_IsGlyphEmpty
        stbtt_GetCodepointShape stbtt_GetGlyphShape stbtt_FreeShape stbtt_FindSVGDoc stbtt_GetCodepointSVG
        stbtt_GetGlyphSVG stbtt_FreeBitmap stbtt_GetCodepointBitmap stbtt_GetCodepointBitmapSubpixel
        stbtt_MakeCodepointBitmap stbtt_MakeCodepointBitmapSubpixel stbtt_MakeCodepointBitmapSubpixelPrefilter
        stbtt_GetCodepointBitmapBox stbtt_GetCodepointBitmapBoxSubpixel stbtt_GetGlyphBitmap
        stbtt_GetGlyphBitmapSubpixel stbtt_MakeGlyphBitmap stbtt_MakeGlyphBitmapSubpixel
        stbtt_MakeGlyphBitmapSubpixelPrefilter stbtt_GetGlyphBitmapBox stbtt_GetGlyphBitmapBoxSubpixel
        stbtt_Rasterize stbtt_FreeSDF stbtt_GetGlyphSDF stbtt_GetCodepointSDF stbtt_FindMatchingFont
        stbtt_CompareUTF8toUTF16_bigendian stbtt_GetFontNameString stbtt_GetFontNameDefault""",
    "stb_image_resize2.h": "stbir_resize_uint8_srgb stbir_resize_uint8_linear stbir_resize_float_linear stbir_resize",
    "stb_sprintf.h": "stbsp_vsprintf stbsp_vsnprintf stbsp_set_separators",
    "stb_perlin.h": """
        stb_perlin_noise3 stb_perlin_noise3_seed stb_perlin_noise3_wrap_nonpow2 stb_perlin_noise3_derivatives
        stb_perlin_ridge_noise3 stb_perlin_fbm_noise3 stb_perlin_turbulence_noise3""",
    "stb_dxt.h": "stb_compress_dxt_block stb_compress_bc4_block stb_compress_bc5_block",
    "stb_easy_font.h": "stb_easy_font_spacing stb_easy_font_print stb_easy_font_width stb_easy_font_height",
    "stb_vorbis.c": """
        stb_vorbis_get_info stb_vorbis_get_comment stb_vorbis_get_error stb_vorbis_close
        stb_vorbis_get_sample_offset stb_vorbis_get_sample_offset64 stb_vorbis_get_playback_sample_offset
        stb_vorbis_get_playback_sample_offset64 stb_vorbis_get_file_offset stb_vorbis_open_pushdata
        stb_vorbis_decode_frame_pushdata stb_vorbis_flush_pushdata stb_vorbis_decode_memory
        stb_vorbis_open_memory stb_vorbis_seek_frame stb_vorbis_seek_frame64 stb_vorbis_seek stb_vorbis_seek64
        stb_vorbis_seek_start stb_vorbis_stream_length_in_samples stb_vorbis_stream_length_in_samples64
        stb_vorbis_stream_length_in_seconds stb_vorbis_get_frame_float stb_vorbis_get_frame_short_interleaved
        stb_vorbis_get_frame_short stb_vorbis_get_samples_float_interleaved stb_vorbis_get_samples_float
        stb_vorbis_get_samples_short_interleaved stb_vorbis_get_samples_short""",
}
# stb_easy_font.h is all static: the client has no declaration to redirect.
STATIC_HEADERS = {"stb_easy_font.h"}
# Not generated from a prototype (extra.c, and the objects of stb_image_write).
FIXED_EXPORTS = """cpt_stb_malloc fn(u32)->ptr
cpt_stb_free fn(ptr)->void
cpt_stbi_write_bmp_to_mem fn(i32,i32,i32,ptr,ptr)->ptr
cpt_stbi_write_tga_to_mem fn(i32,i32,i32,ptr,ptr)->ptr
cpt_stbi_write_jpg_to_mem fn(i32,i32,i32,ptr,i32,ptr)->ptr
cpt_stbi_write_hdr_to_mem fn(i32,i32,i32,ptr,ptr)->ptr
stbi_zlib_compress fn(ptr,i32,ptr,i32)->ptr
stbi_write_png_to_mem fn(ptr,i32,i32,i32,i32,ptr)->ptr
stbi_write_png_compression_level object
stbi_write_tga_with_rle object
stbi_write_force_png_filter object
"""

STRUCTS = {"stbi_info_res", "stb_vorbis_info", "stb_vorbis_comment"}
INTEGERS = {
    "void": "void", "int": "i32", "unsigned": "u32", "unsigned int": "u32", "size_t": "u32", "ptrdiff_t": "i32",
    "stbir_int64": "i64", "stb_vorbis_int64": "i64", "va_list": "ptr", "stbir_pixel_layout": "i32",
    "stbir_datatype": "i32", "stbir_edge": "i32", "stbir_filter": "i32",
}
SMALL = {"char": "i32", "unsigned char": "u32"}


def clean(path):
    text = (VENDOR / path).read_text(encoding="utf-8", errors="replace")
    text = re.sub(r"/\*.*?\*/|//[^\n]*", " ", text, flags=re.S)
    return re.sub(r"STB_SPRINTF_DECORATE\((\w+)\)", r"stbsp_\1", text)


def prototype(text, path, name):
    """(return type, [(parameter type, name, declaration)]) of the first declaration of name."""
    end = r"\{" if path in STATIC_HEADERS else r"(?:STBSP__ATTRIBUTE_FORMAT\([^)]*\)\s*)?;"
    match = re.search(r"^[ \t]*([A-Za-z_][\w \t\*]*?)\s*\b" + name + r"\s*\(([^;{}()]*)\)\s*" + end, text, re.M)
    if not match:
        raise ValueError(f"{path}: no declaration of {name}")
    words = [w for w in match[1].replace("*", " * ").split()
             if w not in ("extern", "static") and not re.fullmatch(r"STB\w*(DEF|DEC|_DEF)\w*", w)]
    result = " ".join(words)
    params = []
    for declaration in (" ".join(p.split()) for p in match[2].split(",")):
        if not declaration or declaration == "void":
            continue
        split = re.fullmatch(r"(.*?)\b(\w+)\s*((?:\[\w*\])*)", declaration)
        if not split:
            raise ValueError(f"{path}: {name}: cannot read parameter {declaration!r}")
        kind = " ".join(w for w in split[1].split() if w != "const")
        if split[3]:
            kind += " *"
        params.append((kind, split[2], declaration))
    return result, params


def abi_type(kind):
    if "*" in kind:
        return "ptr"
    if kind == "float":
        return "u32"
    if kind in SMALL:
        return SMALL[kind]
    if kind in INTEGERS:
        return INTEGERS[kind]
    raise ValueError(f"no ABI type for {kind!r}")


C_TYPES = {"i32": "int32_t", "u32": "uint32_t", "i64": "int64_t"}


def generate():
    exports, library, client, redirects = [], [], [], []
    for path, names in FUNCTIONS.items():
        text = clean(path)
        for name in names.split():
            result, params = prototype(text, path, name)
            struct = result in STRUCTS
            wrapped = (struct or result == "float" or path in STATIC_HEADERS
                       or any(kind == "float" or kind in SMALL for kind, _, _ in params))
            returns = "void" if struct else abi_type(result)
            arguments = (["ptr"] if struct else []) + [abi_type(kind) for kind, _, _ in params]
            symbol = "cpt_" + name if wrapped else name
            exports.append(f"{symbol} fn({','.join(arguments)})->{returns}")
            if not wrapped:
                continue
            raw_params, calls, passes = [], [], []
            if struct:
                raw_params.append(f"{result} *cpt_result")
            for kind, param, declaration in params:
                if kind == "float":
                    raw_params.append(f"uint32_t {param}")
                    calls.append(f"cpt_stb_float({param})")
                    passes.append(f"cpt_stb_bits({param})")
                elif kind in SMALL:
                    raw_params.append(f"{C_TYPES[SMALL[kind]]} {param}")
                    calls.append(f"({kind}){param}")
                    passes.append(f"({C_TYPES[SMALL[kind]]}){param}")
                else:
                    raw_params.append(declaration)
                    calls.append(param)
                    passes.append(param)
            raw_result = "void" if struct else "uint32_t" if result == "float" else result
            signature = f"{raw_result} {symbol}({', '.join(raw_params) or 'void'})"
            call = f"{name}({', '.join(calls)})"
            if struct:
                body = f"*cpt_result = {call};"
            elif result == "float":
                body = f"return cpt_stb_bits({call});"
            else:
                body = f"{'' if result == 'void' else 'return '}{call};"
            library.append(f"{signature} {{\n    {body}\n}}")

            inline = name if path in STATIC_HEADERS else "cpt_inline_" + name
            declarations = ", ".join(d for _, _, d in params) or "void"
            raw_call = f"{symbol}({', '.join(passes)})"
            if struct:
                raw_call = f"{symbol}({', '.join(['&cpt_result', *passes])})"
                body = f"{result} cpt_result;\n    {raw_call};\n    return cpt_result;"
            elif result == "float":
                body = f"return cpt_stb_float({raw_call});"
            else:
                body = f"{'' if result == 'void' else 'return '}{raw_call};"
            client.append(f"{signature};\nstatic inline {result} {inline}({declarations}) {{\n    {body}\n}}")
            if path not in STATIC_HEADERS:
                redirects.append(f"#define {name} {inline}")

    note = "Generated by foundation/lib/stb/gen_abi.py; do not edit."
    bits = """static inline uint32_t cpt_stb_bits(float value) {
    union { float f; uint32_t u; } both;
    both.f = value;
    return both.u;
}
static inline float cpt_stb_float(uint32_t value) {
    union { float f; uint32_t u; } both;
    both.u = value;
    return both.f;
}"""
    files = {
        EXPORTS: f"# WAL \"stb\" ABI 1.0. {note}\n" + FIXED_EXPORTS + "\n".join(exports) + "\n",
        WRAPPERS: "\n".join([
            f"/* {note}",
            " * The exports whose arguments or results call ABI 1 cannot carry. */",
            "#include <stdarg.h>", "#include <stddef.h>", "#include <stdint.h>",
            "#define STBI_NO_STDIO", '#include "stb_image.h"', '#include "stb_rect_pack.h"',
            '#include "stb_truetype.h"', '#include "stb_sprintf.h"', '#include "stb_perlin.h"',
            "#define STB_VORBIS_HEADER_ONLY", "#define STB_VORBIS_NO_STDIO", '#include "stb_vorbis.c"',
            '#include "stb_easy_font.h"', "", bits, "", "\n\n".join(library), ""]),
        HEADER: "\n".join([
            f"/* {note}", " * Included by <foundation/libstb.h> after the stb declarations. */",
            "#ifndef FOUNDATION_LIBSTB_ABI_H", "#define FOUNDATION_LIBSTB_ABI_H", "",
            bits, "", "\n\n".join(client), "", "\n".join(redirects), "#endif", ""]),
    }
    return files


if __name__ == "__main__":
    for target, content in generate().items():
        target.write_text(content, encoding="utf-8", newline="\n")
        print(target)
