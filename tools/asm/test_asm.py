import struct
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "wax"))

from asm import Assembler, main as asm_main
from wax import parse as parse_wax

ASM_SCRIPT = Path(__file__).with_name("asm.py").resolve()


def assemble_hex(source: str) -> str:
    return Assembler().assemble(source).hex()


def test_jump_family_accepts_numeric_absolute_targets():
    assert assemble_hex("JMP 8\nNOP\ntarget:\nHALT") == assemble_hex("JMP target\nNOP\ntarget:\nHALT")
    assert assemble_hex("JAL 8\nNOP\ntarget:\nHALT") == assemble_hex("JAL target\nNOP\ntarget:\nHALT")
    assert assemble_hex("JMPS 8\nNOP\ntarget:\nHALT") == assemble_hex("JMPS target\nNOP\ntarget:\nHALT")
    assert assemble_hex("JALS 8\nNOP\ntarget:\nHALT") == assemble_hex("JALS target\nNOP\ntarget:\nHALT")
    assert assemble_hex("S.JAL 4\nS.RET\ntarget:\nS.RET") == assemble_hex("S.JAL target\nS.RET\ntarget:\nS.RET")


def test_wait_is_halt_with_bit_zero_set():
    assert assemble_hex("HALT") == "fc000000"
    assert assemble_hex("WAIT") == "fc000001"


def test_register_jump_and_link_opcodes():
    assert assemble_hex("JALR R5") == "84a00000"
    assert assemble_hex("JALRS R5") == "88a00000"


def test_jump_family_accepts_relative_numeric_targets_with_prefix():
    assert assemble_hex("JMP R!0\nafter:\nHALT") == assemble_hex("JMP after\nafter:\nHALT")
    assert assemble_hex("JAL R!0\nafter:\nHALT") == assemble_hex("JAL after\nafter:\nHALT")
    assert assemble_hex("JMPS R!0\nafter:\nS.RET") == assemble_hex("JMPS after\nafter:\nS.RET")
    assert assemble_hex("JALS R!0\nafter:\nS.RET") == assemble_hex("JALS after\nafter:\nS.RET")
    assert assemble_hex("S.JAL R!0\nafter:\nS.RET") == assemble_hex("S.JAL after\nafter:\nS.RET")


def test_extension_f_instructions_use_the_extr_format():
    from disasm import disassemble

    assert assemble_hex("FADD R1, R2, R3") == "e4008860"
    assert assemble_hex("FSQRT R4, R5") == "e4621400"
    assert assemble_hex("FMAD R1, R2, R3, R4") == "e4e08864"
    assert assemble_hex("FMIN SP, LR, R0") == "e50e7c00"
    source = "\n".join(
        ["FADD R1, R2, R3", "FSUB R1, R2, R3", "FMUL R1, R2, R3", "FDIV R1, R2, R3",
         "FABS R1, R2", "FNEG R1, R2", "FSQRT R1, R2", "FFTS R1, R2", "FSTF R1, R2",
         "FFTU R1, R2", "FUTF R1, R2", "FEQ R1, R2, R3", "FLT R1, R2, R3", "FLE R1, R2, R3",
         "FMAD R31, R30, R29, R28", "FMAX R1, R2, R3", "FMIN R1, R2, R3"]
    )
    image = Assembler().assemble(source)
    listing = disassemble(image)
    assert Assembler().assemble(listing) == image, listing
    for bad in ("FADD R1, R2", "FABS R1, R2, R3", "FMAD R1, R2, R3"):
        with pytest.raises(ValueError):
            assemble_hex(bad)


def test_extension_a_instructions_use_the_extr_format():
    from disasm import disassemble

    assert assemble_hex("CAS R3, [R1], R4, R5") == "e6018485"
    assert assemble_hex("ASWAP R3, [R1], R2") == "e6118440"
    assert assemble_hex("AADD R3, [ R1 ], R2") == "e6218440"
    assert assemble_hex("FENCE") == "e6f00000"
    source = "\n".join(["CAS R3, [R1], R4, R5", "ASWAP R0, [SP], R2", "AADD R1, [R1], R1", "FENCE"])
    image = Assembler().assemble(source)
    listing = disassemble(image)
    assert Assembler().assemble(listing) == image, listing
    for bad in ("CAS R3, R1, R4, R5", "ASWAP R3, [R1 + 4], R2", "AADD R3, [R1]", "FENCE R1"):
        with pytest.raises(ValueError):
            assemble_hex(bad)


def test_extension_p_instructions_encode_imm16_fields():
    assert assemble_hex("SYSCALL 42") == "8c00002a"
    assert assemble_hex("SYSCALL 42, 3") == "8c00032a"
    assert assemble_hex("MFSR R7, CAUSE") == "90e00002"
    assert assemble_hex("MTSR RGN1_END, R2") == "94020015"
    assert assemble_hex("MTSR 0x08, SP") == assemble_hex("MTSR USP, R28")
    for bad in ("SYSCALL 256", "SYSCALL 1, 256", "MFSR R1, 0x03", "MTSR NOPE, R1"):
        try:
            assemble_hex(bad)
        except ValueError:
            continue
        raise AssertionError(bad)


