//! Sub-CPU (doc/spec_SubCPU.md): core, grant windows, ports, BMC and IRQC hooks.
use std::cell::RefCell;
use std::rc::Rc;

use cpt32::bus::{Bus, connect_bmc_dmac};
use cpt32::devices::irqc::irqc::{IrqController, connect_irqc};
use cpt32::devices::ram::connect_ram;
use cpt32::devices::subcpu::{SUBCPU_CTRL_BASE, SUBCPU_SRAM_BASE, SubCpuShared, connect_subcpu};

const CTRL: u32 = SUBCPU_CTRL_BASE;
const SRAM: u32 = SUBCPU_SRAM_BASE;
const BMC_FEATURES: u32 = 0x8006_008C;
const BMC_CONTROL: u32 = 0x8006_0004;
const HALT: u32 = 0xFC00_0000;
const WAIT: u32 = 0xFC00_0001;
/// `JR R30` (GP), the slot instruction of spec_CPU_u §5.3.
const JR_GP: u32 = (0x0B << 26) | (30 << 21);

fn reg(op: u32, rd: u32, rs1: u32, rs2: u32) -> u32 {
    (op << 26) | (rd << 21) | (rs1 << 16) | (rs2 << 11)
}

fn imm(op: u32, rd: u32, rs1: u32, value: i32) -> u32 {
    (op << 26) | (rd << 21) | (rs1 << 16) | (value as u32 & 0xFFFF)
}

#[derive(Default)]
struct Program(Vec<u32>);

impl Program {
    fn push(&mut self, word: u32) -> &mut Self {
        self.0.push(word);
        self
    }
    /// `LDIL`/`LDIH` pair loading a 32-bit constant.
    fn li(&mut self, rd: u32, value: u32) -> &mut Self {
        self.push(imm(0x3C, rd, 0, (value & 0xFFFF) as i32));
        self.push(imm(0x3D, rd, 0, (value >> 16) as i32))
    }
    fn st(&mut self, base: u32, offset: i32, src: u32) -> &mut Self {
        self.push(imm(0x02, src, base, offset))
    }
    fn ld(&mut self, dst: u32, base: u32, offset: i32) -> &mut Self {
        self.push(imm(0x01, dst, base, offset))
    }
    fn addi(&mut self, rd: u32, rs1: u32, value: i32) -> &mut Self {
        self.push(imm(0x04, rd, rs1, value))
    }
    fn mfsr(&mut self, rd: u32, sr: i32) -> &mut Self {
        self.push(imm(0x24, rd, 0, sr))
    }
    fn mtsr(&mut self, rs: u32, sr: i32) -> &mut Self {
        self.push(imm(0x25, 0, rs, sr))
    }
    /// `JMP` to the word index `target`.
    fn jmp(&mut self, target: usize) -> &mut Self {
        let next = self.0.len() + 1;
        self.push(imm(0x09, 0, 0, (target as i32 - next as i32) * 4))
    }
    /// `BEQ rs1, rs2` to the word index `target`.
    fn beq(&mut self, rs1: u32, rs2: u32, target: usize) -> &mut Self {
        let next = self.0.len() + 1;
        self.push(imm(0x07, rs2, rs1, (target as i32 - next as i32) * 4))
    }
    fn len(&self) -> usize {
        self.0.len()
    }
}

struct System {
    bus: Bus,
    sub: Rc<RefCell<SubCpuShared>>,
    irq: Rc<RefCell<IrqController>>,
}

impl System {
    fn new() -> Self {
        let mut bus = Bus::new();
        connect_ram(&mut bus);
        connect_bmc_dmac(&mut bus);
        let irq = connect_irqc(&mut bus);
        bus.attach_irq_controller(Rc::clone(&irq));
        let sub = connect_subcpu(&mut bus);
        Self { bus, sub, irq }
    }

    fn load(&mut self, offset: u32, words: &[u32]) {
        for (index, word) in words.iter().enumerate() {
            self.bus
                .write_u32_be(SRAM + offset + index as u32 * 4, *word);
        }
    }

    fn sram(&mut self, offset: u32) -> u32 {
        self.bus.read_u32_be(SRAM + offset)
    }

    fn start(&mut self) {
        self.bus.write_u32_be(CTRL + 0x004, 1);
    }

    /// `n` system cycles of one tick each, as the non-relaxed CPU path runs.
    fn run(&mut self, cycles: u64) {
        for _ in 0..cycles {
            self.bus.advance_system_cycles(1);
        }
    }

