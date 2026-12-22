// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kairos Rails Contributors

import test from "node:test";
import assert from "node:assert/strict";
import {
  BPS_DENOMINATOR,
  INT64_MAX,
  MAX_ID_UTF8_BYTES,
  MAX_RESOLVED_JOBS,
  ReputationDebtLedger,
  computeAuditRateBps,
  createDefaultReputationDebtLedger,
  isE1DispatchEligible,
  saturatingAddInt64,
} from "../src/index.mjs";

test("probationary slash spills excess into persistent debt and locks rate at 10,000 bps", () => {
  const ledger = new ReputationDebtLedger();
  const p0 = ledger.registerProbationaryPeer("prob-worker-01", 20, 20);
  assert.equal(p0.reputation, 20);
  assert.equal(p0.reputationDebt, 0);
  assert.equal(p0.graduated, false);
  assert.equal(p0.currentAuditRateBps, 3500);
  assert.equal(p0.e1DispatchEligible, true);

  const slash = ledger.resolveAuditedJob("job-prob-slash-1", "prob-worker-01", true, 30);
  assert.equal(slash.verdict, "WORKER_SLASHED");
  assert.equal(slash.repBurned, 20);
  assert.equal(slash.debtAdded, 100);
  assert.equal(slash.repBurned + slash.debtAdded, ledger.divergenceRepSlash);
  assert.equal(slash.newAuditRateBps, BPS_DENOMINATOR);
  assert.equal(slash.e1EligibleAfter, false);

  const p1 = ledger.getPeer("prob-worker-01");
  assert.equal(p1.reputation, 0);
  assert.equal(p1.reputationDebt, 100);
  assert.equal(p1.auditBoostBps, 2500);
  assert.equal(p1.slashCount, 1);
  assert.equal(p1.currentAuditRateBps, 10000);
  assert.equal(p1.e1DispatchEligible, false);
  assert.equal(isE1DispatchEligible(p1), false);
  assert.equal(computeAuditRateBps(p1), 10000);
});

test("debt-first clean retirement, zero-reputation trap guard at 10th clean job, normal rate on 11th", () => {
  const ledger = new ReputationDebtLedger();
  ledger.registerProbationaryPeer("prob-worker-01", 20, 20);
  ledger.resolveAuditedJob("job-prob-slash-1", "prob-worker-01", true, 30);

  for (let i = 1; i <= 9; i++) {
    const res = ledger.resolveAuditedJob(`job-clean-${i}`, "prob-worker-01", false, 30 + i);
    assert.equal(res.verdict, "CLEAN");
    assert.equal(res.debtPaid, 10);
    assert.equal(res.repGained, 0);
    assert.equal(res.newAuditRateBps, 10000);
    assert.equal(res.e1EligibleAfter, false);
    const p = ledger.getPeer("prob-worker-01");
    assert.equal(p.reputation, 0);
    assert.equal(p.reputationDebt, 100 - i * 10);
    assert.equal(p.graduated, false);
  }

  // 10th clean job retires the last 10 debt and graduates the worker at (debt=0, rep=0).
  // Zero-reputation trap guard keeps audit rate at 10,000 bps until reputation > 0!
  const c10 = ledger.resolveAuditedJob("job-clean-10", "prob-worker-01", false, 40);
  assert.equal(c10.debtPaid, 10);
  assert.equal(c10.repGained, 0);
  assert.equal(c10.newAuditRateBps, 10000);
  assert.equal(c10.e1EligibleAfter, true);

  const p10 = ledger.getPeer("prob-worker-01");
  assert.equal(p10.reputationDebt, 0);
  assert.equal(p10.reputation, 0);
  assert.equal(p10.graduated, true);
  assert.equal(p10.auditBoostBps, 0);
  assert.equal(p10.currentAuditRateBps, 10000);
  assert.equal(p10.e1DispatchEligible, true);

  // 11th clean job earns positive reputation (+10) and restores normal graduated base rate (800 bps).
  const c11 = ledger.resolveAuditedJob("job-clean-11", "prob-worker-01", false, 41);
  assert.equal(c11.debtPaid, 0);
  assert.equal(c11.repGained, 10);
  assert.equal(c11.newAuditRateBps, 800);
  assert.equal(c11.e1EligibleAfter, true);

  const p11 = ledger.getPeer("prob-worker-01");
  assert.equal(p11.reputation, 10);
  assert.equal(p11.reputationDebt, 0);
  assert.equal(p11.currentAuditRateBps, 800);
});

