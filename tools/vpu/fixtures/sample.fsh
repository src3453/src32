; Shared fixture: tools/vpu/test_vpuasm.py and src/devices/vpu/shader.rs both check
; that this program encodes to sample.hex.
.fs fp16
mad_sat r1.xz, -v1.yzxw, |c4|, r0
txb r2, v2.x, s3
kil -|r2.w|
mov o0, r1
mov o1.x, c255.w
end
