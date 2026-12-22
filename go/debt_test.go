// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kairos Rails Contributors

package debt

import (
	"errors"
	"fmt"
	"math"
	"strings"
	"testing"
)

func TestProbationarySlashRecoveryAndZeroRepTrapGuard(t *testing.T) {
	l, err := NewReputationDebtLedger(DefaultConfig())
	if err != nil {
		t.Fatalf("new ledger: %v", err)
	}
	p0, err := l.RegisterProbationaryPeer("prob-worker-01", 20, 20)
	if err != nil {
		t.Fatalf("register: %v", err)
	}
	if p0.CurrentAuditRateBps != 3500 || !p0.E1DispatchEligible {
		t.Fatalf("unexpected initial state: %+v", p0)
	}

	slash, err := l.ResolveAuditedJob("job-prob-slash-1", "prob-worker-01", true, 30)
	if err != nil {
		t.Fatalf("slash: %v", err)
	}
	if slash.RepBurned != 20 || slash.DebtAdded != 100 || slash.NewAuditRateBps != 10000 || slash.E1EligibleAfter {
		t.Fatalf("unexpected slash resolution: %+v", slash)
	}

	for i := 1; i <= 9; i++ {
		res, err := l.ResolveAuditedJob(fmt.Sprintf("job-clean-%d", i), "prob-worker-01", false, int64(30+i))
		if err != nil {
			t.Fatalf("clean %d: %v", i, err)
		}
		if res.DebtPaid != 10 || res.RepGained != 0 || res.NewAuditRateBps != 10000 || res.E1EligibleAfter {
			t.Fatalf("clean %d unexpected: %+v", i, res)
		}
	}

	// 10th clean job: debt=0, rep=0, graduated=true, rate=10000 (Zero-Reputation Trap Guard), e1=true
	c10, err := l.ResolveAuditedJob("job-clean-10", "prob-worker-01", false, 40)
	if err != nil {
		t.Fatalf("clean 10: %v", err)
	}
	p10, _ := l.GetPeer("prob-worker-01")
	if p10.ReputationDebt != 0 || p10.Reputation != 0 || !p10.Graduated || c10.NewAuditRateBps != 10000 || !c10.E1EligibleAfter {
		t.Fatalf("10th clean unexpected: peer=%+v res=%+v", p10, c10)
	}

	// 11th clean job: rep=10, rate=800
	c11, err := l.ResolveAuditedJob("job-clean-11", "prob-worker-01", false, 41)
	if err != nil {
		t.Fatalf("clean 11: %v", err)
	}
	p11, _ := l.GetPeer("prob-worker-01")
	if p11.Reputation != 10 || c11.NewAuditRateBps != 800 || !c11.E1EligibleAfter {
		t.Fatalf("11th clean unexpected: peer=%+v res=%+v", p11, c11)
	}
}

func TestDepletedRepeatSlashAndBackdateAtomicity(t *testing.T) {
	l := CreateDefaultReputationDebtLedger()
	if _, err := l.ResolveAuditedJob("bd-1", "peer-gamma-03", true, 9); !errors.Is(err, ErrBackdatedDay) {
		t.Fatalf("expected ErrBackdatedDay, got %v", err)
	}
	if l.HasResolvedJob("bd-1") {
		t.Fatal("backdated job ID must not be consumed")
	}
	if _, err := l.ResolveAuditedJob("bd-1", "peer-gamma-03", true, 10); err != nil {
		t.Fatalf("valid day slash failed: %v", err)
	}
	r2, err := l.ResolveAuditedJob("bd-2", "peer-gamma-03", true, 11)
	if err != nil {
		t.Fatalf("repeat slash failed: %v", err)
	}
	if r2.RepBurned != 0 || r2.DebtAdded != 120 {
		t.Fatalf("expected (0, 120), got (%d, %d)", r2.RepBurned, r2.DebtAdded)
	}
	p, _ := l.GetPeer("peer-gamma-03")
	if p.ReputationDebt != 220 || p.AuditBoostBps != 5000 {
		t.Fatalf("unexpected depleted peer: %+v", p)
	}
}

func TestIdentifierValidationAndInt64Saturation(t *testing.T) {
	l, _ := NewReputationDebtLedger(DefaultConfig())
	for _, bad := range []string{"", "   \t\n", "a|b", "a\x00b", strings.Repeat("x", MaxIDUTF8Bytes+1)} {
		if _, err := l.RegisterFounder(bad, 0, 100); !errors.Is(err, ErrInvalidArgument) {
			t.Fatalf("expected ErrInvalidArgument for %q, got %v", bad, err)
		}
	}

	if _, err := l.RegisterFounder("sat-rep", 0, math.MaxInt64-5); err != nil {
		t.Fatalf("register sat-rep: %v", err)
	}
	if _, err := l.ResolveAuditedJob("j-sat", "sat-rep", false, 1); err != nil {
		t.Fatalf("resolve sat-rep: %v", err)
	}
	p, _ := l.GetPeer("sat-rep")
	if p.Reputation != math.MaxInt64 {
		t.Fatalf("expected INT64_MAX, got %d", p.Reputation)
	}

	cfg := DefaultConfig()
	cfg.DivergenceRepSlash = math.MaxInt64 - 50
	dl, err := NewReputationDebtLedger(cfg)
	if err != nil {
		t.Fatalf("debt ledger: %v", err)
	}
	_, _ = dl.RegisterFounder("sat-debt", 0, 0)
	_, _ = dl.ResolveAuditedJob("d1", "sat-debt", true, 0)
	_, _ = dl.ResolveAuditedJob("d2", "sat-debt", true, 1)
	dp, _ := dl.GetPeer("sat-debt")
	if dp.ReputationDebt != math.MaxInt64 {
		t.Fatalf("expected INT64_MAX debt, got %d", dp.ReputationDebt)
	}
}

func TestFIFOReplayWindowCap(t *testing.T) {
	l, _ := NewReputationDebtLedger(DefaultConfig())
	_, _ = l.RegisterFounder("fifo-worker", 0, 500)
	for i := 0; i < MaxResolvedJobs+3; i++ {
		if _, err := l.ResolveAuditedJob(fmt.Sprintf("j-%d", i), "fifo-worker", false, 1); err != nil {
			t.Fatalf("job %d failed: %v", i, err)
		}
	}
	if l.ResolvedJobCount() != MaxResolvedJobs {
		t.Fatalf("expected %d, got %d", MaxResolvedJobs, l.ResolvedJobCount())
	}
	if _, err := l.ResolveAuditedJob("j-3", "fifo-worker", false, 1); !errors.Is(err, ErrJobReplay) {
		t.Fatalf("expected replay rejection for j-3, got %v", err)
	}
	if _, err := l.ResolveAuditedJob("j-0", "fifo-worker", false, 1); err != nil {
		t.Fatalf("expected evicted j-0 to be accepted, got %v", err)
	}
	if l.ResolvedJobCount() != MaxResolvedJobs {
		t.Fatalf("expected %d after re-accept, got %d", MaxResolvedJobs, l.ResolvedJobCount())
	}
}