test("depleted-worker repeat slash compounds full 120 debt with zero reset", () => {
  const ledger = new ReputationDebtLedger();
  ledger.registerProbationaryPeer("depleted-worker-02", 10, 20);
  ledger.resolveAuditedJob("job-dep-1", "depleted-worker-02", true, 10);
  const r2 = ledger.resolveAuditedJob("job-dep-2", "depleted-worker-02", true, 11);

  assert.equal(r2.repBurned, 0);
  assert.equal(r2.debtAdded, 120);
  assert.equal(r2.newAuditRateBps, 10000);
  assert.equal(r2.e1EligibleAfter, false);

  const p = ledger.getPeer("depleted-worker-02");
  assert.equal(p.reputation, 0);
  assert.equal(p.reputationDebt, 220);
  assert.equal(p.auditBoostBps, 5000);
  assert.equal(p.slashCount, 2);
});

test("partial debt retirement spills remaining clean gain into reputation", () => {
  const ledger = new ReputationDebtLedger({ divergenceRepSlash: 25, cleanRepGain: 10 });
  ledger.registerProbationaryPeer("partial-1", 0, 20);
  const slash = ledger.resolveAuditedJob("s1", "partial-1", true, 0);
  assert.equal(slash.repBurned, 20);
  assert.equal(slash.debtAdded, 5);

  const clean = ledger.resolveAuditedJob("c1", "partial-1", false, 1);
  assert.equal(clean.debtPaid, 5);
  assert.equal(clean.repGained, 5);
  assert.equal(clean.e1EligibleAfter, true);
  assert.equal(clean.newAuditRateBps, 5750); // probation 3500 + (2500 - 250)

  const p = ledger.getPeer("partial-1");
  assert.equal(p.reputationDebt, 0);
  assert.equal(p.reputation, 5);
  assert.equal(p.graduated, false);
});

test("replay rejection and chronological backdate rejection are strictly atomic", () => {
  const ledger = createDefaultReputationDebtLedger();
  ledger.resolveAuditedJob("job-once", "peer-gamma-03", false, 10);

  // Replay rejected without mutating peer state
  const beforeReplay = ledger.getPeer("peer-gamma-03");
  assert.throws(() => ledger.resolveAuditedJob("job-once", "peer-gamma-03", false, 10), /already resolved/);
  assert.deepEqual(ledger.getPeer("peer-gamma-03"), beforeReplay);

  // Backdate (day=9 < joinedDay=10) rejected WITHOUT consuming job ID
  assert.throws(() => ledger.resolveAuditedJob("job-backdate", "peer-gamma-03", true, 9), /cannot precede/);
  assert.equal(ledger.hasResolvedJob("job-backdate"), false);
  assert.deepEqual(ledger.getPeer("peer-gamma-03"), beforeReplay);

  // Submitting same job ID at valid day >= joinedDay succeeds
  const ok = ledger.resolveAuditedJob("job-backdate", "peer-gamma-03", false, 10);
  assert.equal(ok.verdict, "CLEAN");
  assert.equal(ledger.hasResolvedJob("job-backdate"), true);
});

test("identifier sanitization rejects pipe, NUL, empty, and >128 UTF-8 byte IDs", () => {
  const ledger = new ReputationDebtLedger();
  assert.throws(() => ledger.registerFounder("", 0, 100));
  assert.throws(() => ledger.registerFounder("   \t\n ", 0, 100));
  assert.throws(() => ledger.registerFounder("bad|peer", 0, 100));
  assert.throws(() => ledger.registerFounder("bad\0peer", 0, 100));
  assert.throws(() => ledger.registerFounder("a".repeat(MAX_ID_UTF8_BYTES + 1), 0, 100));
  assert.throws(() => ledger.registerFounder("\u00e9".repeat(65), 0, 100)); // 130 UTF-8 bytes

  // Exactly 128 UTF-8 bytes and ASCII-whitespace trimming succeed
  const exact128 = ledger.registerFounder(`  ${"x".repeat(MAX_ID_UTF8_BYTES)}  `, 0, 100);
  assert.equal(exact128.peerId.length, MAX_ID_UTF8_BYTES);
  assert.equal(ledger.getPeer("bad|peer"), undefined);
  assert.equal(ledger.hasResolvedJob("bad\0job"), false);
});

