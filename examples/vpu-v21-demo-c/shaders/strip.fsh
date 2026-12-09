; Palette strip in the 8-bit colour path: TEX8 samples the RGBA8 palette with
; nearest-neighbour clamp, MUL8 tints, ADD8 lifts, UP8 expands to RGBA floats.
; With SET_STATE 7 = RGB888 these bytes reach the frame buffer unchanged.
; c30 = tint RGBA8   c31 = added RGBA8
.fs
tex8 r0, v1, s1
mul8 r1, r0, c30
add8 r2, r1, c31
up8 o0, r2
