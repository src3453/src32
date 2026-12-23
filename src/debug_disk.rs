//! Debug GUI window for the IDC disks: host cache, access times, guest load.

use std::collections::VecDeque;
use std::time::{Duration, Instant};

use cpt32::devices::pec::idc::idc::DriveType;
use cpt32::devices::pec::idc::stats::{DiskDebugInfo, Durations, HostImageStats};
use imgui::{Condition, ProgressBar, TableFlags, Ui};

use crate::debug_views::{HEADING, HISTORY};

/// "Recent" values cover intervals of this length.
const INTERVAL: Duration = Duration::from_millis(500);
/// Host time covered by the averages.
const AVERAGE_WINDOW: Duration = Duration::from_secs(30);
const MIB: f64 = 1_048_576.0;

/// What happened between two samples. Percentages; `None` without activity.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
struct Recent {
    hit: Option<f64>,
    /// Guest time with a command active.
    busy: f64,
    /// Host time the emulation waited for the image file.
    stalled: f64,
    /// Bytes per second of guest time.
    read_rate: f64,
    write_rate: f64,
}

impl Recent {
    /// `None` when the guest did not run or the counters were reset.
    fn between(old: &DiskDebugInfo, new: &DiskDebugInfo, elapsed: Duration) -> Option<Self> {
        if old.since_cycle != new.since_cycle || new.cycle <= old.cycle {
            return None;
        }
        let cycles = (new.cycle - old.cycle) as f64;
        let seconds = cycles / new.cycles_per_second as f64;
        let bytes = |before: u64, now: u64| (now - before) as f64 * 512.0 / seconds;
        let host = old.host.as_ref().zip(new.host.as_ref());
        Some(Self {
            hit: host.and_then(|(old, new)| {
                let accesses = new.cache.accesses() - old.cache.accesses();
                percent(new.cache.hits - old.cache.hits, accesses)
            }),
            busy: (new.guest.busy_cycles - old.guest.busy_cycles) as f64 / cycles * 100.0,
            stalled: host.map_or(0.0, |(old, new)| {
                (new.stalls.total - old.stalls.total) / elapsed.as_secs_f64() * 100.0
            }),
            read_rate: bytes(old.guest.sectors_read, new.guest.sectors_read),
            write_rate: bytes(old.guest.sectors_written, new.guest.sectors_written),
        })
    }
}

fn percent(part: u64, whole: u64) -> Option<f64> {
    (whole != 0).then(|| part as f64 * 100.0 / whole as f64)
}

#[derive(Default)]
struct Graphs {
    recent: Recent,
    /// Over `AVERAGE_WINDOW`, or since the window was opened.
    average: Recent,
    /// The samples of `AVERAGE_WINDOW`, oldest first.
    samples: VecDeque<(Instant, DiskDebugInfo)>,
    hit: VecDeque<f32>,
    busy: VecDeque<f32>,
    stalled: VecDeque<f32>,
}

impl Graphs {
    /// The average weighs busy intervals by their activity, because it
    /// compares the counters at both ends of the window.
    fn update_average(&mut self, now: Instant, disk: &DiskDebugInfo) {
        if self
            .samples
            .back()
            .is_some_and(|(_, old)| old.since_cycle != disk.since_cycle)
        {
            self.samples.clear();
            self.average = Recent::default();
        }
        self.samples.push_back((now, disk.clone()));
        while self
            .samples
            .get(1)
            .is_some_and(|(then, _)| now.duration_since(*then) >= AVERAGE_WINDOW)
        {
            self.samples.pop_front();
        }
        let (then, oldest) = &self.samples[0];
        if let Some(average) = Recent::between(oldest, disk, now.duration_since(*then)) {
            self.average = average;
        }
    }

    fn push(&mut self, recent: Recent) {
        let push = |history: &mut VecDeque<f32>, value: f64| {
            if history.len() == HISTORY {
                history.pop_front();
            }
            history.push_back(value as f32);
        };
        if let Some(hit) = recent.hit {
            push(&mut self.hit, hit);
        }
        push(&mut self.busy, recent.busy);
        push(&mut self.stalled, recent.stalled);
        self.recent = recent;
    }
}

#[derive(Default)]
pub struct DiskView {
    disks: Vec<DiskDebugInfo>,
    previous: Option<(Instant, Vec<DiskDebugInfo>)>,
    graphs: [Graphs; 4],
    reset_requested: bool,
}

impl DiskView {
    pub fn take_reset_request(&mut self) -> bool {
        std::mem::take(&mut self.reset_requested)
    }

    pub fn sample(&mut self, now: Instant, disks: Vec<DiskDebugInfo>) {
        let due = match &self.previous {
            Some((then, old)) if now.duration_since(*then) >= INTERVAL => {
                let elapsed = now.duration_since(*then);
                for new in &disks {
                    let old = old.iter().find(|old| old.slot == new.slot);
                    let recent = old.and_then(|old| Recent::between(old, new, elapsed));
                    if let Some(recent) = recent {
                        self.graphs[new.slot].push(recent);
                    }
                }
                true
            }
            Some(_) => false,
            None => true,
        };
        if due {
            for disk in &disks {
                self.graphs[disk.slot].update_average(now, disk);
            }
            self.previous = Some((now, disks.clone()));
        }
        self.disks = disks;
    }

