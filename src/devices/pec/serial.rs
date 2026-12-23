// Serial port emulation for the PeC (Peripheral Controller)
//
// The line rate is not modelled: host bytes wait in front of the RX FIFO until
// it has room, so nothing is ever lost, and transmission completes at once.
use crate::bus::Device;
use std::collections::VecDeque;
use std::io::{Read, Write};
use std::net::{SocketAddr, TcpListener, TcpStream, ToSocketAddrs};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc;
use std::sync::{Arc, Mutex, MutexGuard};
use std::thread;
use std::time::Duration;

/// Depth of the receive FIFO the guest sees (doc/spec_SLINK.md §11.1).
pub const RX_DEPTH: usize = 4096;
/// A TCP peer is not read further while this much input waits for the guest.
const HOST_BACKLOG: usize = 64 * 1024;

pub struct UART {
    pub tx_buffer: Vec<u8>, // Transmit buffer for outgoing data
    /// Bytes from the host: the first `RX_DEPTH` are the FIFO.
    pub rx_buffer: VecDeque<u8>,
    pub tx_ready: bool,   // Flag indicating if the UART is ready to transmit
    pub rx_ready: bool,   // Flag indicating if the UART has received data
    pub enable: bool,     // Flag indicating if the UART is enabled
    pub int_enable: bool, // Flag indicating if UART interrupts are enabled
    pub baud_rate: u32,   // Baud rate for UART communication
    /// Mirrors the IRQ3 level so the Bus can sample it without locking.
    irq: Arc<AtomicBool>,
    echo_stdout: bool,
    capture: Option<Vec<u8>>,
    link: Option<mpsc::Sender<u8>>,
}

impl Default for UART {
    fn default() -> Self {
        Self::new()
    }
}

impl UART {
    pub fn new() -> Self {
        Self {
            tx_buffer: Vec::new(),
            rx_buffer: VecDeque::new(),
            tx_ready: true,
            rx_ready: false,
            enable: true,
            int_enable: false,
            baud_rate: 115200,
            irq: Arc::new(AtomicBool::new(false)),
            echo_stdout: true,
            capture: None,
            link: None,
        }
    }

    pub fn write(&mut self, data: u8) {
        self.tx_buffer.push(data);
        self.tx_ready = false; // Not ready to transmit until the buffer is processed
        if self.echo_stdout {
            // UART carries bytes. Formatting `data as char` would re-encode every
            // byte >= 0x80, corrupting UTF-8 and binary output.
            write_host_byte(&mut std::io::stdout().lock(), data);
        }
        if let Some(capture) = &mut self.capture {
            capture.push(data);
        }
        if let Some(link) = &self.link {
            if link.send(data).is_err() {
                self.link = None;
            }
        }
        // Host output is synchronous: this byte has left the transmit queue.
        self.process_tx();
    }

    pub fn read(&mut self) -> Option<u8> {
        let data = self.rx_buffer.pop_front();
        self.update_rx();
        data
    }

    pub fn process_tx(&mut self) {
        if !self.tx_buffer.is_empty() {
            // Simulate sending data over the serial line
            let _data = self.tx_buffer.remove(0);
            // After processing, set tx_ready to true
            if self.tx_buffer.is_empty() {
                self.tx_ready = true;
            }
        }
    }

    pub fn receive_data(&mut self, data: u8) {
        self.rx_buffer.push_back(data);
        self.update_rx();
    }

    fn update_rx(&mut self) {
        self.rx_ready = !self.rx_buffer.is_empty();
        self.irq
            .store(self.int_enable && self.rx_ready, Ordering::Release);
    }

    fn rx_level(&self) -> u16 {
        self.rx_buffer.len().min(RX_DEPTH) as u16
    }

    /// Register value at `addr` other than DATA (which consumes input).
    fn register(&self, addr: u32) -> u8 {
        match addr {
            0x1 => u8::from(self.tx_ready) | (u8::from(self.rx_ready) << 1),
            0x2 => self.baud_rate as u8,
            // /ENABLE is reversed logic: 0 means enabled.
            0x3 => u8::from(!self.enable) | (u8::from(self.int_enable) << 1),
            0x4 => self.rx_level().min(255) as u8,
            0x5 => self.tx_buffer.len().min(255) as u8,
            0x8 => self.rx_level().to_be_bytes()[0],
            0x9 => self.rx_level().to_be_bytes()[1],
            // 0xA/0xB RX_OVERRUN: always 0, see the module comment.
            0xC => (RX_DEPTH as u16).to_be_bytes()[0],
            0xD => (RX_DEPTH as u16).to_be_bytes()[1],
            _ => 0,
        }
    }
}