def test_disassembler_names_extension_p_operands():
    from disasm import disassemble

    text = disassemble(bytes.fromhex("8c00032a90e0000294020015"))
    assert "SYSCALL 42, 3" in text
    assert "MFSR R7, CAUSE" in text
    assert "MTSR RGN1_END, R2" in text


def test_dis_encodes_a_signed_imm16():
    assert assemble_hex("DIS 2\nDIS -1\nDIS 32767") == "980000029800ffff98007fff"


def test_ldih_and_ldil_encode_16_bit_immediates():
    assert assemble_hex("LDIH R1, 0x000F\nLDIL R1, 0xFFFC") == "f420000ff020fffc"


def test_org_pads_forward_gap_by_default():
    asm = Assembler()
    binary = asm.assemble(".ORG 0x100\nLDIH R1, 0x0001")
    assert asm.image_base == 0
    assert len(binary) == 0x104
    assert binary[:0x100] == bytes(0x100)
    assert binary[0x100:].hex() == assemble_hex("LDIH R1, 0x0001")


def test_strip_omits_leading_padding_but_keeps_interior_gaps():
    asm = Assembler(strip=True)
    binary = asm.assemble(".ORG 0xFF000000\nLDIH R1, 0x0001\n.ORG 0xFF000010\nLDIL R1, 0x0002")
    assert asm.image_base == 0xFF000000
    assert len(binary) == 0x14
    assert binary[:4].hex() == assemble_hex("LDIH R1, 0x0001")
    assert binary[4:0x10] == bytes(0x10 - 4)
    assert binary[0x10:].hex() == assemble_hex("LDIL R1, 0x0002")


def test_strip_without_org_behaves_like_default():
    asm = Assembler(strip=True)
    binary = asm.assemble("LDIH R1, 0x0001")
    assert asm.image_base == 0
    assert binary.hex() == assemble_hex("LDIH R1, 0x0001")


def test_backward_org_is_rejected_with_and_without_strip():
    for strip in (False, True):
        asm = Assembler(strip=strip)
        try:
            asm.assemble("LDIH R1, 0x0001\n.ORG 0x0002\nLDIL R1, 0x0002")
        except ValueError as exc:
            assert "overlaps" in str(exc)
        else:
            raise AssertionError("backward .ORG must fail")



def test_sparse_assembly_preserves_addresses_without_gap_bytes():
    asm = Assembler(strip=True, sparse=True)
    compact = asm.assemble(".ORG 0x100\n.BYTE 1\n.ORG 0x10000\n.BYTE 2")
    assert asm.image_base == 0x100
    assert compact == b"\x01\x02"
    assert asm.blocks == [(0x100, b"\x01"), (0x10000, b"\x02")]
def test_cli_selects_sparse_wax_by_output_extension_and_entry_label(tmp_path, monkeypatch):
    source = tmp_path / "program.asm"
    source.write_text(
        ".ORG 0x100\nstart: NOP\nentry: HALT\n.ORG 0x10000\nHALT\n",
        encoding="utf-8",
    )
    output = tmp_path / "program.wax"
    monkeypatch.setattr(
        sys,
        "argv",
        [str(ASM_SCRIPT), str(source), "--entry", "entry", "-o", str(output)],
    )
    asm_main()
    image = parse_wax(output.read_bytes())
    assert image["base"] == 0x100
    assert image["entry_offset"] == 4
    assert image["entry"] == 0x104
    assert image["blocks"] == [
        {"load_address": 0x100, "data": bytes.fromhex("00000000fc000000")},
        {"load_address": 0x10000, "data": bytes.fromhex("fc000000")},
    ]
    assert len(output.read_bytes()) < len(Assembler().assemble(source.read_text()))
def test_wax_memory_image_matches_raw_binary_for_same_address_org(tmp_path, monkeypatch):
    source = tmp_path / "same_address_org.asm"
    source.write_text(
        ".ORG 0x100\n.BYTE 0x11\n.ORG 0x110\n.BYTE 0x22\n"
        ".ORG 0x111\n.BYTE 0x33\n",
        encoding="utf-8",
    )
    binary_path = tmp_path / "program.bin"
    monkeypatch.setattr(
        sys, "argv", [str(ASM_SCRIPT), str(source), "-o", str(binary_path)]
    )
    asm_main()
    binary = binary_path.read_bytes()

    wax_path = tmp_path / "program.wax"
    monkeypatch.setattr(
        sys, "argv", [str(ASM_SCRIPT), str(source), "-o", str(wax_path)]
    )
    asm_main()
    image = parse_wax(wax_path.read_bytes())
    expanded = bytearray(len(binary))
    for block in image["blocks"]:
        start = block["load_address"]
        expanded[start:start + len(block["data"])] = block["data"]

    assert bytes(expanded) == binary
    assert image["blocks"] == [
        {"load_address": 0x100, "data": b"\x11"},
        {"load_address": 0x110, "data": b"\x22\x33"},
    ]


