; Split the interpolated light-space depth into an 8-bit high part and a
; fractional low part. The colour target quantizes RGB to 5 bits (with a Bayer
; dither) but leaves alpha exact, so alpha carries the high byte and R carries
; the fraction. The main pass rebuilds depth = alpha + R / 65025.
; c20 = (255, 1/255, 0, 0).
.fs
mul r0.x, v0.z, c20.x          ; t = depth * 255
flr r1.x, r0.x                 ; high byte
add r0.y, r0.x, -r1.x          ; fraction (0..1)
mov o0.x, r0.y                 ; 5-bit fine part
mov o0.y, c20.z
mov o0.z, c20.z
mul o0.w, r1.x, c20.y          ; exact 8-bit high part
