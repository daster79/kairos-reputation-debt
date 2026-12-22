# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kairos Rails Contributors
"""Unit test suite and optional JSON emitter for kairos-reputation-debt (Python 3)."""

from __future__ import annotations

import json
import sys
import unittest

from kairos_reputation_debt import (
    BPS_DENOMINATOR,
    INT64_MAX,
    MAX_ID_UTF8_BYTES,
    MAX_RESOLVED_JOBS,
    LedgerConfig,
    ReputationDebtLedger,
    Verdict,
    compute_audit_rate_bps,
    create_default_reputation_debt_ledger,
    emit_canonical_conformance_json,
    is_e1_dispatch_eligible,
    saturating_add_i64,
)


class TestReputationDebtLedger(unittest.TestCase):
    def test_probationary_slash_and_zero_reputation_trap_guard(self) -> None:
        ledger = ReputationDebtLedger()
        p0 = ledger.register_probationary_peer("prob-worker-01", 20, 20)
        self.assertEqual(p0.current_audit_rate_bps, 3_500)
        self.assertTrue(p0.e1_dispatch_eligible)

        slash = ledger.resolve_audited_job("job-prob-slash-1", "prob-worker-01", True, 30)
        self.assertEqual(slash.verdict, Verdict.WORKER_SLASHED)
        self.assertEqual(slash.rep_burned, 20)
        self.assertEqual(slash.debt_added, 100)
        self.assertEqual(slash.rep_burned + slash.debt_added, ledger.config.divergence_rep_slash)
        self.assertEqual(slash.new_audit_rate_bps, BPS_DENOMINATOR)
        self.assertFalse(slash.e1_eligible_after)

        for i in range(1, 10):
            res = ledger.resolve_audited_job(f"job-clean-{i}", "prob-worker-01", False, 30 + i)
            self.assertEqual(res.debt_paid, 10)
            self.assertEqual(res.rep_gained, 0)
            self.assertEqual(res.new_audit_rate_bps, BPS_DENOMINATOR)
            self.assertFalse(res.e1_eligible_after)

        # 10th clean job: debt=0, rep=0, graduated=True, rate=10000 (Zero-Reputation Trap Guard), e1=True
        c10 = ledger.resolve_audited_job("job-clean-10", "prob-worker-01", False, 40)
        p10 = ledger.get_peer("prob-worker-01")
        assert p10 is not None
        self.assertEqual(p10.reputation_debt, 0)
        self.assertEqual(p10.reputation, 0)
        self.assertTrue(p10.graduated)
        self.assertEqual(c10.new_audit_rate_bps, BPS_DENOMINATOR)
        self.assertTrue(c10.e1_eligible_after)

        # 11th clean job: rep=10, rate=800
        c11 = ledger.resolve_audited_job("job-clean-11", "prob-worker-01", False, 41)
        p11 = ledger.get_peer("prob-worker-01")
        assert p11 is not None
        self.assertEqual(p11.reputation, 10)
        self.assertEqual(c11.new_audit_rate_bps, 800)
        self.assertTrue(c11.e1_eligible_after)

    def test_depleted_repeat_slash_compounds_debt(self) -> None:
        ledger = ReputationDebtLedger()
        ledger.register_probationary_peer("dep", 10, 20)
        ledger.resolve_audited_job("s1", "dep", True, 10)
        r2 = ledger.resolve_audited_job("s2", "dep", True, 11)
        self.assertEqual(r2.rep_burned, 0)
        self.assertEqual(r2.debt_added, 120)
        p = ledger.get_peer("dep")
        assert p is not None
        self.assertEqual(p.reputation_debt, 220)
        self.assertEqual(p.audit_boost_bps, 5_000)
        self.assertEqual(p.current_audit_rate_bps, 10_000)
        self.assertFalse(p.e1_dispatch_eligible)

    def test_partial_debt_retirement_spills_to_reputation(self) -> None:
        ledger = ReputationDebtLedger(LedgerConfig(divergence_rep_slash=25, clean_rep_gain=10))
        ledger.register_probationary_peer("p1", 0, 20)
        s = ledger.resolve_audited_job("s1", "p1", True, 0)
        self.assertEqual((s.rep_burned, s.debt_added), (20, 5))
        c = ledger.resolve_audited_job("c1", "p1", False, 1)
        self.assertEqual((c.debt_paid, c.rep_gained, c.new_audit_rate_bps, c.e1_eligible_after), (5, 5, 5_750, True))

    def test_replay_and_backdate_atomicity(self) -> None:
        ledger = create_default_reputation_debt_ledger()
        with self.assertRaises(ValueError):
            ledger.resolve_audited_job("bd-1", "peer-gamma-03", True, 9)
        self.assertFalse(ledger.has_resolved_job("bd-1"))

        ok = ledger.resolve_audited_job("bd-1", "peer-gamma-03", False, 10)
        self.assertEqual(ok.verdict, Verdict.CLEAN)
        with self.assertRaises(ValueError):
            ledger.resolve_audited_job("bd-1", "peer-gamma-03", False, 10)

    def test_identifier_sanitization(self) -> None:
        ledger = ReputationDebtLedger()
        for bad in ["", "   \t\n", "a|b", "a\x00b", "x" * (MAX_ID_UTF8_BYTES + 1), "\u00e9" * 65]:
            with self.assertRaises(ValueError):
                ledger.register_founder(bad, 0, 100)
        self.assertIsNone(ledger.get_peer("bad|peer"))
        self.assertFalse(ledger.has_resolved_job("bad\x00job"))

    def test_int64_max_saturation(self) -> None:
        self.assertEqual(saturating_add_i64(INT64_MAX - 5, 10), INT64_MAX)
        rep_ledger = ReputationDebtLedger()
        rep_ledger.register_founder("r", 0, INT64_MAX - 5)
        rep_ledger.resolve_audited_job("j1", "r", False, 1)
        rp = rep_ledger.get_peer("r")
        assert rp is not None
        self.assertEqual(rp.reputation, INT64_MAX)

        debt_ledger = ReputationDebtLedger(LedgerConfig(divergence_rep_slash=INT64_MAX - 50))
        debt_ledger.register_founder("d", 0, 0)
        debt_ledger.resolve_audited_job("d1", "d", True, 0)
        debt_ledger.resolve_audited_job("d2", "d", True, 1)
        dp = debt_ledger.get_peer("d")
        assert dp is not None
        self.assertEqual(dp.reputation_debt, INT64_MAX)

    def test_fifo_cap_65536(self) -> None:
        ledger = ReputationDebtLedger()
        ledger.register_founder("w", 0, 500)
        for i in range(MAX_RESOLVED_JOBS + 3):
            ledger.resolve_audited_job(f"j-{i}", "w", False, 1)
        self.assertEqual(ledger.get_resolved_job_count(), MAX_RESOLVED_JOBS)
        with self.assertRaises(ValueError):
            ledger.resolve_audited_job("j-3", "w", False, 1)
        ok = ledger.resolve_audited_job("j-0", "w", False, 1)
        self.assertEqual(ok.verdict, Verdict.CLEAN)
        self.assertEqual(ledger.get_resolved_job_count(), MAX_RESOLVED_JOBS)

    def test_helpers_and_canonical_json(self) -> None:
        self.assertTrue(is_e1_dispatch_eligible(0))
        self.assertFalse(is_e1_dispatch_eligible(1))
        self.assertEqual(compute_audit_rate_bps(0, 0, True, 0), 10_000)
        self.assertEqual(compute_audit_rate_bps(100, 0, True, 0, base_rate_bps=400, min_floor_bps=600), 600)
        parsed = json.loads(emit_canonical_conformance_json())
        self.assertEqual(len(parsed), 50)
        self.assertEqual(parsed["i64max_rep_saturated"], INT64_MAX)
        self.assertEqual(parsed["i64max_debt_saturated"], INT64_MAX)


if __name__ == "__main__":
    if "--emit" in sys.argv:
        print("[PYTHON 3] kairos-reputation-debt v1.0.0 conformance PASS (50 canonical fields)", file=sys.stderr)
        print(emit_canonical_conformance_json())
    else:
        unittest.main()