    fn window(&mut self, index: u32, sub_base: u32, bus_base: u32, size: u32, flags: u32) {
        let at = CTRL + 0x100 + index * 16;
        self.bus.write_u32_be(at, sub_base);
        self.bus.write_u32_be(at + 4, bus_base);
        self.bus.write_u32_be(at + 8, size);
        self.bus.write_u32_be(at + 12, flags);
    }

    fn status(&mut self) -> u32 {
        self.bus.read_u32_be(CTRL + 0x008)
    }
}

#[test]
fn registers_identify_the_device_and_the_bmc_reports_it() {
    let mut system = System::new();
    assert_eq!(system.bus.read_u32_be(CTRL), 0x5355_4201);
    assert_eq!(system.bus.read_u32_be(CTRL + 0x200), 0x1_0000);
    assert_eq!(system.bus.read_u32_be(CTRL + 0x204), 12_000_000);
    assert_eq!(system.bus.read_u32_be(CTRL + 0x208), 8);
    assert_eq!(system.bus.read_u32_be(BMC_FEATURES), 1);
    // Master ID 8 has its own priority register, reset value P2.
    assert_eq!(system.bus.read_u32_be(0x8006_00A0), 2);
    system.bus.write_u32_be(0x8006_00A0, 5);
    assert_eq!(system.bus.read_u32_be(0x8006_00A0), 5);

    let mut bare = Bus::new();
    connect_ram(&mut bare);
    connect_bmc_dmac(&mut bare);
    assert_eq!(bare.read_u32_be(BMC_FEATURES), 0);
    assert_eq!(bare.read_u32_be(0x8006_00A0), 0);
    assert!(bare.memory_map().all(|region| region.start != CTRL));
}

#[test]
fn private_sram_program_runs_only_after_run_is_set() {
    let mut system = System::new();
    let mut program = Program::default();
    program
        .addi(1, 0, 5)
        .addi(2, 0, 7)
        .push(reg(0x03, 3, 1, 2))
        .st(0, 0x100, 3)
        .push(HALT);
    system.load(0, &program.0);
    system.run(200);
    assert_eq!(system.sram(0x100), 0, "held in reset until RUN");
    assert_eq!(system.status(), 0);

    system.start();
    system.run(200);
    assert_eq!(system.sram(0x100), 12);
    // RUNNING and SLEEPING (the HALT).
    assert_eq!(system.status() & 3, 3);

    // RUN 1 -> 0 -> 1 restarts at address 0.
    system.bus.write_u32_be(SRAM + 0x100, 0);
    system.bus.write_u32_be(CTRL + 0x004, 0);
    assert_eq!(system.status() & 3, 0);
    system.run(100);
    assert_eq!(system.sram(0x100), 0);
    system.start();
    system.run(200);
    assert_eq!(system.sram(0x100), 12);
}

#[test]
fn runs_at_one_quarter_of_the_system_clock() {
    let mut system = System::new();
    // Copy the free-running TIMER_COUNT to SRAM forever.
    let mut program = Program::default();
    program.li(6, 0xFFFF_0400);
    let top = program.len();
    program.ld(1, 6, 8).st(0, 0x500, 1).jmp(top);
    system.load(0, &program.0);
    system.start();
    system.run(4000);
    let count = system.sram(0x500);
    // 4000 system cycles = 1000 sub-clocks; the last stored value is a few behind.
    assert!((985..=1000).contains(&count), "count {count}");
}

#[test]
fn grant_window_reaches_main_ram_in_both_directions() {
    let mut system = System::new();
    system.window(0, 0x0001_0000, 0x0000_1000, 0x1000, 3);
    system.bus.write_u32_be(0x1004, 0x1234_5678);
    let mut program = Program::default();
    program
        .li(1, 0x0001_0000)
        .li(2, 0xCAFE_BABE)
        .st(1, 0, 2)
        .ld(3, 1, 4)
        .st(0, 0x200, 3)
        .push(HALT);
    system.load(0, &program.0);
    system.start();
    system.run(400);
    assert_eq!(system.bus.read_u32_be(0x1000), 0xCAFE_BABE);
    assert_eq!(system.sram(0x200), 0x1234_5678);
    assert_eq!(system.status() & 4, 0, "no bus error");
}

/// Install `JR GP` in the exception slot at `slot`, GP = `handler`, then run
/// `body`; the handler stores CAUSE and EPC at SRAM 0x300/0x304.
fn trap_program(slot: u32, handler: u32, body: impl FnOnce(&mut Program)) -> Program {
    let mut program = Program::default();
    program.li(30, handler).li(1, JR_GP).li(2, slot).st(2, 0, 1);
    body(&mut program);
    program.push(HALT);
    program
}

fn trap_handler() -> [u32; 5] {
    let mut handler = Program::default();
    handler
        .mfsr(4, 2)
        .st(0, 0x300, 4)
        .mfsr(5, 1)
        .st(0, 0x304, 5)
        .push(HALT);
    handler.0.try_into().unwrap()
}