test("INT64_MAX saturating arithmetic for reputation and reputationDebt", () => {
  assert.equal(saturatingAddInt64(INT64_MAX - 5n, 10n), INT64_MAX);
  assert.equal(saturatingAddInt64(INT64_MAX, INT64_MAX), INT64_MAX);

  const repLedger = new ReputationDebtLedger();
  repLedger.registerPeerBigInt("sat-rep", 0n, INT64_MAX - 5n, true);
  repLedger.resolveAuditedJobBigInt("job-sat-rep", "sat-rep", false, 1n);
  assert.equal(repLedger.getPeerBigInt("sat-rep").reputation, INT64_MAX);

  const debtLedger = new ReputationDebtLedger({ divergenceRepSlash: INT64_MAX - 50n });
  debtLedger.registerPeerBigInt("sat-debt", 0n, 0n, true);
  debtLedger.resolveAuditedJobBigInt("job-sat-d1", "sat-debt", true, 0n);
  assert.equal(debtLedger.getPeerBigInt("sat-debt").reputationDebt, INT64_MAX - 50n);
  debtLedger.resolveAuditedJobBigInt("job-sat-d2", "sat-debt", true, 1n);
  assert.equal(debtLedger.getPeerBigInt("sat-debt").reputationDebt, INT64_MAX);
});

test("65,536-entry FIFO replay protection window evicts oldest entry cleanly", () => {
  const ledger = new ReputationDebtLedger();
  ledger.registerFounder("fifo-worker", 0, 500);
  for (let i = 0; i < MAX_RESOLVED_JOBS + 3; i++) {
    ledger.resolveAuditedJob(`j-${i}`, "fifo-worker", false, 1);
  }
  assert.equal(ledger.getResolvedJobCount(), MAX_RESOLVED_JOBS);
  assert.equal(ledger.hasResolvedJob("j-0"), false);
  assert.equal(ledger.hasResolvedJob("j-2"), false);
  assert.equal(ledger.hasResolvedJob("j-3"), true);

  assert.throws(() => ledger.resolveAuditedJob("j-3", "fifo-worker", false, 1), /already resolved/);
  const reAccepted = ledger.resolveAuditedJob("j-0", "fifo-worker", false, 1);
  assert.equal(reAccepted.verdict, "CLEAN");
  assert.equal(ledger.getResolvedJobCount(), MAX_RESOLVED_JOBS);
  assert.equal(ledger.hasResolvedJob("j-3"), false);
  assert.equal(ledger.hasResolvedJob("j-0"), true);
});

test("standalone computeAuditRateBps and isE1DispatchEligible helpers", () => {
  assert.equal(isE1DispatchEligible(0), true);
  assert.equal(isE1DispatchEligible(0n), true);
  assert.equal(isE1DispatchEligible(1), false);
  assert.equal(isE1DispatchEligible({ reputationDebt: 0 }), true);
  assert.equal(isE1DispatchEligible({ reputationDebt: 100 }), false);

  assert.equal(
    computeAuditRateBps({ reputation: 500, reputationDebt: 0, graduated: true, auditBoostBps: 0 }),
    800,
  );
  assert.equal(
    computeAuditRateBps({ reputation: 0, reputationDebt: 0, graduated: true, auditBoostBps: 0 }),
    10000,
  );
  assert.equal(
    computeAuditRateBps({ reputation: 20, reputationDebt: 0, graduated: false, auditBoostBps: 0 }),
    3500,
  );
  assert.equal(
    computeAuditRateBps({ reputation: 0, reputationDebt: 1, graduated: false, auditBoostBps: 0 }),
    10000,
  );
  assert.equal(
    computeAuditRateBps(
      { reputation: 100, reputationDebt: 0, graduated: true, auditBoostBps: 0 },
      { baseRateBps: 400, minFloorBps: 600 },
    ),
    600,
  );
});

test("default ledger summary reflects canonical 4-peer topology", () => {
  const ledger = createDefaultReputationDebtLedger();
  const s = ledger.summary();
  assert.equal(s.activePeers, 4);
  assert.equal(s.graduatedPeers, 2);
  assert.equal(s.barredDebtPeers, 0);
  assert.equal(s.totalSlashes, 0);
  assert.equal(s.totalDebt, 0);
  assert.equal(s.resolvedJobCount, 0);
});
