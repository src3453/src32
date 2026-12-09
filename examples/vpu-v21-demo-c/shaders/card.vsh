; Rotating card. The program runs in v2.1 VS FP16 mode (stage word precision 1),
; so every source read and result is rounded to binary16; the pipeline's
; interpolation and depth stay binary32.
; c10 = (cos, sin, size, 0)   c11 = (0, 0, depth z, 1)   c12 = (0.5, 0.5, 0, 0)
.vs fp16
mul r0.x, v0.x, c10.x
mad r0.x, v0.y, -c10.y, r0.x   ; x' = x cos - y sin
mul r0.y, v0.x, c10.y
mad r0.y, v0.y, c10.x, r0.y    ; y' = x sin + y cos
mul r0.xy, r0, c10.z
mov r0.zw, c11
mov o0, r0
mad o1.xy, v0, c12.x, c12.x    ; uv = v0 * 0.5 + 0.5
