; Procedural plasma: no texture, only frc / mad / abs on the screen position (v0.xy).
; c10 = (kx, ky, kxy, kr)  spatial frequencies per pixel
; c11 = (p0, p1, p2, p3)   phases (animated every frame)
; c12 = (cx, cy, 0, 0)     centre of the radial wave
; c13 = 0
; c14 = (2, -1, 0.25, 1)
.fs
mul r0.xy, v0, c10
add r0.xy, r0, c11
add r1.x, v0.x, v0.y
mad r0.z, r1.x, c10.z, c11.z
add r1.xy, v0, -c12
mov r1.zw, c13
dp3 r2.x, r1, r1
mad r0.w, r2.x, c10.w, c11.w
frc r0, r0
mad r0, r0, c14.x, c14.y      ; 2f - 1 : triangle wave input
add r1.x, |r0.x|, |r0.y|
add r1.y, |r0.y|, |r0.z|
add r1.z, |r0.z|, |r0.w|
mul r2.xyz, r1, r1            ; contrast
mul o0.xyz, r2, c14.z
mov o0.w, c14.w