def test_cli_raw_binary_output_remains_the_default(tmp_path, monkeypatch):
    source = tmp_path / "raw.asm"
    source.write_text(".ORG 8\nHALT\n", encoding="utf-8")
    monkeypatch.setattr(sys, "argv", [str(ASM_SCRIPT), str(source)])
    asm_main()
    output = tmp_path / "raw.asm.bin"
    assert output.read_bytes() == bytes(8) + bytes.fromhex("fc000000")


def test_perm_splits_adjacent_sparse_blocks_and_records_masks():
    asm = Assembler(strip=True, sparse=True)
    asm.assemble(".PROTECTED 0x200000, 0x1000\n.ORG 0x100000\n.PERM rx\nHALT\n.PERM r\n.BYTE 7\n"
                 ".ORG 0x100008\n.PERM rw\n.DWORD 0\n")
    assert asm.protection == (0x200000, 0x1000)
    assert asm.protected_blocks() == [
        (0x100000, bytes.fromhex("fc000000"), 5),
        (0x100004, b"\x07", 1),
        (0x100008, b"\x00\x00\x00\x00", 3),
    ]


def test_perm_rejects_unknown_letters_and_protected_only_once():
    for source, message in (
        (".PERM rz\nHALT", ".PERM expects"),
        (".PROTECTED 0x1000, 0x100\n.PROTECTED 0x1000, 0x100", "only appear once"),
        (".PROTECTED 0x1000", "stack top and a stack size"),
    ):
        try:
            Assembler(sparse=True).assemble(source)
        except ValueError as exc:
            assert message in str(exc)
        else:
            raise AssertionError(f"{source!r} must fail")


def test_cli_writes_protected_wax_from_directives(tmp_path, monkeypatch):
    source = tmp_path / "user.asm"
    source.write_text(
        ".PROTECTED 0x00C00000, 0x40000\n.ORG 0x00800000\n.PERM rx\nentry: SYSCALL 0x11\n"
        ".PERM r\n.DB 0x41, 0\n.ORG 0x00800008\n.PERM rw\n.DWORD 0\n",
        encoding="utf-8",
    )
    output = tmp_path / "user.wax"
    monkeypatch.setattr(sys, "argv", [str(ASM_SCRIPT), str(source), "-o", str(output)])
    asm_main()
    image = parse_wax(output.read_bytes())
    assert image["protection"] == (0x00C00000, 0x40000)
    assert [(b["load_address"], b["perm"]) for b in image["blocks"]] == [
        (0x00800000, 5), (0x00800004, 1), (0x00800008, 3)]
    assert image["entry"] == 0x00800000


def test_cli_rejects_protected_directive_for_raw_output(tmp_path, monkeypatch):
    source = tmp_path / "user.asm"
    source.write_text(".PROTECTED 0x1000, 0x100\n.PERM rx\nHALT\n", encoding="utf-8")
    monkeypatch.setattr(sys, "argv", [str(ASM_SCRIPT), str(source), "-o", str(tmp_path / "user.bin")])
    try:
        asm_main()
    except SystemExit as exc:
        assert exc.code == 2
    else:
        raise AssertionError("raw output must reject .PROTECTED")


def test_label_offsets_and_zero_directive():
    source = "LDIH R1, data+6\nLDIL R1, data+6\n.DWORD data+2\n.DWORD data-4\ndata:\n.ZERO 3\n.BYTE 7"
    assert assemble_hex(source) == "3c200000" "3c200000"[:0] + assemble_hex(
        "LDIH R1, 0\nLDIL R1, 22") + "00000012" "0000000c" "00000007"


def test_object_relocations_and_externs():
    assembler = Assembler(object_mode=True)
    assembler.assemble("_f:\nLDIH R1, v\nLDIL R1, v\nJAL _g\nJR R31\n; @data\nv:\n.DWORD _g+4\n")
    obj = assembler.object_file()
    assert obj[:4] == b"S32O"
    code, data, definitions, externs, relocations, names = struct.unpack(">6I", obj[4:28])
    # JAL _g goes through a trampoline: JAL, LDIH, LDIL, JALR.
    assert (code, data, definitions, externs, relocations) == (28, 4, 1, 1, 5)
    assert obj[-names:] == b"_f\0_g\0"
    first = 28 + code + data + 8 * definitions + 4 * externs
    # LDIH R1, v: type 1, local, the label at the start of the data.
    assert struct.unpack(">4I", obj[first:first + 16]) == (0, 1, code, 0)
    # .DWORD _g+4: type 3, extern 1, addend 4.
    assert struct.unpack(">4I", obj[first + 64:first + 80]) == (code, 3 | 1 << 8, 0, 4)


@pytest.mark.parametrize("source", [".ORG 0", "ADDI R1, R0, x\nx:", "JAL missing", ".BYTE _x"])
def test_object_rejects_what_cannot_be_relocated(source):
    with pytest.raises(ValueError):
        Assembler(object_mode=True).assemble(source)
