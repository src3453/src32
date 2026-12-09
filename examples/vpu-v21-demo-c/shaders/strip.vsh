; Bottom strip. x maps to u so the 8x1 palette texture shows one colour per
; eighth of the screen. c0 = (0, 0, far depth, 1), c12.x = 0.5.
.vs
mov o0.xy, v0
mov o0.zw, c0
mad o1.x, v0.x, c12.x, c12.x  ; u = (x + 1) / 2
mov o1.y, c12.x               ; single palette row
