//! Main RAM timing of the FPGA SoC: one Winbond W9825G6KH-6 module behind
//! `sdram_shared` / `sdram_ctrl` (`doc/spec_SDRAM_timing.md`).
//!
//! Two models share the same parameters:
//! - [`TimingModel::Exact`] steps the arbiter and controller state machines
//!   clock by clock and matches the RTL acknowledge cycles.
//! - [`TimingModel::Simple`] charges a constant per access plus the average
//!   refresh wait.
//!
//! Only timing is modelled. Data always comes from the emulator bus. Every
//! RTL transaction ends with an auto-precharge, so addresses do not matter.

use std::path::Path;

/// Largest clock the -6 speed grade allows (tCK 6 ns at CL3).
pub const MAX_CLOCK_MHZ: f64 = 166.0;
/// Above this the RTL uses CAS latency 3.
const CL2_MAX_HZ: u64 = 66_700_000;
/// Cycles from the sampled final acknowledge until the arbiter accepts again.
const TURNAROUND: u64 = 2;
/// L1 miss: lookup before the fill request (cycles) and after the last word.
const FILL_ISSUE: u64 = 2;
const FILL_RETRY: u64 = 1;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TimingModel {
    Simple,
    Exact,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Access {
    /// One 32-bit word (uncached load or fetch).
    Read,
    /// One 32-bit write-through store.
    Write,
    /// One 32-byte L1 line.
    Fill,
}

/// Controller parameters in clock cycles.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct SdramParams {
    pub clock_hz: u64,
    pub cas: u64,
    pub t_rcd: u64,
    pub t_rp: u64,
    pub t_rc: u64,
    pub t_wr: u64,
}

impl SdramParams {
    /// The RTL defaults, raised where the -6 datasheet (ns) needs more cycles
    /// at this clock.
    pub fn for_clock_mhz(mhz: f64) -> Result<Self, String> {
        if !(1.0..=MAX_CLOCK_MHZ).contains(&mhz) {
            return Err(format!(
                "SDRAM clock must be between 1 and {MAX_CLOCK_MHZ} MHz (got {mhz})"
            ));
        }
        let clock_hz = (mhz * 1e6).round() as u64;
        let cycles = |ns: u64| (ns * clock_hz).div_ceil(1_000_000_000);
        Ok(Self {
            clock_hz,
            cas: if clock_hz > CL2_MAX_HZ { 3 } else { 2 },
            t_rcd: cycles(15).max(1),
            t_rp: cycles(15).max(1),
            t_rc: cycles(60).max(4),
            t_wr: 2,
        })
    }

    fn refresh_interval(&self) -> u64 {
        self.clock_hz / 1000 * 64 / 8192
    }

    /// Controller cycle that captures the first half-word (`CAP0`).
    fn cap0(&self) -> u64 {
        self.t_rcd + self.cas + 2
    }

    /// Cycles from presenting a request to an idle controller until its final
    /// acknowledge is visible.
    pub fn idle_latency(&self, access: Access) -> u64 {
        match access {
            Access::Read => self.cap0() + 3,
            Access::Fill => self.cap0() + 17,
            Access::Write => self.t_rcd + self.t_wr + 3,
        }
    }

    /// Cycles the controller is busy refreshing both chips.
    pub fn refresh_busy(&self) -> u64 {
        2 * (self.t_rc - 1) + 1
    }

