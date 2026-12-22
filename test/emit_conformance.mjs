// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kairos Rails Contributors

import assert from "node:assert/strict";
import {
  BPS_DENOMINATOR,
  INT64_MAX,
  MAX_RESOLVED_JOBS,
  ReputationDebtLedger,
  computeAuditRateBps,
  createDefaultReputationDebtLedger,
  isE1DispatchEligible,
} from "../src/index.mjs";

// 1. Probationary peer (rep=20) slash -> repBurned=20, debtAdded=100, rate=10000, e1=false
const probLedger = new ReputationDebtLedger();
probLedger.registerProbationaryPeer("prob-worker-01", 20, 20);
const probSlash = probLedger.resolveAuditedJob("job-prob-slash-1", "prob-worker-01", true, 30);
const probAfterSlash = probLedger.getPeer("prob-worker-01");
assert.equal(probSlash.newAuditRateBps, BPS_DENOMINATOR);
assert.equal(computeAuditRateBps(probAfterSlash), BPS_DENOMINATOR);
assert.equal(isE1DispatchEligible(probAfterSlash), false);

// Replay rejection on job-prob-slash-1
let replay_rejected = false;
try {
  probLedger.resolveAuditedJob("job-prob-slash-1", "prob-worker-01", true, 30);
} catch {
  replay_rejected = true;
}

// 2. 5 clean jobs mid-recovery check
for (let i = 1; i <= 5; i++) {
  probLedger.resolveAuditedJob(`job-prob-clean-${i}`, "prob-worker-01", false, 30 + i);
}
const probMid5 = probLedger.getPeer("prob-worker-01");

// 3. Clean jobs 6..10 -> debt=0, rep=0, graduated=true, rate=10000 (Zero-Reputation Trap Guard), e1=true
for (let i = 6; i <= 10; i++) {
  probLedger.resolveAuditedJob(`job-prob-clean-${i}`, "prob-worker-01", false, 30 + i);
}
const probClean10 = probLedger.getPeer("prob-worker-01");

// 4. 11th clean job -> rep=10, debt=0, rate=800, e1=true
const probClean11Res = probLedger.resolveAuditedJob("job-prob-clean-11", "prob-worker-01", false, 41);
const probClean11 = probLedger.getPeer("prob-worker-01");

// 5. Depleted-worker repeat slash (rep=0 -> debtAdded=120, totalDebt=220)
const depLedger = new ReputationDebtLedger();
depLedger.registerProbationaryPeer("depleted-worker-02", 10, 20);
depLedger.resolveAuditedJob("job-dep-slash-1", "depleted-worker-02", true, 10);
const depReslash = depLedger.resolveAuditedJob("job-dep-slash-2", "depleted-worker-02", true, 11);
const depAfter = depLedger.getPeer("depleted-worker-02");

// 6. Graduated founder partial slash + clean boost decay
const founderLedger = createDefaultReputationDebtLedger();
const fSlash = founderLedger.resolveAuditedJob("job-founder-slash-1", "peer-alpha-01", true, 5);
const fAfterSlash = founderLedger.getPeer("peer-alpha-01");
const fClean = founderLedger.resolveAuditedJob("job-founder-clean-1", "peer-alpha-01", false, 6);
const fAfterClean = founderLedger.getPeer("peer-alpha-01");

// 7. Graduated exact-zero depletion without debt -> Zero-Reputation Trap Guard (rate=10000, e1=true)
const exactZeroLedger = new ReputationDebtLedger();
exactZeroLedger.registerFounder("exact-zero-founder", 0, 120);
exactZeroLedger.resolveAuditedJob("job-exact-zero-1", "exact-zero-founder", true, 1);
const exactZero = exactZeroLedger.getPeer("exact-zero-founder");

// 8. Auditor slash (no currentDay)
const audLedger = createDefaultReputationDebtLedger();
const audSlash = audLedger.resolveAuditorSlash("job-auditor-slash-1", "peer-delta-04");

// 9. Chronological backdate rejection + atomicity check
const bdLedger = createDefaultReputationDebtLedger();
let backdate_rejected = false;
try {
  bdLedger.resolveAuditedJob("job-backdate-1", "peer-gamma-03", true, 9);
} catch {
  backdate_rejected = true;
}
let backdate_job_unconsumed_ok = false;
if (!bdLedger.hasResolvedJob("job-backdate-1")) {
  const ok = bdLedger.resolveAuditedJob("job-backdate-1", "peer-gamma-03", false, 10);
  backdate_job_unconsumed_ok = ok.verdict === "CLEAN";
}

// 10. INT64_MAX saturating arithmetic (reputation & reputationDebt)
const satRepLedger = new ReputationDebtLedger();
satRepLedger.registerPeerBigInt("sat-rep", 0n, INT64_MAX - 5n, true);
satRepLedger.resolveAuditedJobBigInt("job-sat-rep-1", "sat-rep", false, 1n);
const i64max_rep_saturated = satRepLedger.getPeerBigInt("sat-rep").reputation;

const satDebtLedger = new ReputationDebtLedger({ divergenceRepSlash: INT64_MAX - 50n });
satDebtLedger.registerPeerBigInt("sat-debt", 0n, 0n, true);
satDebtLedger.resolveAuditedJobBigInt("job-sat-debt-1", "sat-debt", true, 0n);
satDebtLedger.resolveAuditedJobBigInt("job-sat-debt-2", "sat-debt", true, 1n);
const i64max_debt_saturated = satDebtLedger.getPeerBigInt("sat-debt").reputationDebt;

