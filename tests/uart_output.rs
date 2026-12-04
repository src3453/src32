//! Capture the actual UART stdout path in a child process. Rust's test output
//! capture would otherwise mask byte-to-character re-encoding mistakes.
use cpt32::devices::pec::serial::UART;
use std::process::Command;

const PAYLOAD: &[u8] = b"UART:\0\x1b[31m\xe6\x97\xa5\xe6\x9c\xac\xff\r\n";

#[test]
fn uart_raw_output_child() {
    if std::env::var_os("CPT32_UART_OUTPUT_CHILD").is_none() {
        return;
    }
    let mut uart = UART::new();
    for &byte in PAYLOAD {
        uart.write(byte);
    }
    assert!(uart.tx_buffer.is_empty());
    assert!(uart.tx_ready);
}

#[test]
fn uart_mmio_reports_completed_synchronous_transmission() {
    use cpt32::bus::Device;
    use cpt32::devices::pec::serial::UARTDevice;
    let mut uart = UARTDevice::new(false);
    uart.write(0, b'K');
    assert_eq!(uart.read(5), 0);
    assert_eq!(uart.read(1) & 1, 1);
    assert_eq!(uart.debug_read(5), Some(0));
}

#[test]
fn stdout_preserves_uart_bytes() {
    let output = Command::new(std::env::current_exe().unwrap())
        .args(["--exact", "uart_raw_output_child", "--nocapture"])
        .env("CPT32_UART_OUTPUT_CHILD", "1")
        .output()
        .unwrap();
    assert!(output.status.success());
    assert!(
        output
            .stdout
            .windows(PAYLOAD.len())
            .any(|bytes| bytes == PAYLOAD)
    );
}

/// RX FIFO registers, and UART RX on IRQ3 only while INT_ENABLE is set.
#[test]
fn uart_receive_raises_irq3_and_counts_the_fifo() {
    use cpt32::bus::Bus;
    use cpt32::devices::irqc::irqc::connect_irqc;
    use cpt32::devices::pec::serial::{UartHandle, connect_uart_handle};
    use std::rc::Rc;

    let mut bus = Bus::new();
    let uart = UartHandle::new();
    connect_uart_handle(&mut bus, &uart);
    let irq = connect_irqc(&mut bus);
    bus.attach_irq_controller(Rc::clone(&irq));
    let word = |bus: &mut Bus, addr| u16::from_be_bytes([bus.read_u8(addr), bus.read_u8(addr + 1)]);

    assert_eq!(word(&mut bus, 0x8004000C), 4096);
    uart.receive(&[7; 5000]);
    bus.advance_system_cycles(1);
    assert_eq!(irq.borrow().pending() & 8, 0, "INT_ENABLE resets to 0");
    assert_eq!(word(&mut bus, 0x80040008), 4096);
    assert_eq!(bus.read_u8(0x80040004), 255);
    assert_eq!(word(&mut bus, 0x8004000A), 0);

    bus.write_u8(0x80040003, 2);
    assert_ne!(irq.borrow().pending() & 8, 0);
    irq.borrow_mut().clear_pending(8);
    bus.advance_system_cycles(1);
    assert_eq!(
        irq.borrow().pending() & 8,
        0,
        "the pending bit latches edges"
    );
    for _ in 0..5000 {
        assert_eq!(bus.read_u8(0x80040000), 7);
    }
    assert_eq!(bus.read_u8(0x80040001) & 2, 0);
    uart.receive(b"x");
    bus.advance_system_cycles(1);
    assert_ne!(irq.borrow().pending() & 8, 0, "new data is a new edge");
}

#[test]
fn uart_tcp_carries_bytes_both_ways_on_loopback_only() {
    use cpt32::devices::pec::serial::{UartHandle, connect_uart_handle};
    use std::io::{Read, Write};

    let uart = UartHandle::new();
    assert!(uart.serve_tcp("0.0.0.0:0").is_err());
    let addr = uart.serve_tcp("127.0.0.1:0").unwrap();
    let mut bus = cpt32::bus::Bus::new();
    connect_uart_handle(&mut bus, &uart);
    let mut peer = std::net::TcpStream::connect(addr).unwrap();
    uart.wait_for_connection();
    peer.write_all(b"in").unwrap();
    while bus.read_u8(0x80040004) < 2 {
        std::thread::sleep(std::time::Duration::from_millis(1));
    }
    assert_eq!(bus.read_u8(0x80040000), b'i');
    for &byte in b"out" {
        bus.write_u8(0x80040000, byte);
    }
    let mut got = [0; 3];
    peer.read_exact(&mut got).unwrap();
    assert_eq!(&got, b"out");
}
