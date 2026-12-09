; Shadow pass: transform world-space positions by the light's orthographic MVP
; (c4..c7, rebuilt on the CPU every frame as the light orbits the scene).
.vs
dp4 o0.x, v0, c4
dp4 o0.y, v0, c5
dp4 o0.z, v0, c6
dp4 o0.w, v0, c7
