; Full-screen quad: pass the clip position through, with a fixed far depth.
; c0 = (0, 0, 0.99, 1.0): a masked write takes the same components, so z/w
; come from c0.z/c0.w.
.vs
mov o0.xy, v0
mov o0.zw, c0
