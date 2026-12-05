//! Register trace of the PeC UART and its IRQ3, the golden reference for the
//! FPGA UART (src32-sv `scripts/run_uart_golden.py`). With `UART_TRACE=FILE`
//! the trace is written there; the test itself only checks it can be made.
//!
//! One operation per line, numbers in hex:
//!   H xx      a byte arrives on the line
//!   W off xx  byte write of UART register `off`
//!   R off xx  byte read of register `off` returned xx
//!   I n       IRQC PENDING bit 3 was n; it is then cleared

use cpt32::bus::Bus;
use cpt32::devices::irqc::irqc::connect_irqc;
use cpt32::devices::pec::serial::{UartHandle, connect_uart_handle};
use std::fmt::Write;
use std::rc::Rc;

const BASE: u32 = 0x8004_0000;
/// Every register but DATA (0), whose read consumes input.
const REGISTERS: [u32; 15] = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15];

#[test]
fn uart_register_trace() {
    let mut bus = Bus::new();
    let uart = UartHandle::new();
    uart.set_echo_stdout(false);
    connect_uart_handle(&mut bus, &uart);
    let irq = connect_irqc(&mut bus);
    bus.attach_irq_controller(Rc::clone(&irq));

    let mut trace = String::new();
    macro_rules! read {
        ($off:expr) => {{
            let value = bus.read_u8(BASE + $off);
            writeln!(trace, "R {:x} {value:02x}", $off).unwrap();
        }};
    }
    macro_rules! write_reg {
        ($off:expr, $value:expr) => {{
            bus.write_u8(BASE + $off, $value);
            writeln!(trace, "W {:x} {:02x}", $off, $value).unwrap();
        }};
    }
    macro_rules! host {
        ($byte:expr) => {{
            uart.receive(&[$byte]);
            writeln!(trace, "H {:02x}", $byte).unwrap();
        }};
    }
    macro_rules! irq3 {
        () => {{
            bus.advance_system_cycles(1);
            let pending = irq.borrow().pending() & 8 != 0;
            irq.borrow_mut().clear_pending(8);
            writeln!(trace, "I {}", u8::from(pending)).unwrap();
        }};
    }
    macro_rules! dump {
        () => {{
            for off in REGISTERS {
                read!(off);
            }
            irq3!();
        }};
    }

    dump!(); // reset values
    read!(0); // empty FIFO reads 0
    host!(0x00u8);
    host!(0xA5u8);
    host!(0xFFu8);
    dump!(); // INT_ENABLE is 0: no IRQ3
    write_reg!(3, 2u8);
    dump!(); // enabling with data waiting is an edge
    irq3!(); // the level stays high: no new edge
    read!(0);
    read!(0);
    host!(0x5Au8);
    irq3!(); // arrives while high: no edge
    read!(0);
    read!(0);
    read!(0);
    dump!();
    host!(0x11u8);
    irq3!(); // new data after empty
    write_reg!(3, 0u8);
    irq3!();
    write_reg!(3, 2u8);
    irq3!();
    read!(0);
    write_reg!(2, 0x37u8);
    write_reg!(10, 0xFFu8); // RX_OVERRUN clear
    write_reg!(8, 0xFFu8); // read-only registers ignore writes
    write_reg!(12, 0xFFu8);
    dump!();
    for &byte in b"transmit" {
        write_reg!(0, byte);
    }
    dump!();
    // Level counters across 255/256 and up to a full FIFO.
    let byte = |i: u32| (i.wrapping_mul(37) ^ (i >> 8)) as u8;
    let mut sent = 0u32;
    for level in [254u32, 255, 256, 257, 4095, 4096] {
        while sent < level {
            host!(byte(sent));
            sent += 1;
        }
        dump!();
    }
    for i in 0..4096u32 {
        read!(0);
        if i % 512 == 0 || i >= 3838 && i <= 3843 || i == 4095 {
            dump!();
        }
    }
    read!(0);
    // The FIFO pointers have wrapped once: another short round.
    for i in 0..32u32 {
        host!(byte(i + 7));
    }
    for _ in 0..32 {
        read!(0);
    }
    dump!();

    if let Ok(path) = std::env::var("UART_TRACE") {
        std::fs::write(path, &trace).unwrap();
    }
    assert!(trace.lines().count() > 8000);
}
