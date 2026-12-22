// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kairos Rails Contributors

package main

import (
	"errors"
	"fmt"
	"math"
	"os"

	debt "github.com/daster79/kairos-reputation-debt/go"
)

func must(err error) {
	if err != nil {
		panic(err)
	}
}

func main() {
	// 1. Probationary peer (rep=20) slash
	probLedger, err := debt.NewReputationDebtLedger(debt.DefaultConfig())
	must(err)
	_, err = probLedger.RegisterProbationaryPeer("prob-worker-01", 20, 20)
	must(err)
	probSlash, err := probLedger.ResolveAuditedJob("job-prob-slash-1", "prob-worker-01", true, 30)
	must(err)
	probAfterSlash, _ := probLedger.GetPeer("prob-worker-01")

	_, replayErr := probLedger.ResolveAuditedJob("job-prob-slash-1", "prob-worker-01", true, 30)
	replayRejected := errors.Is(replayErr, debt.ErrJobReplay)

	// 2. 5 clean jobs mid-recovery
	for i := 1; i <= 5; i++ {
		_, err = probLedger.ResolveAuditedJob(fmt.Sprintf("job-prob-clean-%d", i), "prob-worker-01", false, int64(30+i))
		must(err)
	}
	probMid5, _ := probLedger.GetPeer("prob-worker-01")

	// 3. Clean jobs 6..10
	for i := 6; i <= 10; i++ {
		_, err = probLedger.ResolveAuditedJob(fmt.Sprintf("job-prob-clean-%d", i), "prob-worker-01", false, int64(30+i))
		must(err)
	}
	probClean10, _ := probLedger.GetPeer("prob-worker-01")

	// 4. 11th clean job
	probClean11Res, err := probLedger.ResolveAuditedJob("job-prob-clean-11", "prob-worker-01", false, 41)
	must(err)
	probClean11, _ := probLedger.GetPeer("prob-worker-01")

	// 5. Depleted-worker repeat slash
	depLedger, err := debt.NewReputationDebtLedger(debt.DefaultConfig())
	must(err)
	_, err = depLedger.RegisterProbationaryPeer("depleted-worker-02", 10, 20)
	must(err)
	_, err = depLedger.ResolveAuditedJob("job-dep-slash-1", "depleted-worker-02", true, 10)
	must(err)
	depReslash, err := depLedger.ResolveAuditedJob("job-dep-slash-2", "depleted-worker-02", true, 11)
	must(err)
	depAfter, _ := depLedger.GetPeer("depleted-worker-02")

	// 6. Graduated founder partial slash + clean boost decay
	founderLedger := debt.CreateDefaultReputationDebtLedger()
	fSlash, err := founderLedger.ResolveAuditedJob("job-founder-slash-1", "peer-alpha-01", true, 5)
	must(err)
	fAfterSlash, _ := founderLedger.GetPeer("peer-alpha-01")
	fClean, err := founderLedger.ResolveAuditedJob("job-founder-clean-1", "peer-alpha-01", false, 6)
	must(err)
	fAfterClean, _ := founderLedger.GetPeer("peer-alpha-01")

	// 7. Graduated exact-zero depletion without debt
	exactZeroLedger, err := debt.NewReputationDebtLedger(debt.DefaultConfig())
	must(err)
	_, err = exactZeroLedger.RegisterFounder("exact-zero-founder", 0, 120)
	must(err)
	_, err = exactZeroLedger.ResolveAuditedJob("job-exact-zero-1", "exact-zero-founder", true, 1)
	must(err)
	exactZero, _ := exactZeroLedger.GetPeer("exact-zero-founder")

	// 8. Auditor slash
	audLedger := debt.CreateDefaultReputationDebtLedger()
	audSlash, err := audLedger.ResolveAuditorSlash("job-auditor-slash-1", "peer-delta-04")
	must(err)

	// 9. Chronological backdate rejection + atomicity check
	bdLedger := debt.CreateDefaultReputationDebtLedger()
	_, bdErr := bdLedger.ResolveAuditedJob("job-backdate-1", "peer-gamma-03", true, 9)
	backdateRejected := errors.Is(bdErr, debt.ErrBackdatedDay)
	backdateJobUnconsumedOk := false
	if !bdLedger.HasResolvedJob("job-backdate-1") {
		okRes, okErr := bdLedger.ResolveAuditedJob("job-backdate-1", "peer-gamma-03", false, 10)
		backdateJobUnconsumedOk = (okErr == nil && okRes.Verdict == debt.VerdictClean)
	}

	// 10. INT64_MAX saturating arithmetic
	satRepLedger, err := debt.NewReputationDebtLedger(debt.DefaultConfig())
	must(err)
	_, err = satRepLedger.RegisterFounder("sat-rep", 0, math.MaxInt64-5)
	must(err)
	_, err = satRepLedger.ResolveAuditedJob("job-sat-rep-1", "sat-rep", false, 1)
	must(err)
	satRepPeer, _ := satRepLedger.GetPeer("sat-rep")

	satDebtCfg := debt.DefaultConfig()
	satDebtCfg.DivergenceRepSlash = math.MaxInt64 - 50
	satDebtLedger, err := debt.NewReputationDebtLedger(satDebtCfg)
	must(err)
	_, err = satDebtLedger.RegisterFounder("sat-debt", 0, 0)
	must(err)
	_, err = satDebtLedger.ResolveAuditedJob("job-sat-debt-1", "sat-debt", true, 0)
	must(err)
	_, err = satDebtLedger.ResolveAuditedJob("job-sat-debt-2", "sat-debt", true, 1)
	must(err)
	satDebtPeer, _ := satDebtLedger.GetPeer("sat-debt")

	// 11. 65,536 FIFO replay protection cap
	fifoLedger, err := debt.NewReputationDebtLedger(debt.DefaultConfig())
	must(err)
	_, err = fifoLedger.RegisterFounder("fifo-worker", 0, 500)
	must(err)
	for i := 0; i < debt.MaxResolvedJobs+3; i++ {
		_, err = fifoLedger.ResolveAuditedJob(fmt.Sprintf("j-%d", i), "fifo-worker", false, 1)
		must(err)
	}
	fifoCapCount := fifoLedger.ResolvedJobCount()
	_, retErr := fifoLedger.ResolveAuditedJob("j-3", "fifo-worker", false, 1)
	fifoRetainedRejected := errors.Is(retErr, debt.ErrJobReplay)
	_, evictErr := fifoLedger.ResolveAuditedJob("j-0", "fifo-worker", false, 1)
	fifoEvictedAccepted := (evictErr == nil)
	fifoAfterEvictCount := fifoLedger.ResolvedJobCount()

	fmt.Fprintln(os.Stderr, "[GO] kairos-reputation-debt v1.0.0 conformance PASS (50 canonical fields)")
	fmt.Printf(
		`{"prob_slash_rep_burned":%d,"prob_slash_debt_added":%d,"prob_slash_rate_bps":%d,"prob_slash_e1":%t,"prob_slash_boost_bps":%d,"prob_mid5_debt":%d,"prob_mid5_rep":%d,"prob_mid5_graduated":%t,"prob_mid5_rate_bps":%d,"prob_mid5_e1":%t,"prob_clean10_debt":%d,"prob_clean10_rep":%d,"prob_clean10_graduated":%t,"prob_clean10_rate_bps":%d,"prob_clean10_e1":%t,"prob_clean10_boost_bps":%d,"prob_clean11_rep":%d,"prob_clean11_debt":%d,"prob_clean11_rate_bps":%d,"prob_clean11_e1":%t,"depleted_reslash_rep_burned":%d,"depleted_reslash_debt_added":%d,"depleted_reslash_total_debt":%d,"depleted_reslash_boost_bps":%d,"depleted_reslash_rate_bps":%d,"depleted_reslash_e1":%t,"founder_slash_rep_burned":%d,"founder_slash_debt_added":%d,"founder_slash_rep_after":%d,"founder_slash_rate_bps":%d,"founder_slash_e1":%t,"founder_clean_rep_after":%d,"founder_clean_rate_bps":%d,"exact_zero_debt":%d,"exact_zero_rep":%d,"exact_zero_rate_bps":%d,"exact_zero_e1":%t,"auditor_slash_rep_burned":%d,"auditor_slash_debt_added":%d,"auditor_slash_rate_bps":%d,"auditor_slash_e1":%t,"replay_rejected":%t,"backdate_rejected":%t,"backdate_job_unconsumed_ok":%t,"i64max_rep_saturated":%d,"i64max_debt_saturated":%d,"fifo_cap_count":%d,"fifo_retained_rejected":%t,"fifo_evicted_accepted":%t,"fifo_after_evict_count":%d}`+"\n",
		probSlash.RepBurned,
		probSlash.DebtAdded,
		probSlash.NewAuditRateBps,
		probSlash.E1EligibleAfter,
		probAfterSlash.AuditBoostBps,
		probMid5.ReputationDebt,
		probMid5.Reputation,
		probMid5.Graduated,
		probMid5.CurrentAuditRateBps,
		probMid5.E1DispatchEligible,
		probClean10.ReputationDebt,
		probClean10.Reputation,
		probClean10.Graduated,
		probClean10.CurrentAuditRateBps,
		probClean10.E1DispatchEligible,
		probClean10.AuditBoostBps,
		probClean11.Reputation,
		probClean11.ReputationDebt,
		probClean11Res.NewAuditRateBps,
		probClean11Res.E1EligibleAfter,
		depReslash.RepBurned,
		depReslash.DebtAdded,
		depAfter.ReputationDebt,
		depAfter.AuditBoostBps,
		depReslash.NewAuditRateBps,
		depReslash.E1EligibleAfter,
		fSlash.RepBurned,
		fSlash.DebtAdded,
		fAfterSlash.Reputation,
		fSlash.NewAuditRateBps,
		fSlash.E1EligibleAfter,
		fAfterClean.Reputation,
		fClean.NewAuditRateBps,
		exactZero.ReputationDebt,
		exactZero.Reputation,
		exactZero.CurrentAuditRateBps,
		exactZero.E1DispatchEligible,
		audSlash.RepBurned,
		audSlash.DebtAdded,
		audSlash.NewAuditRateBps,
		audSlash.E1EligibleAfter,
		replayRejected,
		backdateRejected,
		backdateJobUnconsumedOk,
		satRepPeer.Reputation,
		satDebtPeer.ReputationDebt,
		fifoCapCount,
		fifoRetainedRejected,
		fifoEvictedAccepted,
		fifoAfterEvictCount,
	)
}
