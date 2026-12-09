; Lumpy sphere. The vertex shader inflates each vertex along its normal by a smooth
; travelling wave, then applies the model-view-projection rows supplied in c0..c3.
; c0..c3  MVP rows            c4..c6  rotation rows (for the normal)
; c8.x    wave amplitude      c9 = (1, 2, -1, 3)
; c10     (kx, ky, kz, phase) direction and phase of the wave
.vs
dp3 r1.x, v0, c10
add r1.x, r1.x, c10.w
frc r1.x, r1.x
mad r1.x, r1.x, c9.y, c9.z    ; 2s - 1
mul r1.y, |r1.x|, |r1.x|      ; t^2
mul r1.z, |r1.x|, c9.y
add r1.z, c9.w, -r1.z         ; 3 - 2t
mul r1.x, r1.y, r1.z          ; smoothstep(t): lumps with no creases
mul r2.x, r1.x, c8.x
mad r0.xyz, v1, r2.x, v0
mov r0.w, c9.x
dp4 o0.x, r0, c0
dp4 o0.y, r0, c1
dp4 o0.z, r0, c2
dp4 o0.w, r0, c3
dp3 o1.x, v1, c4
dp3 o1.y, v1, c5
dp3 o1.z, v1, c6
mov o2.x, r1.x                ; lump height for the fragment shader