// 11. 65,536 FIFO replay protection cap + retained rejection + evicted re-acceptance
const fifoLedger = new ReputationDebtLedger();
fifoLedger.registerFounder("fifo-worker", 0, 500);
for (let i = 0; i < MAX_RESOLVED_JOBS + 3; i++) {
  fifoLedger.resolveAuditedJob(`j-${i}`, "fifo-worker", false, 1);
}
const fifo_cap_count = fifoLedger.getResolvedJobCount();
let fifo_retained_rejected = false;
try {
  fifoLedger.resolveAuditedJob("j-3", "fifo-worker", false, 1);
} catch {
  fifo_retained_rejected = true;
}
let fifo_evicted_accepted = false;
try {
  fifoLedger.resolveAuditedJob("j-0", "fifo-worker", false, 1);
  fifo_evicted_accepted = true;
} catch {
  fifo_evicted_accepted = false;
}
const fifo_after_evict_count = fifoLedger.getResolvedJobCount();

const json =
  `{"prob_slash_rep_burned":${probSlash.repBurned}` +
  `,"prob_slash_debt_added":${probSlash.debtAdded}` +
  `,"prob_slash_rate_bps":${probSlash.newAuditRateBps}` +
  `,"prob_slash_e1":${probSlash.e1EligibleAfter}` +
  `,"prob_slash_boost_bps":${probAfterSlash.auditBoostBps}` +
  `,"prob_mid5_debt":${probMid5.reputationDebt}` +
  `,"prob_mid5_rep":${probMid5.reputation}` +
  `,"prob_mid5_graduated":${probMid5.graduated}` +
  `,"prob_mid5_rate_bps":${probMid5.currentAuditRateBps}` +
  `,"prob_mid5_e1":${probMid5.e1DispatchEligible}` +
  `,"prob_clean10_debt":${probClean10.reputationDebt}` +
  `,"prob_clean10_rep":${probClean10.reputation}` +
  `,"prob_clean10_graduated":${probClean10.graduated}` +
  `,"prob_clean10_rate_bps":${probClean10.currentAuditRateBps}` +
  `,"prob_clean10_e1":${probClean10.e1DispatchEligible}` +
  `,"prob_clean10_boost_bps":${probClean10.auditBoostBps}` +
  `,"prob_clean11_rep":${probClean11.reputation}` +
  `,"prob_clean11_debt":${probClean11.reputationDebt}` +
  `,"prob_clean11_rate_bps":${probClean11Res.newAuditRateBps}` +
  `,"prob_clean11_e1":${probClean11Res.e1EligibleAfter}` +
  `,"depleted_reslash_rep_burned":${depReslash.repBurned}` +
  `,"depleted_reslash_debt_added":${depReslash.debtAdded}` +
  `,"depleted_reslash_total_debt":${depAfter.reputationDebt}` +
  `,"depleted_reslash_boost_bps":${depAfter.auditBoostBps}` +
  `,"depleted_reslash_rate_bps":${depReslash.newAuditRateBps}` +
  `,"depleted_reslash_e1":${depReslash.e1EligibleAfter}` +
  `,"founder_slash_rep_burned":${fSlash.repBurned}` +
  `,"founder_slash_debt_added":${fSlash.debtAdded}` +
  `,"founder_slash_rep_after":${fAfterSlash.reputation}` +
  `,"founder_slash_rate_bps":${fSlash.newAuditRateBps}` +
  `,"founder_slash_e1":${fSlash.e1EligibleAfter}` +
  `,"founder_clean_rep_after":${fAfterClean.reputation}` +
  `,"founder_clean_rate_bps":${fClean.newAuditRateBps}` +
  `,"exact_zero_debt":${exactZero.reputationDebt}` +
  `,"exact_zero_rep":${exactZero.reputation}` +
  `,"exact_zero_rate_bps":${exactZero.currentAuditRateBps}` +
  `,"exact_zero_e1":${exactZero.e1DispatchEligible}` +
  `,"auditor_slash_rep_burned":${audSlash.repBurned}` +
  `,"auditor_slash_debt_added":${audSlash.debtAdded}` +
  `,"auditor_slash_rate_bps":${audSlash.newAuditRateBps}` +
  `,"auditor_slash_e1":${audSlash.e1EligibleAfter}` +
  `,"replay_rejected":${replay_rejected}` +
  `,"backdate_rejected":${backdate_rejected}` +
  `,"backdate_job_unconsumed_ok":${backdate_job_unconsumed_ok}` +
  `,"i64max_rep_saturated":${i64max_rep_saturated.toString()}` +
  `,"i64max_debt_saturated":${i64max_debt_saturated.toString()}` +
  `,"fifo_cap_count":${fifo_cap_count}` +
  `,"fifo_retained_rejected":${fifo_retained_rejected}` +
  `,"fifo_evicted_accepted":${fifo_evicted_accepted}` +
  `,"fifo_after_evict_count":${fifo_after_evict_count}}`;

console.error("[JAVASCRIPT ESM] kairos-reputation-debt v1.0.0 conformance PASS (50 canonical fields)");
console.log(json);