#[test]
fn access_outside_every_window_is_a_bus_error() {
    let mut system = System::new();
    // The only window grants reads, so the store faults too.
    system.window(0, 0x0001_0000, 0x0000_1000, 0x1000, 1);
    let mut stores = 0;
    let program = trap_program(0xFFFF_0008, 0x800, |p| {
        p.li(1, 0x0001_0010).li(2, 7);
        stores = p.len();
        p.st(1, 0, 2);
    });
    system.load(0, &program.0);
    system.load(0x800, &trap_handler());
    system.start();
    system.run(600);
    assert_eq!(
        system.bus.read_u32_be(0x1010),
        0,
        "the write never reached RAM"
    );
    assert_eq!(system.sram(0x300), 0x8002_0000);
    assert_eq!(
        system.sram(0x304),
        4 * stores as u32,
        "EPC is the faulting store"
    );
    assert_eq!(system.status() & 4, 4);
    assert_eq!(system.bus.read_u32_be(CTRL + 0x00C), 0x0001_0010);
    system.bus.write_u32_be(CTRL + 0x008, 4);
    assert_eq!(system.status() & 4, 0, "W1C");
}

#[test]
fn windows_onto_the_control_plane_are_refused() {
    // BMC, the sub-CPU's own control block and its SRAM window: the grant
    // would be written by the main CPU, but the hardware still refuses it.
    for target in [0x8006_0000u32, CTRL, SRAM, 0xFF00_0000, 0xFFFF_0000] {
        let mut system = System::new();
        system.window(0, 0x0001_0000, target, 0x1000, 3);
        let mut program = Program::default();
        program
            .li(1, 0x0001_0000)
            .addi(2, 0, 7)
            .st(1, 0x20, 2)
            .ld(3, 1, 0x20)
            .push(HALT);
        system.load(0, &program.0);
        system.start();
        system.run(400);
        assert_eq!(system.status() & 4, 4, "{target:#010x}");
        assert_eq!(
            system.bus.read_u32_be(CTRL + 0x00C),
            0x0001_0020,
            "{target:#010x}"
        );
    }
    let mut system = System::new();
    system.window(0, 0x0001_0000, 0x8006_0000, 0x1000, 3);
    let mut program = Program::default();
    program
        .li(1, 0x0001_0000)
        .addi(2, 0, 7)
        .st(1, 0x20, 2)
        .push(HALT);
    system.load(0, &program.0);
    system.start();
    system.run(400);
    assert_eq!(
        system.bus.read_u32_be(0x8006_0020),
        0,
        "BMC priority untouched"
    );
}

#[test]
fn fetch_outside_private_sram_and_illegal_instructions_trap() {
    // Fetch from a window target: bus error with EPC at the target.
    let mut system = System::new();
    system.window(0, 0x0001_0000, 0, 0x1000, 3);
    let program = trap_program(0xFFFF_0008, 0x800, |p| {
        p.li(3, 0x0001_0000);
        p.push(reg(0x0B, 3, 0, 0));
    });
    system.load(0, &program.0);
    system.load(0x800, &trap_handler());
    system.start();
    system.run(600);
    assert_eq!(system.sram(0x300), 0x8002_0000);
    assert_eq!(system.sram(0x304), 0x0001_0000);

    // MUL (Extension M) and a register outside R0-R11/R28-R31 are illegal.
    for illegal in [reg(0x18, 1, 2, 3), reg(0x03, 12, 1, 2), reg(0x03, 1, 2, 27)] {
        let mut system = System::new();
        let program = trap_program(0xFFFF_0004, 0x800, |p| {
            p.push(illegal);
        });
        let at = 4 * (program.len() as u32 - 2);
        system.load(0, &program.0);
        system.load(0x800, &trap_handler());
        system.start();
        system.run(600);
        assert_eq!(system.sram(0x300), 0x8001_0000, "{illegal:#010x}");
        assert_eq!(system.sram(0x304), at, "EPC is the faulting instruction");
    }
}

#[test]
fn misaligned_access_traps_with_the_access_kind() {
    let mut system = System::new();
    let program = trap_program(0xFFFF_0008, 0x800, |p| {
        p.addi(1, 0, 0x102);
        p.ld(2, 1, 0);
    });
    system.load(0, &program.0);
    system.load(0x800, &trap_handler());
    system.start();
    system.run(600);
    assert_eq!(system.sram(0x300), 0x8007_0001);
}