/// Host side of a UART: shared with the device mapped on the bus.
#[derive(Clone)]
pub struct UartHandle {
    uart: Arc<Mutex<UART>>,
    connected: Arc<AtomicBool>,
}

impl UartHandle {
    /// A UART that neither reads stdin nor writes stdout.
    pub fn new() -> Self {
        let mut uart = UART::new();
        uart.echo_stdout = false;
        Self {
            uart: Arc::new(Mutex::new(uart)),
            connected: Arc::new(AtomicBool::new(false)),
        }
    }

    fn lock(&self) -> MutexGuard<'_, UART> {
        self.uart
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
    }

    pub(crate) fn irq_flag(&self) -> Arc<AtomicBool> {
        Arc::clone(&self.lock().irq)
    }

    /// Queue bytes arriving from the host.
    pub fn receive(&self, bytes: &[u8]) {
        let mut uart = self.lock();
        uart.rx_buffer.extend(bytes);
        uart.update_rx();
    }

    /// Keep a copy of everything the guest sends, for `captured`.
    pub fn enable_capture(&self) {
        self.lock().capture.get_or_insert_with(Vec::new);
    }

    pub fn captured(&self) -> Vec<u8> {
        self.lock().capture.clone().unwrap_or_default()
    }

    /// Take what was captured since the last call.
    pub fn take_captured(&self) -> Vec<u8> {
        self.lock().capture.as_mut().map(std::mem::take).unwrap_or_default()
    }

    pub fn set_echo_stdout(&self, echo: bool) {
        self.lock().echo_stdout = echo;
    }

    pub fn start_stdin_reader(&self) {
        let handle = self.clone();
        thread::spawn(move || {
            let stdin = std::io::stdin();
            let mut stdin = stdin.lock();
            let mut buf = [0u8; 1];
            while let Ok(1) = stdin.read(&mut buf) {
                handle.receive(&buf);
            }
        });
    }

    /// Serve the line on a loopback TCP port, one connection at a time. Guest
    /// output sent while nobody is connected is dropped, like an open cable.
    pub fn serve_tcp(&self, addr: &str) -> std::io::Result<SocketAddr> {
        let addr = addr
            .to_socket_addrs()?
            .find(|addr| addr.ip().is_loopback())
            .ok_or_else(|| {
                std::io::Error::new(
                    std::io::ErrorKind::InvalidInput,
                    "the UART is served on a loopback address only",
                )
            })?;
        let listener = TcpListener::bind(addr)?;
        let local = listener.local_addr()?;
        let handle = self.clone();
        thread::spawn(move || {
            for stream in listener.incoming().map_while(Result::ok) {
                handle.serve_connection(stream);
            }
        });
        Ok(local)
    }

    pub fn is_connected(&self) -> bool {
        self.connected.load(Ordering::Acquire)
    }

    /// Block until a TCP peer is connected.
    pub fn wait_for_connection(&self) {
        while !self.is_connected() {
            thread::sleep(Duration::from_millis(5));
        }
    }

    fn serve_connection(&self, mut stream: TcpStream) {
        let _ = stream.set_nodelay(true);
        let Ok(mut output) = stream.try_clone() else {
            return;
        };
        let (sender, receiver) = mpsc::channel::<u8>();
        self.lock().link = Some(sender);
        self.connected.store(true, Ordering::Release);
        let writer = thread::spawn(move || {
            while let Ok(first) = receiver.recv() {
                let mut bytes = vec![first];
                bytes.extend(receiver.try_iter().take(4095));
                if output.write_all(&bytes).is_err() {
                    break;
                }
            }
        });
        let mut buf = [0u8; 4096];
        loop {
            while self.lock().rx_buffer.len() >= HOST_BACKLOG {
                thread::sleep(Duration::from_millis(1));
            }
            match stream.read(&mut buf) {
                Ok(0) | Err(_) => break,
                Ok(n) => self.receive(&buf[..n]),
            }
        }
        self.connected.store(false, Ordering::Release);
        self.lock().link = None; // ends the writer
        let _ = writer.join();
    }
}

impl Default for UartHandle {
    fn default() -> Self {
        Self::new()
    }
}

/// Mirrors one guest UART byte to the host terminal. Guest output must never
/// take the emulator down: a Windows console rejects bytes that are not valid
/// UTF-8 (`InvalidData`), so such a byte is shown as U+FFFD, and any other host
/// I/O error (closed pipe etc.) is ignored. The guest still sees the byte sent.
fn write_host_byte<W: Write>(out: &mut W, data: u8) {
    match out.write_all(&[data]) {
        Err(e) if e.kind() == std::io::ErrorKind::InvalidData => {
            let _ = out.write_all("\u{FFFD}".as_bytes());
        }
        _ => {}
    }
    let _ = out.flush();
}

