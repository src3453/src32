// Extension D (dispatch): issue state and timing of the experimental
// `dispatch` CPU. The instruction semantics stay in `cpu.rs`
// (doc/spec_CPU_dispatch.md).

/// Maximum number of execution units, reported by CPUID in R3.
pub const DISPATCH_WIDTH: u32 = 2;
/// CPU_FEATURES bit of Extension D.
pub const EXT_D: u32 = 0x1000;
pub(crate) const DIS_OPCODE: u8 = 0x26;
pub(crate) const REDIRECT_PENALTY: u32 = 2;

/// Counters of the `dispatch` CPU since construction or reset.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct DispatchStats {
    /// Cycles that issued at least one instruction.
    pub issue_cycles: u64,
    /// Issue cycles that carried two or more instructions.
    pub grouped_cycles: u64,
    /// Groups that needed more than one cycle.
    pub splits: u64,
    /// Load-use, multiply/divide and redirect cycles.
    pub stall_cycles: u64,
}

#[derive(Debug, Default)]
pub(crate) struct DispatchState {
    /// Instructions of the current `DIS` group that have not issued yet.
    pub remaining: u32,
    /// Penalty cycles to spend before the next issue.
    pub stall: u32,
    /// Registers loaded in the previous issue cycle, as a bit mask.
    pub loaded: u32,
    pub stats: DispatchStats,
}

/// What the grouping rules need to know about one instruction.
pub(crate) struct IssueInfo {
    pub reads: u32,
    pub writes: u32,
    pub memory: bool,
    /// Extra cycles of a multiply or divide.
    pub extra: u32,
    pub load: bool,
    pub groupable: bool,
}
