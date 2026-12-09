; Scene vertex shader: camera clip position, world normal, light clip position,
; world position (checker board) and vertex colour.
; c0..c3 camera MVP   c4..c7 light orthographic MVP
; c8.x normal offset (world units)   c8.y = 1.0
.vs
dp4 o0.x, v0, c0
dp4 o0.y, v0, c1
dp4 o0.z, v0, c2
dp4 o0.w, v0, c3
mov o1, v1                     ; world normal
mul r1.xyz, v1, c8.x           ; normal-offset the shadow lookup position
add r1.xyz, r1, v0
mov r1.w, c8.y
dp4 o2.x, r1, c4               ; light clip position
dp4 o2.y, r1, c5
dp4 o2.z, r1, c6
mov o2.w, c8.y
mov o3, v0                     ; world position
mov o4, v2                     ; RGBA material colour
