// The exact SDRAM timing model must acknowledge on the same clock as the FPGA
// RTL. The trace comes from `tools/sdram/gen_rtl_trace.py`.

use cpt32::sdram::{Access, SdramParams, SdramTiming, TimingModel};

#[test]
fn exact_model_matches_rtl_acknowledge_clocks() {
    let trace = include_str!("fixtures/sdram_rtl_trace.txt");
    let mut current = None;
    let mut model = None;
    let mut checked = 0;
    for line in trace.lines().filter(|line| !line.starts_with('#')) {
        let mut fields = line.split_whitespace();
        let mhz: u32 = fields.next().unwrap().parse().unwrap();
        let access = match fields.next().unwrap() {
            "read" => Access::Read,
            "write" => Access::Write,
            "fill" => Access::Fill,
            other => panic!("unknown access {other}"),
        };
        let at: u64 = fields.next().unwrap().parse().unwrap();
        let done: u64 = fields.next().unwrap().parse().unwrap();
        if current != Some(mhz) {
            current = Some(mhz);
            model = Some(SdramTiming::new(
                TimingModel::Exact,
                SdramParams::for_clock_mhz(f64::from(mhz)).unwrap(),
            ));
        }
        let actual = model.as_mut().unwrap().transaction(at, access);
        assert_eq!(actual, done, "{mhz} MHz {access:?} at clock {at}");
        checked += 1;
    }
    assert!(checked >= 1000, "trace too short: {checked}");
}
