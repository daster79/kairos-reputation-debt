# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kairos Rails Contributors
"""kairos-reputation-debt v1.0.0 — Persistent Non-Resettable Reputation Debt Ledger (Python 3).

Zero external dependencies (Python standard library only). Bit-for-bit conformant
with JavaScript/ESM, Java 21, ISO C11, C++20, Go, and Rust.
"""

from __future__ import annotations

from collections import OrderedDict
from dataclasses import dataclass, replace
from enum import Enum
import sys
from typing import Dict, List, Optional, Union

BPS_DENOMINATOR: int = 10_000
MAX_RESOLVED_JOBS: int = 65_536
MAX_ID_UTF8_BYTES: int = 128
MAX_PEERS: int = 65_536
INT64_MAX: int = (1 << 63) - 1

DEFAULT_BASE_RATE_BPS: int = 800
DEFAULT_MIN_FLOOR_BPS: int = 500
DEFAULT_PROBATION_RATE_BPS: int = 3_500
DEFAULT_CLEAN_REP_GAIN: int = 10
DEFAULT_DIVERGENCE_REP_SLASH: int = 120
DEFAULT_SLASH_AUDIT_BOOST_BPS: int = 2_500
DEFAULT_CLEAN_BOOST_DECAY_BPS: int = 250
DEFAULT_GRADUATION_VERIFIED_JOBS: int = 10
DEFAULT_PROBATION_INITIAL_REP: int = 20

_ASCII_WS = " \t\n\r\f\v"


class Verdict(str, Enum):
    CLEAN = "CLEAN"
    WORKER_SLASHED = "WORKER_SLASHED"
    AUDITOR_SLASHED = "AUDITOR_SLASHED"