#[test]
fn timer_interrupt_runs_the_handler_through_the_irq_slot() {
    let mut system = System::new();
    let mut program = Program::default();
    program
        .li(30, 0x800)
        .li(1, JR_GP)
        .li(2, 0xFFFF_0100)
        .st(2, 0, 1)
        .li(6, 0xFFFF_0400)
        .addi(1, 0, 1)
        .st(6, 4, 1) // IRQ_ENABLE: timer
        .addi(1, 0, 100)
        .st(6, 0x0C, 1) // TIMER_PERIOD: 100 sub-clocks
        .addi(1, 0, 1)
        .mtsr(1, 0); // STATUS.IE = 1
    let wait = program.len();
    program.push(WAIT).jmp(wait);
    let mut handler = Program::default();
    handler
        .ld(4, 0, 0x400)
        .addi(4, 4, 1)
        .st(0, 0x400, 4)
        .addi(5, 0, 1)
        .li(6, 0xFFFF_0400)
        .st(6, 0, 5) // ACK the timer
        .push(0x20 << 26); // IRET
    system.load(0, &program.0);
    system.load(0x800, &handler.0);
    system.start();
    system.run(4000);
    let count = system.sram(0x400);
    // 1000 sub-clocks at one interrupt per 100.
    assert!((9..=10).contains(&count), "count {count}");
}

#[test]
fn mailbox_doorbell_and_notify_reach_the_main_irq() {
    let mut system = System::new();
    let mut program = Program::default();
    program.li(6, 0xFFFF_0400);
    let poll = program.len();
    program.ld(1, 6, 0).beq(1, 0, poll); // wait for any pending source
    program.ld(2, 6, 0x20).addi(2, 2, 1).st(6, 0x40, 2); // S2M[0] = M2S[0] + 1
    program.addi(3, 0, 1).st(6, 0x60, 3); // notify bit 0
    program.push(HALT);
    system.load(0, &program.0);
    system.start();
    system.run(200);
    assert_eq!(system.bus.read_u32_be(CTRL + 0x014), 0, "still polling");

    system.bus.write_u32_be(CTRL + 0x01C, 1); // S2M_IRQ_ENABLE
    system.bus.write_u32_be(CTRL + 0x020, 0x1234); // M2S[0]
    system.bus.write_u32_be(CTRL + 0x010, 1); // DOORBELL bit 0 -> pending bit 8
    // The polling loop reads PENDING but never enables it: bit 8 is still seen
    // because IRQ_PENDING reports latched sources whether or not they are enabled.
    system.run(400);
    assert_eq!(system.bus.read_u32_be(CTRL + 0x040), 0x1235);
    assert_eq!(system.bus.read_u32_be(CTRL + 0x014), 1);
    assert_ne!(
        system.irq.borrow().pending() & (1 << 13),
        0,
        "IRQC source 13"
    );

    system.bus.write_u32_be(CTRL + 0x018, 1); // S2M_ACK
    assert_eq!(system.bus.read_u32_be(CTRL + 0x014), 0);
}

#[test]
fn disabled_arbitration_stalls_window_beats_until_it_returns() {
    let mut system = System::new();
    system.window(0, 0x0001_0000, 0x0000_2000, 0x1000, 3);
    let mut program = Program::default();
    program
        .li(1, 0x0001_0000)
        .li(2, 0x55AA_55AA)
        .st(1, 0, 2)
        .push(HALT);
    system.load(0, &program.0);
    system.bus.write_u32_be(BMC_CONTROL, 0);
    system.start();
    system.run(400);
    assert_eq!(
        system.bus.read_u32_be(0x2000),
        0,
        "no grant while arbitration is off"
    );
    system.bus.write_u32_be(BMC_CONTROL, 1);
    system.run(400);
    assert_eq!(system.bus.read_u32_be(0x2000), 0x55AA_55AA);
}

#[test]
fn halted_main_cpu_style_skips_keep_the_sub_cpu_in_step() {
    // A relaxed or halted main CPU advances the bus in large steps; the run
    // window must keep the sub-CPU's effects within a few microseconds.
    let mut system = System::new();
    system.window(0, 0x0001_0000, 0x0000_3000, 0x1000, 3);
    let mut program = Program::default();
    program
        .li(1, 0x0001_0000)
        .addi(2, 0, 9)
        .st(1, 0, 2)
        .push(HALT);
    system.load(0, &program.0);
    system.start();
    assert!(system.sub.borrow().cycles_until_event().unwrap() <= 256);
    system.bus.advance_system_cycles(256);
    system.bus.advance_system_cycles(256);
    assert_eq!(system.bus.read_u32_be(0x3000), 9);
    // After the HALT nothing wakes the core but the main CPU.
    assert_eq!(system.sub.borrow().cycles_until_event(), None);
}