    /// Clock period of back-to-back transactions of one kind, without refresh.
    pub fn back_to_back_period(&self, access: Access) -> u64 {
        self.idle_latency(access) + TURNAROUND
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Arbiter {
    Idle,
    Run,
    Gap,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Controller {
    Idle,
    Read,
    Write,
    Refresh,
}

/// Register-level port of `sdram_shared` (CPU master only) and `sdram_ctrl`.
#[derive(Debug, Clone)]
struct Rtl {
    p: SdramParams,
    /// Number of clock edges processed.
    edge: u64,
    arbiter: Arbiter,
    sd_req: bool,
    kind: Access,
    words: u32,
    ctrl: Controller,
    cycle: u64,
    ack: bool,
    ref_cnt: u64,
    ref_due: bool,
    ref_urgent: bool,
    second_chip: bool,
}

impl Rtl {
    fn new(p: SdramParams) -> Self {
        Self {
            p,
            edge: 0,
            arbiter: Arbiter::Idle,
            sd_req: false,
            kind: Access::Read,
            words: 0,
            ctrl: Controller::Idle,
            cycle: 0,
            ack: false,
            ref_cnt: 0,
            ref_due: false,
            ref_urgent: false,
            second_chip: false,
        }
    }

    /// One clock edge with the master's request (`None` = `c_req` low).
    fn tick(&mut self, request: Option<Access>) {
        let (arbiter, sd_req, ack, cycle, ref_cnt) = (
            self.arbiter,
            self.sd_req,
            self.ack,
            self.cycle,
            self.ref_cnt,
        );
        let (ref_due, ref_urgent) = (self.ref_due, self.ref_urgent);
        let p = self.p;

        // sdram_shared
        match arbiter {
            Arbiter::Idle => {
                if let Some(kind) = request {
                    self.kind = kind;
                    self.words = 0;
                    self.sd_req = true;
                    self.arbiter = Arbiter::Run;
                }
            }
            Arbiter::Run => {
                if ack {
                    self.words += 1;
                    if self.kind != Access::Fill || self.words == 8 {
                        self.sd_req = false;
                        self.arbiter = Arbiter::Gap;
                    }
                }
            }
            Arbiter::Gap => self.arbiter = Arbiter::Idle,
        }

        // sdram_ctrl
        self.ack = false;
        self.cycle = (cycle + 1).min(31);
        self.ref_cnt = ref_cnt + 1;
        // The RTL compares an 11-bit counter; above ~131 MHz twice the
        // interval no longer fits there, which is not reproduced here.
        self.ref_due = ref_cnt >= p.refresh_interval();
        self.ref_urgent = ref_cnt >= 2 * p.refresh_interval();
        match self.ctrl {
            Controller::Idle => {
                if (ref_due && !sd_req) || ref_urgent {
                    self.ref_cnt = 0;
                    self.cycle = 1;
                    self.second_chip = false;
                    self.ctrl = Controller::Refresh;
                } else if sd_req && !ack {
                    self.cycle = 1;
                    self.ctrl = if self.kind == Access::Write {
                        Controller::Write
                    } else {
                        Controller::Read
                    };
                }
            }
            Controller::Read => {
                let cap0 = p.cap0();
                if self.kind == Access::Fill {
                    if cycle >= cap0 && cycle < cap0 + 16 && (cycle - cap0) % 2 == 1 {
                        self.ack = true;
                        if cycle == cap0 + 15 {
                            self.ctrl = Controller::Idle;
                        }
                    }
                } else if cycle == cap0 + 1 {
                    self.ack = true;
                    self.ctrl = Controller::Idle;
                }
            }
            Controller::Write => {
                if cycle == p.t_rcd + 1 + p.t_wr {
                    self.ack = true;
                }
                if cycle == p.t_rcd + 2 + p.t_wr + p.t_rp {
                    self.ctrl = Controller::Idle;
                }
            }
            Controller::Refresh => {
                if cycle == p.t_rc - 1 {
                    if self.second_chip {
                        self.ctrl = Controller::Idle;
                    } else {
                        self.second_chip = true;
                        self.cycle = 1;
                    }
                }
            }
        }
        self.edge += 1;
    }

    /// Run with no request up to `edge`, skipping whole refresh periods.
    fn idle_until(&mut self, edge: u64) {
        // Idle period between two refreshes: the interval plus the two
        // registers (`ref_due`, then the state change).
        let period = self.p.refresh_interval() + 2;
        let mut synchronized = false;
        while self.edge < edge {
            if synchronized && edge - self.edge > period {
                self.edge += (edge - self.edge) / period * period;
                synchronized = false;
                continue;
            }
            let was_idle = self.ctrl == Controller::Idle;
            self.tick(None);
            // A refresh just started from a quiet arbiter: the state now
            // repeats every `period` edges.
            if was_idle && self.ctrl == Controller::Refresh && self.arbiter == Arbiter::Idle {
                synchronized = true;
            }
        }
    }

    /// Present `access` at clock `at` (or when the previous transaction has
    /// been sampled). Returns the clock at which the final ack is visible.
    fn run(&mut self, at: u64, access: Access) -> u64 {
        self.idle_until(at);
        let mut words = if access == Access::Fill { 8 } else { 1 };
        loop {
            self.tick(Some(access));
            // `ack` is the value visible during clock `self.edge`.
            if self.ack && self.arbiter == Arbiter::Run {
                words -= 1;
                if words == 0 {
                    let done = self.edge;
                    // The edge that samples the ack, request still high.
                    self.tick(Some(access));
                    return done;
                }
            }
        }
    }
}

#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct AccessStats {
    pub count: u64,
    /// Sum of the CPU stall cycles charged for these accesses.
    pub stall_cycles: u64,
    pub max_stall: u64,
}

#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct SdramStats {
    pub reads: AccessStats,
    pub writes: AccessStats,
    pub fills: AccessStats,
}

#[derive(Debug, Clone)]
pub struct SdramTiming {
    model: TimingModel,
    rtl: Rtl,
    /// Simple model: first clock at which the arbiter accepts a request.
    ready: u64,
    /// Simple model: refresh wait owed, in units of 1/(2 * interval) cycles.
    refresh_debt: u64,
    stats: SdramStats,
}

impl SdramTiming {
    pub fn new(model: TimingModel, params: SdramParams) -> Self {
        Self {
            model,
            rtl: Rtl::new(params),
            ready: 0,
            refresh_debt: 0,
            stats: SdramStats::default(),
        }
    }

