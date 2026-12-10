#ifndef CPT32_VPU_H
#define CPT32_VPU_H
#include <cpt32/mmio.h>
#include <stdint.h>

#define VPU_FIFO_DATA 0x8003002Cu
#define VPU_STATUS 0x80030004u
#define VPU_MATRIX_MODEL 0u
#define VPU_MATRIX_VIEW 1u
#define VPU_MATRIX_PROJECTION 2u
#define VPU_SHADE_NONE 0u
#define VPU_SHADE_FLAT 1u
#define VPU_SHADE_GOURAUD 2u
#define VPU_MODEL_UPLOAD 0x1Au
#define VPU_DRAW_MODEL 0x1Bu

/* VPU v2 (doc/spec_VPU.md §11). CAPS/LIMITS は読み取り専用のレジスタ。 */
#define VPU_CAPS 0x80030020u
#define VPU_LIMITS 0x80030024u
#define VPU_CAPS_SHADER 0x01u
#define VPU_CAPS_BLEND 0x02u
#define VPU_CAPS_FS_FP16 0x04u
#define VPU_CAPS_FP16 0x04u
#define VPU_CAPS_FILTER 0x08u
#define VPU_CAPS_CUBE 0x10u
#define VPU_CAPS_VRAM_TEXTURE 0x20u
#define VPU_CAPS_RGB888 0x40u
#define VPU_CAPS_FP16_OP 0x80u
#define VPU_CAPS_PACKED_FP16 0x100u
#define VPU_CAPS_COLOR8 0x200u
#define VPU_CAPS_RGBA16F 0x400u
#define VPU_CAPS_RGBA32F 0x800u
#define VPU_CAPS_VSI2 0x1000u
#define VPU_SHADER_UPLOAD 0x20u
#define VPU_SET_SHADER 0x21u
#define VPU_SET_CONST 0x22u
#define VPU_SET_ATTR_LAYOUT 0x23u
#define VPU_SET_SAMPLER 0x24u
#define VPU_DRAW_V2 0x25u
#define VPU_SET_TEXTURE 0x26u
#define VPU_SET_BLEND 0x27u
#define VPU_NO_ID 0xFFFFFFFFu
#define VPU_STAGE_VS 0u
#define VPU_STAGE_FS 1u
#define VPU_STAGE_FS_FP16 0x11u
/* stage word に OR すると VSIv2（分岐とループ、doc/spec_VPU.md §11.14） */
#define VPU_STAGE_VSI2 0x100u
/* SET_ATTR_LAYOUT の format: 型 | 成分数 << 4 */
#define VPU_ATTR_F32(n) (0u | (uint32_t)(n) << 4)
#define VPU_ATTR_U8N(n) (1u | (uint32_t)(n) << 4)
#define VPU_ATTR_S16N(n) (2u | (uint32_t)(n) << 4)
#define VPU_ATTR_U16(n) (3u | (uint32_t)(n) << 4)
#define VPU_TOPOLOGY_LIST 0u
#define VPU_TOPOLOGY_STRIP 1u
#define VPU_TOPOLOGY_FAN 2u
#define VPU_TOPOLOGY_INDEX32 0x100u
/* SET_TEXTURE の format */
#define VPU_TEXTURE_RGBA4444 0u
#define VPU_TEXTURE_RGBA8888 1u
#define VPU_TEXTURE_RGBA16F 2u
#define VPU_TEXTURE_RGBA32F 3u
#define VPU_TEXTURE_CUBE 0x100u
/* SET_STATE 7: カラー出力の精度（0 = RGB555、1 = RGB888） */
#define VPU_STATE_COLOR_DEPTH 7u
#define VPU_COLOR_RGB555 0u
#define VPU_COLOR_RGB888 1u
/* SET_SAMPLER の mode */
#define VPU_WRAP_REPEAT 0u
#define VPU_WRAP_CLAMP 1u
#define VPU_WRAP_MIRROR 2u
#define VPU_SAMPLER_WRAP(u, v) ((uint32_t)(u) | (uint32_t)(v) << 2)
#define VPU_SAMPLER_MAG_LINEAR 0x10u
#define VPU_SAMPLER_MIN_LINEAR 0x20u
#define VPU_SAMPLER_MIP_NEAREST 0x40u
#define VPU_SAMPLER_MIP_LINEAR 0x80u
#define VPU_SAMPLER_LOD_BIAS(q4) (((uint32_t)(q4) & 0xFFu) << 8)
/* SET_BLEND の equation: src | dst << 4 | op << 8 */
#define VPU_BLEND_ZERO 0u
#define VPU_BLEND_ONE 1u
#define VPU_BLEND_SRC_COLOR 2u
#define VPU_BLEND_ONE_MINUS_SRC_COLOR 3u
#define VPU_BLEND_DST_COLOR 4u
#define VPU_BLEND_ONE_MINUS_DST_COLOR 5u
#define VPU_BLEND_SRC_ALPHA 6u
#define VPU_BLEND_ONE_MINUS_SRC_ALPHA 7u
#define VPU_BLEND_DST_ALPHA 8u
#define VPU_BLEND_ONE_MINUS_DST_ALPHA 9u
#define VPU_BLEND_CONSTANT_COLOR 10u
#define VPU_BLEND_ONE_MINUS_CONSTANT_COLOR 11u
#define VPU_BLEND_CONSTANT_ALPHA 12u
#define VPU_BLEND_ONE_MINUS_CONSTANT_ALPHA 13u
#define VPU_BLEND_SRC_ALPHA_SATURATE 14u
#define VPU_BLEND_ADD 0u
#define VPU_BLEND_SUBTRACT 1u
#define VPU_BLEND_REVERSE_SUBTRACT 2u
#define VPU_BLEND_MIN 3u
#define VPU_BLEND_MAX 4u
#define VPU_BLEND_EQUATION(src, dst, op) \
    ((uint32_t)(src) | (uint32_t)(dst) << 4 | (uint32_t)(op) << 8)

