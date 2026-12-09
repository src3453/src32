; Wavy ribbon in clip space. Vertex = (x, side) with side = -1 / +1.
; c20 = (frequency, phase, amplitude, half width)
; c21 = (1, 0.5, 0, 1)    c22 = (2, -1, 3, 0)
.vs
mad r0.x, v0.x, c20.x, c20.y
frc r0.x, r0.x
mad r0.x, r0.x, c22.x, c22.y
mul r0.y, |r0.x|, |r0.x|
mul r0.z, |r0.x|, c22.x
add r0.z, c22.z, -r0.z
mul r0.x, r0.y, r0.z          ; smoothstep wave 0..1
add r0.x, r0.x, -c21.y
mul r0.x, r0.x, c20.z
mad o0.y, v0.y, c20.w, r0.x
mov o0.x, v0.x
mov o0.zw, c21
mov o1.x, v0.y