const UART_BASE_ADDR: u32 = 0x80040000; // Base address for the UART device

pub struct UARTDevice {
    handle: UartHandle,
}

impl UARTDevice {
    /// A UART whose output goes to stdout, optionally fed from stdin.
    pub fn new(with_stdin: bool) -> Self {
        let handle = UartHandle::new();
        handle.set_echo_stdout(true);
        if with_stdin {
            handle.start_stdin_reader();
        }
        Self { handle }
    }
}

/// Not `is_timing_insensitive`: reading DATA or writing CONTROL changes the
/// IRQ3 level, so the bus has to sample it after each access.
impl Device for UARTDevice {
    fn debug_read(&mut self, addr: u32) -> Option<u8> {
        // DATA_RW consumes RX data, so it has no passive snapshot equivalent.
        if addr == 0 {
            return None;
        }
        Some(self.handle.lock().register(addr))
    }

    fn read(&mut self, addr: u32) -> u8 {
        let mut uart = self.handle.lock();
        if addr == 0 {
            uart.read().unwrap_or(0)
        } else {
            uart.register(addr)
        }
    }

    fn write(&mut self, addr: u32, data: u8) {
        let mut uart = self.handle.lock();
        match addr {
            0x0 => uart.write(data),
            0x2 => uart.baud_rate = data as u32, // 8-bit value for simplicity
            0x3 => {
                uart.enable = (data & 0x01) == 0; // Reversed logic: 0 means enabled
                uart.int_enable = (data & 0x02) != 0;
                uart.update_rx();
            }
            _ => {
                // Ignore writes to unimplemented registers
            }
        }
    }

    fn size(&self) -> u32 {
        0x10 // Size of the UART device's register space (16 bytes)
    }
}

/// Map the UART that `handle` drives and connect its IRQ3 level.
pub fn connect_uart_handle(bus: &mut crate::bus::Bus, handle: &UartHandle) {
    {
        // A handle reused for a new machine starts like a reset UART.
        let mut uart = handle.lock();
        uart.int_enable = false;
        uart.update_rx();
    }
    bus.add_device(
        UART_BASE_ADDR,
        "PeC UART MMIO",
        Box::new(UARTDevice {
            handle: handle.clone(),
        }),
    );
    bus.attach_uart_irq(handle.irq_flag());
}

pub fn connect_uart(bus: &mut crate::bus::Bus) -> UartHandle {
    connect_uart_with_stdin(bus, true)
}

pub fn connect_uart_with_stdin(bus: &mut crate::bus::Bus, with_stdin: bool) -> UartHandle {
    let UARTDevice { handle } = UARTDevice::new(with_stdin);
    connect_uart_handle(bus, &handle);
    handle
}

#[cfg(test)]
mod tests {
    use super::write_host_byte;
    use std::io::{self, Write};

    /// Behaves like a Windows console: rejects a byte that is not ASCII.
    struct StrictConsole(Vec<u8>);

    impl Write for StrictConsole {
        fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
            if buf.iter().any(|&b| b >= 0x80) {
                return Err(io::Error::new(io::ErrorKind::InvalidData, "non-UTF-8"));
            }
            self.0.extend_from_slice(buf);
            Ok(buf.len())
        }
        fn flush(&mut self) -> io::Result<()> {
            Ok(())
        }
    }

    struct BrokenPipe;

    impl Write for BrokenPipe {
        fn write(&mut self, _: &[u8]) -> io::Result<usize> {
            Err(io::ErrorKind::BrokenPipe.into())
        }
        fn flush(&mut self) -> io::Result<()> {
            Err(io::ErrorKind::BrokenPipe.into())
        }
    }

    #[test]
    fn host_write_passes_bytes_through() {
        let mut out = Vec::new();
        for b in [b'A', 0xE3, 0x81, 0x82, 0xFF] {
            write_host_byte(&mut out, b);
        }
        assert_eq!(out, [b'A', 0xE3, 0x81, 0x82, 0xFF]);
    }

    #[test]
    fn rejected_byte_becomes_replacement_char_instead_of_panicking() {
        let mut out = StrictConsole(Vec::new());
        write_host_byte(&mut out, b'A');
        write_host_byte(&mut out, 0xFF);
        write_host_byte(&mut out, b'B');
        // The strict writer also rejects U+FFFD's bytes, so only ASCII survives.
        assert_eq!(out.0, b"AB");
    }

    #[test]
    fn other_host_errors_are_ignored() {
        write_host_byte(&mut BrokenPipe, b'A');
    }
}
