; Glow falling off towards the ribbon edges, tinted by c20, meant for additive blending.
; c20 = colour    c21 = (1, 0, 0, 0)
.fs
add r0.x, c21.x, -|v1.x|
mul r0.x, r0.x, r0.x
mul o0.xyz, c20, r0.x
mov o0.w, c21.x
