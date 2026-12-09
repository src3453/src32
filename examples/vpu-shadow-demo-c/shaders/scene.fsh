; Scene fragment shader: project the fragment into the light's view, reconstruct
; the stored occluder depth from three bytes, and do a 2x2 PCF comparison.
; c0  = (0.5, 1.0, 0.0, 0.0)          c1  = (+o, +o, 0, 0)
; c2  = (1/65025, 0, 0, 1.0)          c3  = (bias, 0.25, 0, 0)
; c4  = light direction (world)       c5  = (ambient, diffuse, 0, 1)
; c6  = (0.5, 0.5, 0.15, 1.0)         c7  = (0.65, 0.35, 0, 0)
; c8  = (0.01, 0, 0, 0)               c9  = (-o, +o, 0, 0)
; c10 = (+o, -o, 0, 0)
.fs
rcp r0.x, v2.w
mul r0.xyz, v2, r0.x           ; light NDC
mad r1.x, r0.x, c0.x, c0.x     ; s = 0.5 * x + 0.5
mad r1.y, -r0.y, c0.x, c0.x    ; t = 0.5 - 0.5 * y
mov r1.z, r0.z                 ; fragment depth in light space

; --- 2x2 percentage-closer filter ------------------------------------------
add r2.xy, r1, -c1
tex r3, r2, s0
dp4 r3.x, r3, c2               ; stored occluder depth
add r3.x, r3.x, c3.x           ; + bias
add r3.x, r3.x, -r1.z          ; stored + bias - d
sge r4.x, r3.x, c0.z
add r10.x, r4.x, r10.x

add r2.xy, r1, c1
tex r3, r2, s0
dp4 r3.x, r3, c2
add r3.x, r3.x, c3.x
add r3.x, r3.x, -r1.z
sge r4.x, r3.x, c0.z
add r10.x, r4.x, r10.x

add r2.xy, r1, c9
tex r3, r2, s0
dp4 r3.x, r3, c2
add r3.x, r3.x, c3.x
add r3.x, r3.x, -r1.z
sge r4.x, r3.x, c0.z
add r10.x, r4.x, r10.x

add r2.xy, r1, c10
tex r3, r2, s0
dp4 r3.x, r3, c2
add r3.x, r3.x, c3.x
add r3.x, r3.x, -r1.z
sge r4.x, r3.x, c0.z
add r10.x, r4.x, r10.x
mul r10.x, r10.x, c3.y         ; lit fraction of the four taps
mad r10.x, r10.x, c7.x, c7.y   ; 0.35 (shadow) .. 1.0 (lit)

; --- Lambert lighting and material colour ----------------------------------
dp3 r6.x, v1, v1
rsq r6.x, r6.x
mul r7.xyz, v1, r6.x
dp3 r7.x, r7, c4
max r7.x, r7.x, c0.z
mad r7.x, r7.x, c5.y, c5.x     ; ambient + diffuse * N.L
mul r7.x, r7.x, r10.x
mul r9.xyz, v4, r7.x
mov o0.w, v4.w

; --- 2-unit checker board on the ground only --------------------------------
mul r8.x, v3.x, c6.x
mul r8.y, v3.z, c6.x
flr r8.x, r8.x
flr r8.y, r8.y
add r8.x, r8.x, r8.y
mul r8.x, r8.x, c0.x
frc r8.x, r8.x
sge r8.x, r8.x, c0.x           ; odd cell = 1
mad r8.x, r8.x, -c6.z, c6.w    ; 1.0 or 0.85
slt r8.y, |v3.y|, c8.x         ; 1 on the plane y = 0
add r8.z, r8.x, -c0.y
mul r8.z, r8.z, r8.y
add r8.x, r8.z, c0.y
mul o0.xyz, r9, r8.x
