; Cel shading: 4 light bands from N.L, colour blended by lump height, white rim.
; c0 = light direction    c1 = (0.0, 0.4, 0.8) band thresholds
; c2 = (0.2, 0.4, 0, 1)   band step / base level / - / one
; c3 = (0.75, 0.5, 0, 0)  rim threshold / rim brightness
; c4 = colour in the valleys    c5 = colour on the crests
.fs
dp3 r0.x, v1, v1
rsq r0.x, r0.x
mul r1.xyz, v1, r0.x
dp3 r2.x, r1, c0
sge r3.x, r2.x, c1.x
sge r3.y, r2.x, c1.y
sge r3.z, r2.x, c1.z
add r3.x, r3.x, r3.y
add r3.x, r3.x, r3.z          ; band index 0..3
mad r3.x, r3.x, c2.x, c2.y
add r4.xyz, c5, -c4
mad r4.xyz, r4, v2.x, c4
mul r4.xyz, r4, r3.x
add r5.x, c2.w, -|r1.z|       ; rim = 1 - |N.z|
sge r5.x, r5.x, c3.x
mad_sat o0.xyz, c3.y, r5.x, r4
mov o0.w, c2.w
