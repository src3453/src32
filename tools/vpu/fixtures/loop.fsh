; VSIv2 fixture: sums c24.. for the lights facing v1 (see test_vpuasm.py and shader.rs).
.fs vsi2
mov r0, c1.x            ; accumulated colour
mov r1.x, c1.x          ; i
loop 8, c2.x
  ldc r2, c16, r1.x
  dp3 r3, v1, r2
  ifge r3.x, c1.x
    ifne r3.x, c1.x
      ldc r4, c24, r1.x
      add r0, r0, r4
    endif
  else
    nop
  endif
  add r1.x, r1.x, c1.y
  brkge r1.x, c2.x
  cont
endloop
mov o0, r0
