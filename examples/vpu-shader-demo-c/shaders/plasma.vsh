; Full-screen quad in clip space. c40 = (0, 0, depth, 1) pushes it to the far side.
.vs
mov o0.xy, v0
mov o0.zw, c40
