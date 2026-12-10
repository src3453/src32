; Mandelbrot, escape time. VSIv2 (loop / brkge, doc/spec_VPU.md §11.14).
; c0 = (x0, y0, step, 0)          c = (x0, y0) + pixel centre * step
; c1 = (0, 1, 4, 1/64)            zero, count step, escape |z|^2, palette texel width
; c2 = (0.5/64, 0.5, 0, 0)        palette texel centre
; s0 = 64 x 1 palette, indexed by the iteration count (0..63)
.fs vsi2
mad r1.xy, v0, c0.z, c0
mov r2, c1.x             ; z = 0
mov r3, c1.x             ; count
loop 63
  mul r4.xy, r2, r2      ; zx^2, zy^2
  add r4.z, r4.x, r4.y
  brkge r4.z, c1.z
  mul r5.x, r2.x, r2.y
  add r4.w, r4.x, -r4.y
  add r2.x, r4.w, r1.x
  add r5.x, r5.x, r5.x
  add r2.y, r5.x, r1.y
  add r3.x, r3.x, c1.y
endloop
mad r6.x, r3.x, c1.w, c2.x
mov r6.y, c2.y
tex o0, r6, s0
