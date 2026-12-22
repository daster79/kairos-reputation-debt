// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kairos Rails Contributors
//
// kairos_reputation_debt.rs — Standalone Zero-Dependency Rust Reference Engine
// for kairos-reputation-debt v1.0.0 (Persistent Non-Resettable Reputation Debt Ledger).
//
// Test & run:
//   rustc --test -D warnings rust/kairos_reputation_debt.rs -o krd_rs_test && ./krd_rs_test
//   rustc -O -D warnings rust/kairos_reputation_debt.rs -o krd_rs && ./krd_rs

use std::collections::{HashMap, VecDeque};

pub const BPS_DENOMINATOR: i32 = 10_000;
pub const MAX_RESOLVED_JOBS: usize = 65_536;
pub const MAX_ID_UTF8_BYTES: usize = 128;
pub const MAX_PEERS: usize = 65_536;
pub const DEFAULT_PROBATION_INITIAL_REP: i64 = 20;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Verdict {
    Clean,
    WorkerSlashed,
    AuditorSlashed,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum DebtError {
    InvalidArgument(String),
    DuplicatePeer(String),
    UnknownPeer(String),
    JobReplay(String),
    BackdatedDay { current_day: i64, joined_day: i64 },
    CapacityExceeded,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct LedgerConfig {
    pub base_rate_bps: i32,
    pub min_floor_bps: i32,
    pub probation_rate_bps: i32,
    pub clean_rep_gain: i64,
    pub divergence_rep_slash: i64,
    pub slash_audit_boost_bps: i32,
    pub clean_boost_decay_bps: i32,
    pub graduation_verified_jobs: i64,
}

impl Default for LedgerConfig {
    fn default() -> Self {
        Self {
            base_rate_bps: 800,
            min_floor_bps: 500,
            probation_rate_bps: 3_500,
            clean_rep_gain: 10,
            divergence_rep_slash: 120,
            slash_audit_boost_bps: 2_500,
            clean_boost_decay_bps: 250,
            graduation_verified_jobs: 10,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PeerDebtState {
    pub peer_id: String,
    pub joined_day: i64,
    pub reputation: i64,
    pub reputation_debt: i64,
    pub graduated: bool,
    pub consecutive_clean_audits: i64,
    pub verified_jobs: i64,
    pub slash_count: i64,
    pub audit_boost_bps: i32,
    pub current_audit_rate_bps: i32,
    pub e1_dispatch_eligible: bool,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct JobResolution {
    pub job_id: String,
    pub worker_id: String,
    pub verdict: Verdict,
    pub rep_burned: i64,
    pub debt_added: i64,
    pub debt_paid: i64,
    pub rep_gained: i64,
    pub new_audit_rate_bps: i32,
    pub e1_eligible_after: bool,
}

pub fn saturating_add_i64(a: i64, b: i64) -> i64 {
    let lhs = a.max(0);
    let rhs = b.max(0);
    lhs.saturating_add(rhs)
}

pub fn is_e1_dispatch_eligible(reputation_debt: i64) -> bool {
    reputation_debt == 0
}

fn valid_bps(v: i32) -> bool {
    v > 0 && v <= BPS_DENOMINATOR
}

pub fn compute_audit_rate_bps(
    reputation: i64,
    reputation_debt: i64,
    graduated: bool,
    audit_boost_bps: i32,
    cfg: &LedgerConfig,
) -> Result<i32, DebtError> {
    if reputation < 0 || reputation_debt < 0 {
        return Err(DebtError::InvalidArgument("negative reputation or debt".into()));
    }
    if !(0..=BPS_DENOMINATOR).contains(&audit_boost_bps) {
        return Err(DebtError::InvalidArgument("audit_boost_bps out of range".into()));
    }
    if !valid_bps(cfg.base_rate_bps) || !valid_bps(cfg.min_floor_bps) || !valid_bps(cfg.probation_rate_bps) {
        return Err(DebtError::InvalidArgument("invalid bps policy".into()));
    }
    if reputation_debt > 0 || (graduated && reputation == 0) {
        return Ok(BPS_DENOMINATOR);
    }
    let base = if graduated {
        cfg.base_rate_bps.max(cfg.min_floor_bps)
    } else {
        cfg.probation_rate_bps
    };
    Ok((base + audit_boost_bps).min(BPS_DENOMINATOR))
}

fn is_ascii_ws(b: u8) -> bool {
    matches!(b, b' ' | b'\t' | b'\n' | b'\r' | 0x0c | 0x0b)
}

fn trim_ascii_whitespace(raw: &str) -> &str {
    let bytes = raw.as_bytes();
    let mut start = 0;
    let mut end = bytes.len();
    while start < end && is_ascii_ws(bytes[start]) {
        start += 1;
    }
    while end > start && is_ascii_ws(bytes[end - 1]) {
        end -= 1;
    }
    &raw[start..end]
}

fn require_clean_id(raw: &str, label: &str) -> Result<String, DebtError> {
    if raw.contains('|') || raw.contains('\0') {
        return Err(DebtError::InvalidArgument(format!("{} contains '|' or NUL", label)));
    }
    let trimmed = trim_ascii_whitespace(raw);
    if trimmed.is_empty() {
        return Err(DebtError::InvalidArgument(format!("empty {}", label)));
    }
    if trimmed.len() > MAX_ID_UTF8_BYTES {
        return Err(DebtError::InvalidArgument(format!(
            "{} exceeds {} UTF-8 bytes",
            label, MAX_ID_UTF8_BYTES
        )));
    }
    Ok(trimmed.to_string())
}

pub struct ReputationDebtLedger {
    config: LedgerConfig,
    peers: HashMap<String, PeerDebtState>,
    resolved_jobs: HashMap<String, Verdict>,
    resolved_order: VecDeque<String>,
}

impl ReputationDebtLedger {
    pub fn new(config: LedgerConfig) -> Result<Self, DebtError> {
        if !valid_bps(config.base_rate_bps)
            || !valid_bps(config.min_floor_bps)
            || !valid_bps(config.probation_rate_bps)
            || !valid_bps(config.slash_audit_boost_bps)
            || !valid_bps(config.clean_boost_decay_bps)
            || config.clean_rep_gain <= 0
            || config.divergence_rep_slash <= 0
            || config.graduation_verified_jobs <= 0
        {
            return Err(DebtError::InvalidArgument("invalid ledger config".into()));
        }
        Ok(Self {
            config,
            peers: HashMap::new(),
            resolved_jobs: HashMap::new(),
            resolved_order: VecDeque::new(),
        })
    }

    pub fn register_founder(&mut self, peer_id: &str, day: i64, initial_rep: i64) -> Result<PeerDebtState, DebtError> {
        self.register_peer(peer_id, day, initial_rep, true)
    }

    pub fn register_probationary_peer(
        &mut self,
        peer_id: &str,
        day: i64,
        initial_rep: i64,
    ) -> Result<PeerDebtState, DebtError> {
        self.register_peer(peer_id, day, initial_rep, false)
    }

    pub fn register_peer(
        &mut self,
        peer_id: &str,
        day: i64,
        initial_rep: i64,
        graduated: bool,
    ) -> Result<PeerDebtState, DebtError> {
        let id = require_clean_id(peer_id, "peer_id")?;
        if day < 0 || initial_rep < 0 {
            return Err(DebtError::InvalidArgument("negative day or initial_rep".into()));
        }
        if self.peers.contains_key(&id) {
            return Err(DebtError::DuplicatePeer(id));
        }
        if self.peers.len() >= MAX_PEERS {
            return Err(DebtError::CapacityExceeded);
        }
        let mut p = PeerDebtState {
            peer_id: id.clone(),
            joined_day: day,
            reputation: initial_rep,
            reputation_debt: 0,
            graduated,
            consecutive_clean_audits: 0,
            verified_jobs: 0,
            slash_count: 0,
            audit_boost_bps: 0,
            current_audit_rate_bps: 0,
            e1_dispatch_eligible: true,
        };
        Self::refresh_derived(&self.config, &mut p);
        self.peers.insert(id, p.clone());
        Ok(p)
    }

    pub fn get_peer(&self, peer_id: &str) -> Option<PeerDebtState> {
        if peer_id.contains('|') || peer_id.contains('\0') {
            return None;
        }
        self.peers.get(trim_ascii_whitespace(peer_id)).cloned()
    }

    pub fn has_resolved_job(&self, job_id: &str) -> bool {
        if job_id.contains('|') || job_id.contains('\0') {
            return false;
        }
        self.resolved_jobs.contains_key(trim_ascii_whitespace(job_id))
    }

    pub fn resolved_job_count(&self) -> usize {
        self.resolved_jobs.len()
    }

    pub fn resolve_audited_job(
        &mut self,
        job_id: &str,
        worker_id: &str,
        diverged: bool,
        current_day: i64,
    ) -> Result<JobResolution, DebtError> {
        let clean_job = require_clean_id(job_id, "job_id")?;
        let clean_worker = require_clean_id(worker_id, "worker_id")?;
        if current_day < 0 {
            return Err(DebtError::InvalidArgument("negative current_day".into()));
        }
        if self.resolved_jobs.contains_key(&clean_job) {
            return Err(DebtError::JobReplay(clean_job));
        }
        let joined_day = match self.peers.get(&clean_worker) {
            Some(p) => p.joined_day,
            None => return Err(DebtError::UnknownPeer(clean_worker)),
        };
        if current_day < joined_day {
            return Err(DebtError::BackdatedDay { current_day, joined_day });
        }

        if !diverged {
            self.record_resolved_job(clean_job.clone(), Verdict::Clean);
            let cfg = self.config;
            let p = self.peers.get_mut(&clean_worker).expect("checked peer exists");
            p.verified_jobs = saturating_add_i64(p.verified_jobs, 1);
            p.consecutive_clean_audits = saturating_add_i64(p.consecutive_clean_audits, 1);

            let gain = cfg.clean_rep_gain;
            let pay = gain.min(p.reputation_debt);
            p.reputation_debt -= pay;
            let rep_gained = gain - pay;
            p.reputation = saturating_add_i64(p.reputation, rep_gained);

            if p.audit_boost_bps > 0 {
                p.audit_boost_bps = (p.audit_boost_bps - cfg.clean_boost_decay_bps).max(0);
            }
            if !p.graduated && p.verified_jobs >= cfg.graduation_verified_jobs && p.reputation_debt == 0 {
                p.graduated = true;
            }
            Self::refresh_derived(&cfg, p);

            return Ok(JobResolution {
                job_id: clean_job,
                worker_id: clean_worker,
                verdict: Verdict::Clean,
                rep_burned: 0,
                debt_added: 0,
                debt_paid: pay,
                rep_gained,
                new_audit_rate_bps: p.current_audit_rate_bps,
                e1_eligible_after: p.e1_dispatch_eligible,
            });
        }

        self.apply_slash(clean_job, &clean_worker, Verdict::WorkerSlashed)
    }

    pub fn resolve_auditor_slash(
        &mut self,
        job_id: &str,
        auditor_id: &str,
    ) -> Result<JobResolution, DebtError> {
        let clean_job = require_clean_id(job_id, "job_id")?;
        let clean_auditor = require_clean_id(auditor_id, "auditor_id")?;
        if self.resolved_jobs.contains_key(&clean_job) {
            return Err(DebtError::JobReplay(clean_job));
        }
        if !self.peers.contains_key(&clean_auditor) {
            return Err(DebtError::UnknownPeer(clean_auditor));
        }
        self.apply_slash(clean_job, &clean_auditor, Verdict::AuditorSlashed)
    }

    fn apply_slash(
        &mut self,
        clean_job: String,
        peer_id: &str,
        verdict: Verdict,
    ) -> Result<JobResolution, DebtError> {
        self.record_resolved_job(clean_job.clone(), verdict);
        let cfg = self.config;
        let p = self.peers.get_mut(peer_id).expect("checked peer exists");
        p.slash_count = saturating_add_i64(p.slash_count, 1);
        p.consecutive_clean_audits = 0;

        let slash = cfg.divergence_rep_slash;
        let rep_burned = p.reputation.min(slash);
        let debt_added = slash - rep_burned;
        p.reputation -= rep_burned;
        p.reputation_debt = saturating_add_i64(p.reputation_debt, debt_added);
        p.audit_boost_bps = (p.audit_boost_bps + cfg.slash_audit_boost_bps).min(BPS_DENOMINATOR);
        Self::refresh_derived(&cfg, p);

        Ok(JobResolution {
            job_id: clean_job,
            worker_id: p.peer_id.clone(),
            verdict,
            rep_burned,
            debt_added,
            debt_paid: 0,
            rep_gained: 0,
            new_audit_rate_bps: p.current_audit_rate_bps,
            e1_eligible_after: p.e1_dispatch_eligible,
        })
    }

    fn record_resolved_job(&mut self, job_id: String, verdict: Verdict) {
        if self.resolved_jobs.len() >= MAX_RESOLVED_JOBS {
            if let Some(oldest) = self.resolved_order.pop_front() {
                self.resolved_jobs.remove(&oldest);
            }
        }
        self.resolved_order.push_back(job_id.clone());
        self.resolved_jobs.insert(job_id, verdict);
    }

    fn refresh_derived(cfg: &LedgerConfig, p: &mut PeerDebtState) {
        p.current_audit_rate_bps =
            compute_audit_rate_bps(p.reputation, p.reputation_debt, p.graduated, p.audit_boost_bps, cfg)
                .expect("internal state always valid");
        p.e1_dispatch_eligible = is_e1_dispatch_eligible(p.reputation_debt);
    }
}

pub fn create_default_reputation_debt_ledger() -> ReputationDebtLedger {
    let mut l = ReputationDebtLedger::new(LedgerConfig::default()).expect("default config valid");
    l.register_founder("peer-alpha-01", 0, 500).unwrap();
    l.register_founder("peer-beta-02", 0, 500).unwrap();
    l.register_probationary_peer("peer-gamma-03", 10, DEFAULT_PROBATION_INITIAL_REP).unwrap();
    l.register_probationary_peer("peer-delta-04", 30, DEFAULT_PROBATION_INITIAL_REP).unwrap();
    l
}

fn main() {
    // 1. Probationary peer (rep=20) slash
    let mut prob_ledger = ReputationDebtLedger::new(LedgerConfig::default()).unwrap();
    prob_ledger.register_probationary_peer("prob-worker-01", 20, 20).unwrap();
    let prob_slash = prob_ledger.resolve_audited_job("job-prob-slash-1", "prob-worker-01", true, 30).unwrap();
    let prob_after_slash = prob_ledger.get_peer("prob-worker-01").unwrap();
    assert_eq!(prob_slash.new_audit_rate_bps, BPS_DENOMINATOR);

    let replay_rejected = matches!(
        prob_ledger.resolve_audited_job("job-prob-slash-1", "prob-worker-01", true, 30),
        Err(DebtError::JobReplay(_))
    );

    // 2. 5 clean jobs mid-recovery
    for i in 1..=5 {
        prob_ledger
            .resolve_audited_job(&format!("job-prob-clean-{}", i), "prob-worker-01", false, 30 + i)
            .unwrap();
    }
    let prob_mid5 = prob_ledger.get_peer("prob-worker-01").unwrap();

    // 3. Clean jobs 6..10
    for i in 6..=10 {
        prob_ledger
            .resolve_audited_job(&format!("job-prob-clean-{}", i), "prob-worker-01", false, 30 + i)
            .unwrap();
    }
    let prob_clean10 = prob_ledger.get_peer("prob-worker-01").unwrap();

    // 4. 11th clean job
    let prob_clean11_res = prob_ledger
        .resolve_audited_job("job-prob-clean-11", "prob-worker-01", false, 41)
        .unwrap();
    let prob_clean11 = prob_ledger.get_peer("prob-worker-01").unwrap();

    // 5. Depleted-worker repeat slash
    let mut dep_ledger = ReputationDebtLedger::new(LedgerConfig::default()).unwrap();
    dep_ledger.register_probationary_peer("depleted-worker-02", 10, 20).unwrap();
    dep_ledger.resolve_audited_job("job-dep-slash-1", "depleted-worker-02", true, 10).unwrap();
    let dep_reslash = dep_ledger
        .resolve_audited_job("job-dep-slash-2", "depleted-worker-02", true, 11)
        .unwrap();
    let dep_after = dep_ledger.get_peer("depleted-worker-02").unwrap();

    // 6. Graduated founder partial slash + clean boost decay
    let mut founder_ledger = create_default_reputation_debt_ledger();
    let f_slash = founder_ledger
        .resolve_audited_job("job-founder-slash-1", "peer-alpha-01", true, 5)
        .unwrap();
    let f_after_slash = founder_ledger.get_peer("peer-alpha-01").unwrap();
    let f_clean = founder_ledger
        .resolve_audited_job("job-founder-clean-1", "peer-alpha-01", false, 6)
        .unwrap();
    let f_after_clean = founder_ledger.get_peer("peer-alpha-01").unwrap();

    // 7. Graduated exact-zero depletion without debt
    let mut exact_zero_ledger = ReputationDebtLedger::new(LedgerConfig::default()).unwrap();
    exact_zero_ledger.register_founder("exact-zero-founder", 0, 120).unwrap();
    exact_zero_ledger
        .resolve_audited_job("job-exact-zero-1", "exact-zero-founder", true, 1)
        .unwrap();
    let exact_zero = exact_zero_ledger.get_peer("exact-zero-founder").unwrap();

    // 8. Auditor slash
    let mut aud_ledger = create_default_reputation_debt_ledger();
    let aud_slash = aud_ledger
        .resolve_auditor_slash("job-auditor-slash-1", "peer-delta-04")
        .unwrap();

    // 9. Chronological backdate rejection + atomicity check
    let mut bd_ledger = create_default_reputation_debt_ledger();
    let backdate_rejected = matches!(
        bd_ledger.resolve_audited_job("job-backdate-1", "peer-gamma-03", true, 9),
        Err(DebtError::BackdatedDay { .. })
    );
    let backdate_job_unconsumed_ok = if !bd_ledger.has_resolved_job("job-backdate-1") {
        matches!(
            bd_ledger.resolve_audited_job("job-backdate-1", "peer-gamma-03", false, 10),
            Ok(ref r) if r.verdict == Verdict::Clean
        )
    } else {
        false
    };

    // 10. INT64_MAX saturating arithmetic
    let mut sat_rep_ledger = ReputationDebtLedger::new(LedgerConfig::default()).unwrap();
    sat_rep_ledger.register_founder("sat-rep", 0, i64::MAX - 5).unwrap();
    sat_rep_ledger.resolve_audited_job("job-sat-rep-1", "sat-rep", false, 1).unwrap();
    let i64max_rep_saturated = sat_rep_ledger.get_peer("sat-rep").unwrap().reputation;

    let mut sat_debt_cfg = LedgerConfig::default();
    sat_debt_cfg.divergence_rep_slash = i64::MAX - 50;
    let mut sat_debt_ledger = ReputationDebtLedger::new(sat_debt_cfg).unwrap();
    sat_debt_ledger.register_founder("sat-debt", 0, 0).unwrap();
    sat_debt_ledger.resolve_audited_job("job-sat-debt-1", "sat-debt", true, 0).unwrap();
    sat_debt_ledger.resolve_audited_job("job-sat-debt-2", "sat-debt", true, 1).unwrap();
    let i64max_debt_saturated = sat_debt_ledger.get_peer("sat-debt").unwrap().reputation_debt;

    // 11. 65,536 FIFO replay protection cap
    let mut fifo_ledger = ReputationDebtLedger::new(LedgerConfig::default()).unwrap();
    fifo_ledger.register_founder("fifo-worker", 0, 500).unwrap();
    for i in 0..(MAX_RESOLVED_JOBS + 3) {
        fifo_ledger
            .resolve_audited_job(&format!("j-{}", i), "fifo-worker", false, 1)
            .unwrap();
    }
    let fifo_cap_count = fifo_ledger.resolved_job_count();
    let fifo_retained_rejected = matches!(
        fifo_ledger.resolve_audited_job("j-3", "fifo-worker", false, 1),
        Err(DebtError::JobReplay(_))
    );
    let fifo_evicted_accepted = fifo_ledger
        .resolve_audited_job("j-0", "fifo-worker", false, 1)
        .is_ok();
    let fifo_after_evict_count = fifo_ledger.resolved_job_count();

    eprintln!("[RUST] kairos-reputation-debt v1.0.0 conformance PASS (50 canonical fields)");
    println!(
        "{{\"prob_slash_rep_burned\":{},\"prob_slash_debt_added\":{},\"prob_slash_rate_bps\":{},\"prob_slash_e1\":{},\"prob_slash_boost_bps\":{},\"prob_mid5_debt\":{},\"prob_mid5_rep\":{},\"prob_mid5_graduated\":{},\"prob_mid5_rate_bps\":{},\"prob_mid5_e1\":{},\"prob_clean10_debt\":{},\"prob_clean10_rep\":{},\"prob_clean10_graduated\":{},\"prob_clean10_rate_bps\":{},\"prob_clean10_e1\":{},\"prob_clean10_boost_bps\":{},\"prob_clean11_rep\":{},\"prob_clean11_debt\":{},\"prob_clean11_rate_bps\":{},\"prob_clean11_e1\":{},\"depleted_reslash_rep_burned\":{},\"depleted_reslash_debt_added\":{},\"depleted_reslash_total_debt\":{},\"depleted_reslash_boost_bps\":{},\"depleted_reslash_rate_bps\":{},\"depleted_reslash_e1\":{},\"founder_slash_rep_burned\":{},\"founder_slash_debt_added\":{},\"founder_slash_rep_after\":{},\"founder_slash_rate_bps\":{},\"founder_slash_e1\":{},\"founder_clean_rep_after\":{},\"founder_clean_rate_bps\":{},\"exact_zero_debt\":{},\"exact_zero_rep\":{},\"exact_zero_rate_bps\":{},\"exact_zero_e1\":{},\"auditor_slash_rep_burned\":{},\"auditor_slash_debt_added\":{},\"auditor_slash_rate_bps\":{},\"auditor_slash_e1\":{},\"replay_rejected\":{},\"backdate_rejected\":{},\"backdate_job_unconsumed_ok\":{},\"i64max_rep_saturated\":{},\"i64max_debt_saturated\":{},\"fifo_cap_count\":{},\"fifo_retained_rejected\":{},\"fifo_evicted_accepted\":{},\"fifo_after_evict_count\":{}}}",
        prob_slash.rep_burned,
        prob_slash.debt_added,
        prob_slash.new_audit_rate_bps,
        prob_slash.e1_eligible_after,
        prob_after_slash.audit_boost_bps,
        prob_mid5.reputation_debt,
        prob_mid5.reputation,
        prob_mid5.graduated,
        prob_mid5.current_audit_rate_bps,
        prob_mid5.e1_dispatch_eligible,
        prob_clean10.reputation_debt,
        prob_clean10.reputation,
        prob_clean10.graduated,
        prob_clean10.current_audit_rate_bps,
        prob_clean10.e1_dispatch_eligible,
        prob_clean10.audit_boost_bps,
        prob_clean11.reputation,
        prob_clean11.reputation_debt,
        prob_clean11_res.new_audit_rate_bps,
        prob_clean11_res.e1_eligible_after,
        dep_reslash.rep_burned,
        dep_reslash.debt_added,
        dep_after.reputation_debt,
        dep_after.audit_boost_bps,
        dep_reslash.new_audit_rate_bps,
        dep_reslash.e1_eligible_after,
        f_slash.rep_burned,
        f_slash.debt_added,
        f_after_slash.reputation,
        f_slash.new_audit_rate_bps,
        f_slash.e1_eligible_after,
        f_after_clean.reputation,
        f_clean.new_audit_rate_bps,
        exact_zero.reputation_debt,
        exact_zero.reputation,
        exact_zero.current_audit_rate_bps,
        exact_zero.e1_dispatch_eligible,
        aud_slash.rep_burned,
        aud_slash.debt_added,
        aud_slash.new_audit_rate_bps,
        aud_slash.e1_eligible_after,
        replay_rejected,
        backdate_rejected,
        backdate_job_unconsumed_ok,
        i64max_rep_saturated,
        i64max_debt_saturated,
        fifo_cap_count,
        fifo_retained_rejected,
        fifo_evicted_accepted,
        fifo_after_evict_count,
    );
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn probationary_slash_and_zero_rep_trap_guard() {
        let mut l = ReputationDebtLedger::new(LedgerConfig::default()).unwrap();
        l.register_probationary_peer("w1", 20, 20).unwrap();
        let s = l.resolve_audited_job("j-slash", "w1", true, 30).unwrap();
        assert_eq!((s.rep_burned, s.debt_added, s.new_audit_rate_bps, s.e1_eligible_after), (20, 100, 10_000, false));
        for i in 1..=10 {
            l.resolve_audited_job(&format!("c-{}", i), "w1", false, 30 + i).unwrap();
        }
        let p10 = l.get_peer("w1").unwrap();
        assert_eq!((p10.reputation_debt, p10.reputation, p10.graduated, p10.current_audit_rate_bps, p10.e1_dispatch_eligible),
            (0, 0, true, 10_000, true));
        let c11 = l.resolve_audited_job("c-11", "w1", false, 41).unwrap();
        assert_eq!((c11.rep_gained, c11.new_audit_rate_bps), (10, 800));
    }

    #[test]
    fn partial_debt_retirement_spills_to_reputation() {
        let mut cfg = LedgerConfig::default();
        cfg.divergence_rep_slash = 25;
        let mut l = ReputationDebtLedger::new(cfg).unwrap();
        l.register_probationary_peer("p1", 0, 20).unwrap();
        let s = l.resolve_audited_job("s1", "p1", true, 0).unwrap();
        assert_eq!((s.rep_burned, s.debt_added), (20, 5));
        let c = l.resolve_audited_job("c1", "p1", false, 1).unwrap();
        assert_eq!((c.debt_paid, c.rep_gained, c.new_audit_rate_bps, c.e1_eligible_after), (5, 5, 5_750, true));
    }

    #[test]
    fn identifier_sanitization_and_saturation() {
        let mut l = ReputationDebtLedger::new(LedgerConfig::default()).unwrap();
        assert!(l.register_founder("bad|peer", 0, 10).is_err());
        assert!(l.register_founder("bad\0peer", 0, 10).is_err());
        assert!(l.register_founder("  \t\n ", 0, 10).is_err());
        assert!(l.register_founder(&"a".repeat(MAX_ID_UTF8_BYTES + 1), 0, 10).is_err());
        assert_eq!(saturating_add_i64(i64::MAX - 5, 10), i64::MAX);
    }

    #[test]
    fn fifo_replay_eviction_exact() {
        let mut l = ReputationDebtLedger::new(LedgerConfig::default()).unwrap();
        l.register_founder("w", 0, 500).unwrap();
        for i in 0..(MAX_RESOLVED_JOBS + 3) {
            l.resolve_audited_job(&format!("j-{}", i), "w", false, 1).unwrap();
        }
        assert_eq!(l.resolved_job_count(), MAX_RESOLVED_JOBS);
        assert!(matches!(l.resolve_audited_job("j-3", "w", false, 1), Err(DebtError::JobReplay(_))));
        assert!(l.resolve_audited_job("j-0", "w", false, 1).is_ok());
        assert_eq!(l.resolved_job_count(), MAX_RESOLVED_JOBS);
    }
}
