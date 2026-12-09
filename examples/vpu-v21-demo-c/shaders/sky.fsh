; Sky gradient made with v2.1 packed FP16.
;
; t = y / 240 is packed into both halves of every word, then two RGBA colours
; are packed with PKH and interpolated with PMUL/PMAD in half precision:
;   c = zenith * (1 - t) + horizon * t
; UPH0/UPH1 unpack the two blended colours back to binary32. One word carries
; two colour channels, so the whole RGBA lerp runs on 8 halves at a time.
;
; The sun glow is ordinary binary32; _sat clamps the final colour.
; c0 = (0.5, 1/240, 0, 0)      c1 = packed -1.0 halves   c2 = packed 1.0 halves
; c3 = zenith RGBA            c4 = horizon RGBA
; c5 = sun centre (pixels)    c6 = (1/radius^2, 0, 0, 0)
; c7 = (1.0, 0.0, 0, 0)       c8 = sun colour           c9 = (1, 0, 0, 0)
.fs
mul r0.x, v0.y, c0.y          ; t
pkh r1, r0.x, r0.x            ; (t, t) in every word
pmad r2, r1, c1, c2           ; (1 - t) in every word
pkh r3, c3, c4                ; zenith in x/y, horizon in z/w
pmul r4, r3, r2               ; zenith * (1 - t), horizon * (1 - t)
pmul r5, r3, r1               ; zenith * t, horizon * t
uph0 r6, r4                   ; zenith blend, back to binary32
uph1 r7, r5                   ; horizon blend
add r6.xyz, r6, r7            ; c = zenith * (1 - t) + horizon * t
add r8.xy, v0, -c5            ; sun distance
dp3 r8.x, r8, r8
mul r8.x, r8.x, c6.x
add r8.x, c7.x, -r8.x
max r8.x, r8.x, c7.y
mul r8.x, r8.x, r8.x          ; quadratic falloff
mad_sat o0.xyz, r8.x, c8, r6
mov o0.w, c9.x