    pub fn model(&self) -> TimingModel {
        self.model
    }

    pub fn params(&self) -> SdramParams {
        self.rtl.p
    }

    pub fn stats(&self) -> SdramStats {
        self.stats
    }

    pub fn reset(&mut self) {
        *self = Self::new(self.model, self.rtl.p);
    }

    /// Memory-side transaction presented at clock `at`. Returns the clock at
    /// which its final acknowledge is visible.
    pub fn transaction(&mut self, at: u64, access: Access) -> u64 {
        match self.model {
            TimingModel::Exact => self.rtl.run(at, access),
            TimingModel::Simple => {
                let p = self.rtl.p;
                let busy = p.refresh_busy();
                // A request arriving at a random phase waits busy..1 cycles
                // when it meets a refresh.
                self.refresh_debt += busy * (busy + 1);
                let unit = 2 * (p.refresh_interval() + 2);
                let refresh_wait = self.refresh_debt / unit;
                self.refresh_debt %= unit;
                let done = at.max(self.ready) + refresh_wait + p.idle_latency(access);
                self.ready = done + TURNAROUND;
                done
            }
        }
    }

    /// Pipeline stall for an access the CPU makes at clock `now`, on top of
    /// the one cycle an L1 hit takes.
    pub fn stall(&mut self, now: u64, access: Access) -> u32 {
        let stall = match access {
            // The L1 detects the miss first and re-reads the line afterwards.
            Access::Fill => self.transaction(now + FILL_ISSUE, access) + FILL_RETRY - now,
            // Uncached and write-through accesses pass straight to the bus.
            Access::Read | Access::Write => self.transaction(now, access) - now - 1,
        };
        let stats = match access {
            Access::Read => &mut self.stats.reads,
            Access::Write => &mut self.stats.writes,
            Access::Fill => &mut self.stats.fills,
        };
        stats.count += 1;
        stats.stall_cycles += stall;
        stats.max_stall = stats.max_stall.max(stall);
        u32::try_from(stall).unwrap_or(u32::MAX)
    }
}

/// The `sdram` section of `config_path`; `None` when absent or `model: off`.
pub fn sdram_from_config(config_path: &Path) -> Result<Option<SdramTiming>, String> {
    let contents = match std::fs::read_to_string(config_path) {
        Ok(contents) => contents,
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(format!("cannot read {}: {error}", config_path.display())),
    };
    sdram_from_yaml(&contents)
}

pub fn sdram_from_yaml(contents: &str) -> Result<Option<SdramTiming>, String> {
    if contents.trim().is_empty() {
        return Ok(None);
    }
    let root: yaml_serde::Value =
        yaml_serde::from_str(contents).map_err(|error| format!("invalid YAML: {error}"))?;
    let Some(section) = root.get("sdram") else {
        return Ok(None);
    };
    let table = section.as_mapping().ok_or("`sdram` must be a mapping")?;
    for key in table.keys() {
        if !matches!(key.as_str(), Some("model" | "clock_mhz")) {
            return Err(format!("unknown key in `sdram`: {key:?}"));
        }
    }
    let model = match table.get("model").map(|value| value.as_str()) {
        None => return Ok(None),
        Some(Some("off")) => return Ok(None),
        Some(Some("simple")) => TimingModel::Simple,
        Some(Some("exact")) => TimingModel::Exact,
        Some(_) => return Err("`sdram.model` must be off, simple or exact".into()),
    };
    let mhz = match table.get("clock_mhz") {
        // The CPU and SDRAM share one clock: default to `cpu.clock_mhz`.
        None => crate::cpu_select::master_clock_from_yaml(contents)?
            .map_or(48.0, |hz| f64::from(hz) / 1e6),
        Some(value) => value.as_f64().ok_or("`sdram.clock_mhz` must be a number")?,
    };
    Ok(Some(SdramTiming::new(
        model,
        SdramParams::for_clock_mhz(mhz)?,
    )))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn params(mhz: f64) -> SdramParams {
        SdramParams::for_clock_mhz(mhz).unwrap()
    }

    #[test]
    fn board_clock_uses_the_rtl_parameters() {
        let p = params(48.0);
        assert_eq!((p.cas, p.t_rcd, p.t_rp, p.t_rc, p.t_wr), (2, 1, 1, 4, 2));
        assert_eq!(p.refresh_interval(), 375);
        assert_eq!(p.idle_latency(Access::Read), 8);
        assert_eq!(p.idle_latency(Access::Write), 6);
        assert_eq!(p.idle_latency(Access::Fill), 22);
        let fast = params(100.0);
        assert_eq!((fast.cas, fast.t_rcd, fast.t_rp, fast.t_rc), (3, 2, 2, 6));
        assert!(SdramParams::for_clock_mhz(200.0).is_err());
    }

    #[test]
    fn idle_accesses_agree_between_models() {
        for mhz in [25.0, 48.0, 100.0, 133.0] {
            for access in [Access::Read, Access::Write, Access::Fill] {
                for model in [TimingModel::Simple, TimingModel::Exact] {
                    let mut t = SdramTiming::new(model, params(mhz));
                    assert_eq!(
                        t.transaction(10, access) - 10,
                        params(mhz).idle_latency(access),
                        "{model:?} {access:?} {mhz}"
                    );
                }
            }
        }
    }

    /// Stall cycles measured on `src32_l1` + `sdram_shared` in simulation at
    /// 48 MHz (miss acknowledged in cycle 26, a hit in cycle 1).
    #[test]
    fn stalls_match_the_rtl_l1() {
        for model in [TimingModel::Simple, TimingModel::Exact] {
            for (access, stall) in [(Access::Fill, 25), (Access::Write, 5), (Access::Read, 7)] {
                let mut t = SdramTiming::new(model, params(48.0));
                assert_eq!(t.stall(20, access), stall, "{model:?} {access:?}");
            }
        }
    }

    #[test]
    fn idle_skip_matches_single_stepping() {
        for gap in [1, 376, 377, 378, 754, 5_000, 123_457] {
            let mut stepped = Rtl::new(params(48.0));
            let mut skipped = stepped.clone();
            for _ in 0..gap {
                stepped.tick(None);
            }
            skipped.idle_until(gap);
            for offset in 0..800 {
                assert_eq!(
                    stepped.clone().run(gap + offset, Access::Read),
                    skipped.clone().run(gap + offset, Access::Read),
                    "gap {gap} offset {offset}"
                );
            }
        }
    }

    #[test]
    fn simple_throughput_is_close_to_exact() {
        for access in [Access::Read, Access::Write, Access::Fill] {
            let mut ends = [0; 2];
            for (end, model) in ends
                .iter_mut()
                .zip([TimingModel::Simple, TimingModel::Exact])
            {
                let mut t = SdramTiming::new(model, params(48.0));
                for _ in 0..10_000 {
                    *end = t.transaction(*end, access);
                }
            }
            let error = (ends[0] as f64 / ends[1] as f64 - 1.0).abs();
            assert!(error < 0.02, "{access:?}: {ends:?}");
        }
    }

    #[test]
    fn config_section() {
        assert!(sdram_from_yaml("").unwrap().is_none());
        assert!(sdram_from_yaml("sdram:\n  model: off\n").unwrap().is_none());
        let t = sdram_from_yaml("sdram:\n  model: exact\n  clock_mhz: 96\n")
            .unwrap()
            .unwrap();
        assert_eq!(t.model(), TimingModel::Exact);
        assert_eq!(t.params().clock_hz, 96_000_000);
        assert!(sdram_from_yaml("sdram:\n  model: fast\n").is_err());
        assert!(sdram_from_yaml("sdram:\n  model: simple\n  mhz: 1\n").is_err());
    }
}