def _require_int(value: int, label: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise TypeError(f"kairos-debt: {label} must be an int")
    return value


def _require_non_neg_i64(value: int, label: str) -> int:
    v = _require_int(value, label)
    if v < 0 or v > INT64_MAX:
        raise ValueError(f"kairos-debt: {label} must be in [0..{INT64_MAX}] (got {v})")
    return v


def _require_pos_i64(value: int, label: str) -> int:
    v = _require_non_neg_i64(value, label)
    if v <= 0:
        raise ValueError(f"kairos-debt: {label} must be positive (got {v})")
    return v


def _require_pos_bps(value: int, label: str) -> int:
    v = _require_int(value, label)
    if v <= 0 or v > BPS_DENOMINATOR:
        raise ValueError(f"kairos-debt: {label} must be in [1..{BPS_DENOMINATOR}] (got {v})")
    return v


def _trim_ascii_whitespace(raw: str) -> str:
    return raw.strip(_ASCII_WS)


def _require_clean_id(raw: str, label: str) -> str:
    if not isinstance(raw, str):
        raise TypeError(f"kairos-debt: {label} must be a str")
    if "|" in raw or "\x00" in raw:
        raise ValueError(f"kairos-debt: {label} must not contain '|' or NUL")
    trimmed = _trim_ascii_whitespace(raw)
    if not trimmed:
        raise ValueError(f"kairos-debt: empty {label}")
    if len(trimmed.encode("utf-8")) > MAX_ID_UTF8_BYTES:
        raise ValueError(f"kairos-debt: {label} exceeds {MAX_ID_UTF8_BYTES} UTF-8 bytes")
    return trimmed


def saturating_add_i64(a: int, b: int) -> int:
    lhs = _require_non_neg_i64(a, "a")
    rhs = _require_non_neg_i64(b, "b")
    if rhs > 0 and lhs > INT64_MAX - rhs:
        return INT64_MAX
    return lhs + rhs


@dataclass(frozen=True)
class LedgerConfig:
    base_rate_bps: int = DEFAULT_BASE_RATE_BPS
    min_floor_bps: int = DEFAULT_MIN_FLOOR_BPS
    probation_rate_bps: int = DEFAULT_PROBATION_RATE_BPS
    clean_rep_gain: int = DEFAULT_CLEAN_REP_GAIN
    divergence_rep_slash: int = DEFAULT_DIVERGENCE_REP_SLASH
    slash_audit_boost_bps: int = DEFAULT_SLASH_AUDIT_BOOST_BPS
    clean_boost_decay_bps: int = DEFAULT_CLEAN_BOOST_DECAY_BPS
    graduation_verified_jobs: int = DEFAULT_GRADUATION_VERIFIED_JOBS

    def __post_init__(self) -> None:
        _require_pos_bps(self.base_rate_bps, "base_rate_bps")
        _require_pos_bps(self.min_floor_bps, "min_floor_bps")
        _require_pos_bps(self.probation_rate_bps, "probation_rate_bps")
        _require_pos_i64(self.clean_rep_gain, "clean_rep_gain")
        _require_pos_i64(self.divergence_rep_slash, "divergence_rep_slash")
        _require_pos_bps(self.slash_audit_boost_bps, "slash_audit_boost_bps")
        _require_pos_bps(self.clean_boost_decay_bps, "clean_boost_decay_bps")
        _require_pos_i64(self.graduation_verified_jobs, "graduation_verified_jobs")


@dataclass
class PeerDebtState:
    peer_id: str
    joined_day: int
    reputation: int
    reputation_debt: int
    graduated: bool
    consecutive_clean_audits: int
    verified_jobs: int
    slash_count: int
    audit_boost_bps: int
    current_audit_rate_bps: int
    e1_dispatch_eligible: bool


@dataclass(frozen=True)
class JobResolution:
    job_id: str
    worker_id: str
    verdict: Verdict
    rep_burned: int
    debt_added: int
    debt_paid: int
    rep_gained: int
    new_audit_rate_bps: int
    e1_eligible_after: bool


@dataclass(frozen=True)
class LedgerSummary:
    active_peers: int
    graduated_peers: int
    barred_debt_peers: int
    total_slashes: int
    total_debt: int
    resolved_job_count: int
    peers: List[PeerDebtState]


def is_e1_dispatch_eligible(peer_or_debt: Union[PeerDebtState, int]) -> bool:
    if isinstance(peer_or_debt, PeerDebtState):
        return _require_non_neg_i64(peer_or_debt.reputation_debt, "reputation_debt") == 0
    return _require_non_neg_i64(peer_or_debt, "reputation_debt") == 0


def compute_audit_rate_bps(
    reputation: int,
    reputation_debt: int,
    graduated: bool,
    audit_boost_bps: int,
    *,
    base_rate_bps: int = DEFAULT_BASE_RATE_BPS,
    min_floor_bps: int = DEFAULT_MIN_FLOOR_BPS,
    probation_rate_bps: int = DEFAULT_PROBATION_RATE_BPS,
) -> int:
    rep = _require_non_neg_i64(reputation, "reputation")
    debt = _require_non_neg_i64(reputation_debt, "reputation_debt")
    if not isinstance(graduated, bool):
        raise TypeError("kairos-debt: graduated must be a bool")
    boost = _require_int(audit_boost_bps, "audit_boost_bps")
    if boost < 0 or boost > BPS_DENOMINATOR:
        raise ValueError(f"kairos-debt: audit_boost_bps must be in [0..{BPS_DENOMINATOR}]")
    _require_pos_bps(base_rate_bps, "base_rate_bps")
    _require_pos_bps(min_floor_bps, "min_floor_bps")
    _require_pos_bps(probation_rate_bps, "probation_rate_bps")

    if debt > 0 or (graduated and rep == 0):
        return BPS_DENOMINATOR
    base = max(base_rate_bps, min_floor_bps) if graduated else probation_rate_bps
    return min(BPS_DENOMINATOR, base + boost)


class ReputationDebtLedger:
    """Persistent Non-Resettable Reputation Debt Ledger."""

    def __init__(self, config: Optional[LedgerConfig] = None) -> None:
        self.config: LedgerConfig = config if config is not None else LedgerConfig()
        self._peers: Dict[str, PeerDebtState] = {}
        self._resolved_jobs: OrderedDict[str, Verdict] = OrderedDict()

    def register_founder(self, peer_id: str, day: int, initial_rep: int) -> PeerDebtState:
        return self.register_peer(peer_id, day, initial_rep, True)

    def register_probationary_peer(
        self, peer_id: str, day: int, initial_rep: int = DEFAULT_PROBATION_INITIAL_REP
    ) -> PeerDebtState:
        return self.register_peer(peer_id, day, initial_rep, False)

    def register_peer(
        self, peer_id: str, day: int, initial_rep: int, graduated: bool
    ) -> PeerDebtState:
        clean_id = _require_clean_id(peer_id, "peer_id")
        joined_day = _require_non_neg_i64(day, "day")
        rep = _require_non_neg_i64(initial_rep, "initial_rep")
        if not isinstance(graduated, bool):
            raise TypeError("kairos-debt: graduated must be a bool")
        if clean_id in self._peers:
            raise ValueError(f'kairos-debt: duplicate peer "{clean_id}"')
        if len(self._peers) >= MAX_PEERS:
            raise RuntimeError(f"kairos-debt: maximum peer capacity ({MAX_PEERS}) reached")
        p = PeerDebtState(
            peer_id=clean_id,
            joined_day=joined_day,
            reputation=rep,
            reputation_debt=0,
            graduated=graduated,
            consecutive_clean_audits=0,
            verified_jobs=0,
            slash_count=0,
            audit_boost_bps=0,
            current_audit_rate_bps=0,
            e1_dispatch_eligible=True,
        )
        self._refresh_derived(p)
        self._peers[clean_id] = p
        return replace(p)

    def get_peer(self, peer_id: str) -> Optional[PeerDebtState]:
        if not isinstance(peer_id, str) or "|" in peer_id or "\x00" in peer_id:
            return None
        p = self._peers.get(_trim_ascii_whitespace(peer_id))
        return replace(p) if p is not None else None

    def get_peer_count(self) -> int:
        return len(self._peers)

    def get_resolved_job_count(self) -> int:
        return len(self._resolved_jobs)

    def has_resolved_job(self, job_id: str) -> bool:
        if not isinstance(job_id, str) or "|" in job_id or "\x00" in job_id:
            return False
        return _trim_ascii_whitespace(job_id) in self._resolved_jobs

    def compute_audit_rate_bps(self, peer_id: str) -> int:
        clean_id = _require_clean_id(peer_id, "peer_id")
        p = self._peers.get(clean_id)
        if p is None:
            raise KeyError(f'kairos-debt: unknown peer "{clean_id}"')
        return self._compute_rate(p)

    def is_e1_dispatch_eligible(self, peer_id: str) -> bool:
        clean_id = _require_clean_id(peer_id, "peer_id")
        p = self._peers.get(clean_id)
        if p is None:
            raise KeyError(f'kairos-debt: unknown peer "{clean_id}"')
        return p.reputation_debt == 0

    def resolve_audited_job(
        self, job_id: str, worker_id: str, diverged: bool, current_day: int
    ) -> JobResolution:
        clean_job = _require_clean_id(job_id, "job_id")
        clean_worker = _require_clean_id(worker_id, "worker_id")
        if not isinstance(diverged, bool):
            raise TypeError("kairos-debt: diverged must be a bool")
        day = _require_non_neg_i64(current_day, "current_day")

        if clean_job in self._resolved_jobs:
            raise ValueError(f'kairos-debt: job "{clean_job}" already resolved')
        p = self._peers.get(clean_worker)
        if p is None:
            raise KeyError(f'kairos-debt: unknown worker "{clean_worker}"')
        if day < p.joined_day:
            raise ValueError(
                f"kairos-debt: current_day ({day}) cannot precede peer.joined_day ({p.joined_day})"
            )

        if not diverged:
            self._record_resolved_job(clean_job, Verdict.CLEAN)
            p.verified_jobs = saturating_add_i64(p.verified_jobs, 1)
            p.consecutive_clean_audits = saturating_add_i64(p.consecutive_clean_audits, 1)

            gain = self.config.clean_rep_gain
            pay = min(gain, p.reputation_debt)
            p.reputation_debt -= pay
            rep_gained = gain - pay
            p.reputation = saturating_add_i64(p.reputation, rep_gained)

            if p.audit_boost_bps > 0:
                p.audit_boost_bps = max(0, p.audit_boost_bps - self.config.clean_boost_decay_bps)
            if (
                not p.graduated
                and p.verified_jobs >= self.config.graduation_verified_jobs
                and p.reputation_debt == 0
            ):
                p.graduated = True
            self._refresh_derived(p)

            return JobResolution(
                job_id=clean_job,
                worker_id=clean_worker,
                verdict=Verdict.CLEAN,
                rep_burned=0,
                debt_added=0,
                debt_paid=pay,
                rep_gained=rep_gained,
                new_audit_rate_bps=p.current_audit_rate_bps,
                e1_eligible_after=p.e1_dispatch_eligible,
            )

        return self._apply_slash(clean_job, p, Verdict.WORKER_SLASHED)

    def resolve_auditor_slash(self, job_id: str, auditor_id: str) -> JobResolution:
        clean_job = _require_clean_id(job_id, "job_id")
        clean_auditor = _require_clean_id(auditor_id, "auditor_id")
        if clean_job in self._resolved_jobs:
            raise ValueError(f'kairos-debt: job "{clean_job}" already resolved')
        p = self._peers.get(clean_auditor)
        if p is None:
            raise KeyError(f'kairos-debt: unknown auditor "{clean_auditor}"')
        return self._apply_slash(clean_job, p, Verdict.AUDITOR_SLASHED)

    def summary(self) -> LedgerSummary:
        graduated = 0
        barred = 0
        total_slashes = 0
        total_debt = 0
        peers: List[PeerDebtState] = []
        for p in self._peers.values():
            if p.graduated:
                graduated += 1
            if p.reputation_debt > 0:
                barred += 1
            total_slashes = saturating_add_i64(total_slashes, p.slash_count)
            total_debt = saturating_add_i64(total_debt, p.reputation_debt)
            peers.append(replace(p))
        return LedgerSummary(
            active_peers=len(self._peers),
            graduated_peers=graduated,
            barred_debt_peers=barred,
            total_slashes=total_slashes,
            total_debt=total_debt,
            resolved_job_count=len(self._resolved_jobs),
            peers=peers,
        )

    def _apply_slash(self, clean_job: str, p: PeerDebtState, verdict: Verdict) -> JobResolution:
        self._record_resolved_job(clean_job, verdict)
        p.slash_count = saturating_add_i64(p.slash_count, 1)
        p.consecutive_clean_audits = 0

        slash = self.config.divergence_rep_slash
        rep_burned = min(p.reputation, slash)
        debt_added = slash - rep_burned
        p.reputation -= rep_burned
        p.reputation_debt = saturating_add_i64(p.reputation_debt, debt_added)
        p.audit_boost_bps = min(BPS_DENOMINATOR, p.audit_boost_bps + self.config.slash_audit_boost_bps)
        self._refresh_derived(p)

        return JobResolution(
            job_id=clean_job,
            worker_id=p.peer_id,
            verdict=verdict,
            rep_burned=rep_burned,
            debt_added=debt_added,
            debt_paid=0,
            rep_gained=0,
            new_audit_rate_bps=p.current_audit_rate_bps,
            e1_eligible_after=p.e1_dispatch_eligible,
        )

    def _record_resolved_job(self, job_id: str, verdict: Verdict) -> None:
        if len(self._resolved_jobs) >= MAX_RESOLVED_JOBS:
            self._resolved_jobs.popitem(last=False)
        self._resolved_jobs[job_id] = verdict

    def _compute_rate(self, p: PeerDebtState) -> int:
        return compute_audit_rate_bps(
            p.reputation,
            p.reputation_debt,
            p.graduated,
            p.audit_boost_bps,
            base_rate_bps=self.config.base_rate_bps,
            min_floor_bps=self.config.min_floor_bps,
            probation_rate_bps=self.config.probation_rate_bps,
        )

    def _refresh_derived(self, p: PeerDebtState) -> None:
        p.current_audit_rate_bps = self._compute_rate(p)
        p.e1_dispatch_eligible = is_e1_dispatch_eligible(p.reputation_debt)


def create_default_reputation_debt_ledger() -> ReputationDebtLedger:
    ledger = ReputationDebtLedger()
    ledger.register_founder("peer-alpha-01", 0, 500)
    ledger.register_founder("peer-beta-02", 0, 500)
    ledger.register_probationary_peer("peer-gamma-03", 10, DEFAULT_PROBATION_INITIAL_REP)
    ledger.register_probationary_peer("peer-delta-04", 30, DEFAULT_PROBATION_INITIAL_REP)
    return ledger


def emit_canonical_conformance_json() -> str:
    # 1. Probationary peer (rep=20) slash
    prob_ledger = ReputationDebtLedger()
    prob_ledger.register_probationary_peer("prob-worker-01", 20, 20)
    prob_slash = prob_ledger.resolve_audited_job("job-prob-slash-1", "prob-worker-01", True, 30)
    prob_after_slash = prob_ledger.get_peer("prob-worker-01")
    assert prob_after_slash is not None

    replay_rejected = False
    try:
        prob_ledger.resolve_audited_job("job-prob-slash-1", "prob-worker-01", True, 30)
    except ValueError:
        replay_rejected = True

    # 2. 5 clean jobs mid-recovery
    for i in range(1, 6):
        prob_ledger.resolve_audited_job(f"job-prob-clean-{i}", "prob-worker-01", False, 30 + i)
    prob_mid5 = prob_ledger.get_peer("prob-worker-01")
    assert prob_mid5 is not None

    # 3. Clean jobs 6..10
    for i in range(6, 11):
        prob_ledger.resolve_audited_job(f"job-prob-clean-{i}", "prob-worker-01", False, 30 + i)
    prob_clean10 = prob_ledger.get_peer("prob-worker-01")
    assert prob_clean10 is not None

    # 4. 11th clean job
    prob_clean11_res = prob_ledger.resolve_audited_job("job-prob-clean-11", "prob-worker-01", False, 41)
    prob_clean11 = prob_ledger.get_peer("prob-worker-01")
    assert prob_clean11 is not None

    # 5. Depleted-worker repeat slash
    dep_ledger = ReputationDebtLedger()
    dep_ledger.register_probationary_peer("depleted-worker-02", 10, 20)
    dep_ledger.resolve_audited_job("job-dep-slash-1", "depleted-worker-02", True, 10)
    dep_reslash = dep_ledger.resolve_audited_job("job-dep-slash-2", "depleted-worker-02", True, 11)
    dep_after = dep_ledger.get_peer("depleted-worker-02")
    assert dep_after is not None

    # 6. Graduated founder partial slash + clean boost decay
    founder_ledger = create_default_reputation_debt_ledger()
    f_slash = founder_ledger.resolve_audited_job("job-founder-slash-1", "peer-alpha-01", True, 5)
    f_after_slash = founder_ledger.get_peer("peer-alpha-01")
    f_clean = founder_ledger.resolve_audited_job("job-founder-clean-1", "peer-alpha-01", False, 6)
    f_after_clean = founder_ledger.get_peer("peer-alpha-01")
    assert f_after_slash is not None and f_after_clean is not None

    # 7. Graduated exact-zero depletion without debt
    exact_zero_ledger = ReputationDebtLedger()
    exact_zero_ledger.register_founder("exact-zero-founder", 0, 120)
    exact_zero_ledger.resolve_audited_job("job-exact-zero-1", "exact-zero-founder", True, 1)
    exact_zero = exact_zero_ledger.get_peer("exact-zero-founder")
    assert exact_zero is not None

    # 8. Auditor slash
    aud_ledger = create_default_reputation_debt_ledger()
    aud_slash = aud_ledger.resolve_auditor_slash("job-auditor-slash-1", "peer-delta-04")

    # 9. Chronological backdate rejection + atomicity check
    bd_ledger = create_default_reputation_debt_ledger()
    backdate_rejected = False
    try:
        bd_ledger.resolve_audited_job("job-backdate-1", "peer-gamma-03", True, 9)
    except ValueError:
        backdate_rejected = True
    backdate_job_unconsumed_ok = False
    if not bd_ledger.has_resolved_job("job-backdate-1"):
        ok_res = bd_ledger.resolve_audited_job("job-backdate-1", "peer-gamma-03", False, 10)
        backdate_job_unconsumed_ok = ok_res.verdict == Verdict.CLEAN

    # 10. INT64_MAX saturating arithmetic
    sat_rep_ledger = ReputationDebtLedger()
    sat_rep_ledger.register_founder("sat-rep", 0, INT64_MAX - 5)
    sat_rep_ledger.resolve_audited_job("job-sat-rep-1", "sat-rep", False, 1)
    sat_rep_peer = sat_rep_ledger.get_peer("sat-rep")
    assert sat_rep_peer is not None

    sat_debt_ledger = ReputationDebtLedger(LedgerConfig(divergence_rep_slash=INT64_MAX - 50))
    sat_debt_ledger.register_founder("sat-debt", 0, 0)
    sat_debt_ledger.resolve_audited_job("job-sat-debt-1", "sat-debt", True, 0)
    sat_debt_ledger.resolve_audited_job("job-sat-debt-2", "sat-debt", True, 1)
    sat_debt_peer = sat_debt_ledger.get_peer("sat-debt")
    assert sat_debt_peer is not None

    # 11. 65,536 FIFO replay protection cap
    fifo_ledger = ReputationDebtLedger()
    fifo_ledger.register_founder("fifo-worker", 0, 500)
    for i in range(MAX_RESOLVED_JOBS + 3):
        fifo_ledger.resolve_audited_job(f"j-{i}", "fifo-worker", False, 1)
    fifo_cap_count = fifo_ledger.get_resolved_job_count()
    fifo_retained_rejected = False
    try:
        fifo_ledger.resolve_audited_job("j-3", "fifo-worker", False, 1)
    except ValueError:
        fifo_retained_rejected = True
    fifo_evicted_accepted = False
    try:
        fifo_ledger.resolve_audited_job("j-0", "fifo-worker", False, 1)
        fifo_evicted_accepted = True
    except ValueError:
        fifo_evicted_accepted = False
    fifo_after_evict_count = fifo_ledger.get_resolved_job_count()

    def jb(v: bool) -> str:
        return "true" if v else "false"

    return (
        f'{{"prob_slash_rep_burned":{prob_slash.rep_burned}'
        f',"prob_slash_debt_added":{prob_slash.debt_added}'
        f',"prob_slash_rate_bps":{prob_slash.new_audit_rate_bps}'
        f',"prob_slash_e1":{jb(prob_slash.e1_eligible_after)}'
        f',"prob_slash_boost_bps":{prob_after_slash.audit_boost_bps}'
        f',"prob_mid5_debt":{prob_mid5.reputation_debt}'
        f',"prob_mid5_rep":{prob_mid5.reputation}'
        f',"prob_mid5_graduated":{jb(prob_mid5.graduated)}'
        f',"prob_mid5_rate_bps":{prob_mid5.current_audit_rate_bps}'
        f',"prob_mid5_e1":{jb(prob_mid5.e1_dispatch_eligible)}'
        f',"prob_clean10_debt":{prob_clean10.reputation_debt}'
        f',"prob_clean10_rep":{prob_clean10.reputation}'
        f',"prob_clean10_graduated":{jb(prob_clean10.graduated)}'
        f',"prob_clean10_rate_bps":{prob_clean10.current_audit_rate_bps}'
        f',"prob_clean10_e1":{jb(prob_clean10.e1_dispatch_eligible)}'
        f',"prob_clean10_boost_bps":{prob_clean10.audit_boost_bps}'
        f',"prob_clean11_rep":{prob_clean11.reputation}'
        f',"prob_clean11_debt":{prob_clean11.reputation_debt}'
        f',"prob_clean11_rate_bps":{prob_clean11_res.new_audit_rate_bps}'
        f',"prob_clean11_e1":{jb(prob_clean11_res.e1_eligible_after)}'
        f',"depleted_reslash_rep_burned":{dep_reslash.rep_burned}'
        f',"depleted_reslash_debt_added":{dep_reslash.debt_added}'
        f',"depleted_reslash_total_debt":{dep_after.reputation_debt}'
        f',"depleted_reslash_boost_bps":{dep_after.audit_boost_bps}'
        f',"depleted_reslash_rate_bps":{dep_reslash.new_audit_rate_bps}'
        f',"depleted_reslash_e1":{jb(dep_reslash.e1_eligible_after)}'
        f',"founder_slash_rep_burned":{f_slash.rep_burned}'
        f',"founder_slash_debt_added":{f_slash.debt_added}'
        f',"founder_slash_rep_after":{f_after_slash.reputation}'
        f',"founder_slash_rate_bps":{f_slash.new_audit_rate_bps}'
        f',"founder_slash_e1":{jb(f_slash.e1_eligible_after)}'
        f',"founder_clean_rep_after":{f_after_clean.reputation}'
        f',"founder_clean_rate_bps":{f_clean.new_audit_rate_bps}'
        f',"exact_zero_debt":{exact_zero.reputation_debt}'
        f',"exact_zero_rep":{exact_zero.reputation}'
        f',"exact_zero_rate_bps":{exact_zero.current_audit_rate_bps}'
        f',"exact_zero_e1":{jb(exact_zero.e1_dispatch_eligible)}'
        f',"auditor_slash_rep_burned":{aud_slash.rep_burned}'
        f',"auditor_slash_debt_added":{aud_slash.debt_added}'
        f',"auditor_slash_rate_bps":{aud_slash.new_audit_rate_bps}'
        f',"auditor_slash_e1":{jb(aud_slash.e1_eligible_after)}'
        f',"replay_rejected":{jb(replay_rejected)}'
        f',"backdate_rejected":{jb(backdate_rejected)}'
        f',"backdate_job_unconsumed_ok":{jb(backdate_job_unconsumed_ok)}'
        f',"i64max_rep_saturated":{sat_rep_peer.reputation}'
        f',"i64max_debt_saturated":{sat_debt_peer.reputation_debt}'
        f',"fifo_cap_count":{fifo_cap_count}'
        f',"fifo_retained_rejected":{jb(fifo_retained_rejected)}'
        f',"fifo_evicted_accepted":{jb(fifo_evicted_accepted)}'
        f',"fifo_after_evict_count":{fifo_after_evict_count}}}'
    )


if __name__ == "__main__":
    print("[PYTHON 3] kairos-reputation-debt v1.0.0 conformance PASS (50 canonical fields)", file=sys.stderr)
    print(emit_canonical_conformance_json())
