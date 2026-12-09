; HDR card: an RGBA16F texture (values below 0 and above 1 are preserved)
; sampled with TEX, tone-mapped with an H-flag MUL, then finished in the v2.1
; 8-bit colour path (PK8 / TEX8 / MUL8 / ADD8 / UP8). UP8 writes the exact
; RGBA8 back to o0, which RGB888 stores without quantisation.
;
; c20 = (0.5, 0.5, 0.25, 0)   centre and squared radius in UV space
; c21 = (exposure, 0, 0, 0)   c22 = RGBA8 to add after the multiply
.fs
add r0.xy, v1, -c20
dp3 r0.x, r0, r0
add r0.x, c20.z, -r0.x        ; radius^2 - distance^2
kil r0.x                      ; keep the round area only
tex r1, v1, s0                ; RGBA16F, bilinear
mul.h r1, |r1|, c21.x         ; H flag: half-rounded tone mapping
pk8 r2, r1                    ; saturating RGBA8
tex8 r3, v1, s1               ; palette tint, still RGBA8
mul8 r4, r2, r3
add8 r5, r4, c22
up8 o0, r5