    pub fn draw(&mut self, ui: &Ui, open: &mut bool) {
        ui.window("Disk I/O Statistics")
            .opened(open)
            .size([640.0, 620.0], Condition::FirstUseEver)
            .build(|| {
                if self.disks.is_empty() {
                    ui.text_disabled("No disk is connected.");
                    return;
                }
                if ui.button("Reset statistics") {
                    self.reset_requested = true;
                    self.graphs = Default::default();
                }
                for disk in &self.disks {
                    let _id = ui.push_id_usize(disk.slot);
                    draw_disk(ui, disk, &self.graphs[disk.slot]);
                }
            });
    }
}

fn draw_disk(ui: &Ui, disk: &DiskDebugInfo, graphs: &Graphs) {
    ui.separator();
    ui.text_colored(
        HEADING,
        format!(
            "Slot {}: {} {:.1} MiB, {}{}",
            disk.slot,
            match disk.kind {
                DriveType::Fdd => "FDD",
                DriveType::Hdd => "HDD",
            },
            f64::from(disk.capacity_sectors) * 512.0 / MIB,
            if disk.read_only {
                "read-only"
            } else {
                "read/write"
            },
            if disk.busy { "  [busy]" } else { "" },
        ),
    );

    let guest = &disk.guest;
    let recent = &graphs.recent;
    let cycles = (disk.cycle - disk.since_cycle).max(1) as f64;
    let clock = disk.cycles_per_second as f64;
    ui.text("Guest");
    bar(
        ui,
        Some(guest.busy_cycles as f64 / cycles * 100.0),
        &format!(
            "busy {:.2} s of {:.2} s (guest time), last 0.5 s: {:.1}%",
            guest.busy_cycles as f64 / clock,
            cycles / clock,
            recent.busy
        ),
    );
    bar(ui, Some(graphs.average.busy), "busy, 30 s average");
    plot(ui, "##busy", &graphs.busy);
    ui.text(format!(
        "Read {:.0} KB/s, write {:.0} KB/s  |  total {:.1} / {:.1} MiB  |  errors {}",
        recent.read_rate / 1000.0,
        recent.write_rate / 1000.0,
        guest.sectors_read as f64 * 512.0 / MIB,
        guest.sectors_written as f64 * 512.0 / MIB,
        guest.errors
    ));
    let commands = guest.reads.total + guest.writes.total;
    if commands > 0.0 {
        ui.text(format!(
            "Configured medium ({} ms + {} KB/s): {:.1}% of the command time",
            disk.access_latency_ms,
            disk.transfer_rate_bytes_per_second / 1000,
            guest.media_cycles as f64 / commands * 100.0
        ));
    }

    match &disk.host {
        Some(host) => draw_cache(ui, host, graphs),
        None => ui.text_disabled("Package disk: no host cache"),
    }

    let flags = TableFlags::BORDERS | TableFlags::ROW_BG | TableFlags::SIZING_STRETCH_PROP;
    let Some(_table) = ui.begin_table_with_flags("times", 5, flags) else {
        return;
    };
    for name in ["Access time (ms)", "Count", "Mean", "Jitter", "Max"] {
        ui.table_setup_column(name);
    }
    ui.table_headers_row();
    let ms = 1_000.0;
    let mut rows = vec![
        ("Guest READ command", &guest.reads, ms / clock),
        ("Guest WRITE command", &guest.writes, ms / clock),
    ];
    if let Some(host) = &disk.host {
        rows.push(("Host file read (64 KiB)", &host.reads, ms));
        rows.push(("Host file write", &host.writes, ms));
        rows.push(("Emulation stopped", &host.stalls, ms));
    }
    for (name, durations, scale) in rows {
        ui.table_next_row();
        for cell in time_cells(name, durations, scale) {
            ui.table_next_column();
            ui.text(cell);
        }
    }
}

fn draw_cache(ui: &Ui, host: &HostImageStats, graphs: &Graphs) {
    let cache = &host.cache;
    ui.text(format!(
        "Host cache: {}, {:.1} of {:.0} MiB used, {} evictions",
        host.strategy.to_uppercase(),
        host.cached_bytes as f64 / MIB,
        host.capacity_bytes as f64 / MIB,
        cache.evictions
    ));
    bar(
        ui,
        percent(cache.hits, cache.accesses()),
        &format!("hit rate: {} of {} blocks", cache.hits, cache.accesses()),
    );
    bar(ui, graphs.average.hit, "hit rate, 30 s average");
    plot(ui, "##hit", &graphs.hit);
    let share = |count| percent(count, cache.accesses()).unwrap_or(0.0);
    ui.text(format!(
        "Misses: {} read ahead in time ({:.1}%), {} waited for ({:.1}%)",
        cache.read_ahead,
        share(cache.read_ahead),
        cache.waited,
        share(cache.waited)
    ));
    ui.text(format!(
        "Emulation stopped by the host file: {:.1} ms in total, last 0.5 s: {:.1}%, 30 s average: {:.1}%",
        host.stalls.total * 1_000.0,
        graphs.recent.stalled,
        graphs.average.stalled
    ));
    plot(ui, "##stalled", &graphs.stalled);
}