/* FIFOに空きができるまで待ち、32-bitワードを1つ送信します。 */
void vpu_emit(uint32_t word);
/* VPUの処理中ビットがクリアされるまで待ちます。 */
void vpu_wait_idle(void);
/* opcodeの下位8 bitとpayload長の下位24 bitからコマンドワードを作ります。 */
uint32_t vpu_command_word(uint32_t opcode, uint32_t payload_words);
/* flagsで指定したカラー・深度バッファのクリアコマンドを送信します。 */
void vpu_clear(uint32_t flags, uint32_t rgba, uint32_t depth);
/* 指定したVPU状態IDに値を設定します。 */
void vpu_set_state(uint32_t state_id, uint32_t value);
/* 固定機能ライティングの有効・無効を設定します。 */
void vpu_set_lighting(uint32_t enabled);
/* カラー出力の精度を設定します（VPU_COLOR_RGB555 / VPU_COLOR_RGB888）。 */
void vpu_set_color_depth(uint32_t rgb888);
/* 行優先のbinary32ビット列16ワードで指定行列を設定します。 */
void vpu_set_matrix(uint32_t matrix_id, const uint32_t *matrix_words);
/* 指定行列を4×4の単位行列に設定します。 */
void vpu_set_identity_matrix(uint32_t matrix_id);
/* 指定ライトの有効状態と、色・位置のbinary32ビット列15ワードを設定します。 */
void vpu_set_light(uint32_t index, uint32_t enabled,
                   const uint32_t *light_words);
/* 2画素を1ワードに詰めたテクスチャを登録します（配列長は(width*height+1)/2）。 */
void vpu_upload_texture(uint32_t texture_id, uint32_t width, uint32_t height,
                        const uint32_t *packed_pixels);
/* 位置・UV・色の計18ワードから、指定テクスチャの三角形を描画します。 */
void vpu_draw_textured_triangle(uint32_t texture_id, uint32_t shading_mode,
                                const uint32_t *vertex_words);
/* 位置・法線・UV・色の計27ワードから、照明対応のテクスチャ三角形を描画します。 */
void vpu_draw_textured_lit_triangle(uint32_t texture_id, uint32_t shading_mode,
                                    const uint32_t *vertex_words);
/* 三角形ごとに28ワードのレコードを持つモデルを登録します。 */
void vpu_upload_model(uint32_t model_id, uint32_t triangle_count,
                      const uint32_t *record_words);
/* 登録済みモデルを指定シェーディング方式で描画します。 */
void vpu_draw_model(uint32_t model_id, uint32_t shading_mode);
/* 位置・色の計12ワードから、行列変換付き三角形を描画します。 */
void vpu_draw_tl_triangle(const uint32_t *vertex_words);
/* カラー基底・Z基底・幅・高さ・各strideの6ワードで描画先を設定します。 */
void vpu_set_target(const uint32_t *target_words);
#endif