fn time_cells(name: &str, durations: &Durations, scale: f64) -> [String; 5] {
    let cell = |value: Option<f64>| {
        value.map_or_else(|| "-".to_string(), |value| format!("{:.3}", value * scale))
    };
    [
        name.to_string(),
        durations.count.to_string(),
        cell(durations.mean()),
        cell(durations.deviation()),
        cell((durations.count != 0).then_some(durations.max)),
    ]
}

fn bar(ui: &Ui, percent: Option<f64>, label: &str) {
    ProgressBar::new((percent.unwrap_or(0.0) / 100.0) as f32)
        .size([160.0, 14.0])
        .overlay_text(percent.map_or_else(|| "-".to_string(), |p| format!("{p:.1}%")))
        .build(ui);
    ui.same_line();
    ui.text(label);
}

fn plot(ui: &Ui, id: &str, history: &VecDeque<f32>) {
    if history.is_empty() {
        return;
    }
    let values: Vec<f32> = history.iter().copied().collect();
    ui.plot_lines(id, &values)
        .scale_min(0.0)
        .scale_max(100.0)
        .graph_size([ui.content_region_avail()[0], 30.0])
        .build();
}

#[cfg(test)]
mod tests {
    use super::*;
    use cpt32::devices::pec::idc::stats::GuestDiskStats;

    fn disk(cycle: u128, busy_cycles: u128, hits: u64, waited: u64) -> DiskDebugInfo {
        let mut host = HostImageStats::default();
        host.cache.hits = hits;
        host.cache.waited = waited;
        host.stalls.total = waited as f64 * 0.01;
        DiskDebugInfo {
            slot: 1,
            kind: DriveType::Hdd,
            capacity_sectors: 1,
            read_only: false,
            transfer_rate_bytes_per_second: 1,
            access_latency_ms: 0,
            busy: false,
            writing: false,
            lba: None,
            cycle,
            since_cycle: 0,
            cycles_per_second: 1000,
            guest: GuestDiskStats {
                busy_cycles,
                sectors_read: hits + waited,
                ..Default::default()
            },
            host: Some(host),
        }
    }

    #[test]
    fn recent_values_come_from_the_last_interval() {
        let mut view = DiskView::default();
        let start = Instant::now();
        view.sample(start, vec![disk(1000, 900, 50, 50)]);
        // Too early: the totals move on, the recent values wait.
        view.sample(start + INTERVAL / 2, vec![disk(1200, 900, 50, 50)]);
        assert!(view.graphs[1].busy.is_empty());
        view.sample(start + INTERVAL, vec![disk(1500, 1000, 59, 51)]);
        let recent = view.graphs[1].recent;
        assert_eq!((recent.hit, recent.busy), (Some(90.0), 20.0));
        assert!((recent.stalled - 2.0).abs() < 1e-9);
        assert_eq!(recent.read_rate, 10.0 * 512.0 / 0.5);
        // Paused, then reset: no sample.
        view.sample(start + INTERVAL * 2, vec![disk(1500, 1000, 59, 51)]);
        let mut reset = disk(1600, 0, 0, 0);
        reset.since_cycle = 1600;
        view.sample(start + INTERVAL * 3, vec![reset]);
        assert_eq!(view.graphs[1].busy.len(), 1);
        assert_eq!(view.graphs[1].average, Recent::default());
    }

    #[test]
    fn averages_cover_the_last_thirty_seconds() {
        let mut view = DiskView::default();
        let start = Instant::now();
        let at = |second: u64| start + Duration::from_secs(second);
        // One busy second with misses, then idle time.
        view.sample(at(0), vec![disk(0, 0, 0, 0)]);
        view.sample(at(1), vec![disk(1000, 1000, 0, 10)]);
        view.sample(at(2), vec![disk(2000, 1000, 30, 10)]);
        let average = view.graphs[1].average;
        assert_eq!((average.hit, average.busy), (Some(75.0), 50.0));
        for second in 3..=30 {
            view.sample(at(second), vec![disk(second as u128 * 1000, 1000, 30, 10)]);
        }
        assert!((view.graphs[1].average.busy - 100.0 / 30.0).abs() < 1e-9);
        // The busy second leaves the window, then the accesses do.
        view.sample(at(31), vec![disk(31_000, 1000, 30, 10)]);
        let average = view.graphs[1].average;
        assert_eq!((average.hit, average.busy), (Some(100.0), 0.0));
        view.sample(at(32), vec![disk(32_000, 1000, 30, 10)]);
        assert_eq!(view.graphs[1].average.hit, None);
        assert_eq!(view.graphs[1].samples.len(), 31);
    }
}
