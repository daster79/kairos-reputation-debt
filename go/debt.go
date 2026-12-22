// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kairos Rails Contributors

// Package debt implements the Persistent Non-Resettable Reputation Debt Ledger
// (kairos-reputation-debt v1.0.0) with zero external dependencies.
package debt

import (
	"errors"
	"fmt"
	"math"
	"strings"
)

const (
	BpsDenominator             = 10_000
	MaxResolvedJobs            = 65_536
	MaxIDUTF8Bytes             = 128
	MaxPeers                   = 65_536
	DefaultBaseRateBps         = 800
	DefaultMinFloorBps         = 500
	DefaultProbationRateBps    = 3_500
	DefaultCleanRepGain        = int64(10)
	DefaultDivergenceRepSlash  = int64(120)
	DefaultSlashAuditBoostBps  = 2_500
	DefaultCleanBoostDecayBps  = 250
	DefaultGraduationJobs      = int64(10)
	DefaultProbationInitialRep = int64(20)
)

// Verdict represents the outcome of resolving an audited job or auditor slash.
type Verdict string

const (
	VerdictClean          Verdict = "CLEAN"
	VerdictWorkerSlashed  Verdict = "WORKER_SLASHED"
	VerdictAuditorSlashed Verdict = "AUDITOR_SLASHED"
)

// Sentinel errors returned by ReputationDebtLedger operations.
var (
	ErrInvalidArgument = errors.New("kairos-debt: invalid argument")
	ErrDuplicatePeer   = errors.New("kairos-debt: duplicate peer")
	ErrUnknownPeer     = errors.New("kairos-debt: unknown peer")
	ErrJobReplay       = errors.New("kairos-debt: job already resolved")
	ErrBackdatedDay    = errors.New("kairos-debt: currentDay precedes peer joinedDay")
	ErrPeerCapacity    = errors.New("kairos-debt: maximum peer capacity reached")
)

// Config defines immutable policy parameters for ReputationDebtLedger.
type Config struct {
	BaseRateBps            int
	MinFloorBps            int
	ProbationRateBps       int
	CleanRepGain           int64
	DivergenceRepSlash     int64
	SlashAuditBoostBps     int
	CleanBoostDecayBps     int
	GraduationVerifiedJobs int64
}

// DefaultConfig returns the canonical kairos-reputation-debt v1.0.0 policy.
func DefaultConfig() Config {
	return Config{
		BaseRateBps:            DefaultBaseRateBps,
		MinFloorBps:            DefaultMinFloorBps,
		ProbationRateBps:       DefaultProbationRateBps,
		CleanRepGain:           DefaultCleanRepGain,
		DivergenceRepSlash:     DefaultDivergenceRepSlash,
		SlashAuditBoostBps:     DefaultSlashAuditBoostBps,
		CleanBoostDecayBps:     DefaultCleanBoostDecayBps,
		GraduationVerifiedJobs: DefaultGraduationJobs,
	}
}

// PeerState is a value snapshot of a peer's reputation-debt state.
type PeerState struct {
	PeerID                 string
	JoinedDay              int64
	Reputation             int64
	ReputationDebt         int64
	Graduated              bool
	ConsecutiveCleanAudits int64
	VerifiedJobs           int64
	SlashCount             int64
	AuditBoostBps          int
	CurrentAuditRateBps    int
	E1DispatchEligible     bool
}

// JobResolution is the outcome of a single audited job or auditor slash.
type JobResolution struct {
	JobID           string
	WorkerID        string
	Verdict         Verdict
	RepBurned       int64
	DebtAdded       int64
	DebtPaid        int64
	RepGained       int64
	NewAuditRateBps int
	E1EligibleAfter bool
}

// LedgerSummary aggregates live ledger metrics.
type LedgerSummary struct {
	ActivePeers      int
	GraduatedPeers   int
	BarredDebtPeers  int
	TotalSlashes     int64
	TotalDebt        int64
	ResolvedJobCount int
	Peers            []PeerState
}

// SaturatingAddInt64 performs non-negative signed 64-bit saturating addition.
func SaturatingAddInt64(a, b int64) int64 {
	if a < 0 {
		a = 0
	}
	if b < 0 {
		b = 0
	}
	if b > 0 && a > math.MaxInt64-b {
		return math.MaxInt64
	}
	return a + b
}

// IsE1DispatchEligible returns true iff persistent reputation debt is zero.
func IsE1DispatchEligible(reputationDebt int64) bool {
	return reputationDebt == 0
}

// ComputeAuditRateBps computes the deterministic audit sampling rate in [0..10_000].
func ComputeAuditRateBps(reputation, reputationDebt int64, graduated bool, auditBoostBps int, cfg Config) (int, error) {
	if reputation < 0 || reputationDebt < 0 {
		return 0, fmt.Errorf("%w: negative reputation or debt", ErrInvalidArgument)
	}
	if auditBoostBps < 0 || auditBoostBps > BpsDenominator {
		return 0, fmt.Errorf("%w: auditBoostBps out of range", ErrInvalidArgument)
	}
	if !validBps(cfg.BaseRateBps) || !validBps(cfg.MinFloorBps) || !validBps(cfg.ProbationRateBps) {
		return 0, fmt.Errorf("%w: invalid bps rate policy", ErrInvalidArgument)
	}
	if reputationDebt > 0 || (graduated && reputation == 0) {
		return BpsDenominator, nil
	}
	base := cfg.ProbationRateBps
	if graduated {
		if cfg.BaseRateBps >= cfg.MinFloorBps {
			base = cfg.BaseRateBps
		} else {
			base = cfg.MinFloorBps
		}
	}
	total := base + auditBoostBps
	if total > BpsDenominator {
		return BpsDenominator, nil
	}
	return total, nil
}

func validBps(v int) bool {
	return v > 0 && v <= BpsDenominator
}

func isASCIIWhitespace(b byte) bool {
	return b == ' ' || b == '\t' || b == '\n' || b == '\r' || b == '\f' || b == '\v'
}

func trimASCIIWhitespace(s string) string {
	start := 0
	end := len(s)
	for start < end && isASCIIWhitespace(s[start]) {
		start++
	}
	for end > start && isASCIIWhitespace(s[end-1]) {
		end--
	}
	return s[start:end]
}

func requireCleanID(raw, label string) (string, error) {
	if strings.ContainsRune(raw, '|') || strings.IndexByte(raw, 0) >= 0 {
		return "", fmt.Errorf("%w: %s contains '|' or NUL", ErrInvalidArgument, label)
	}
	trimmed := trimASCIIWhitespace(raw)
	if len(trimmed) == 0 {
		return "", fmt.Errorf("%w: empty %s", ErrInvalidArgument, label)
	}
	if len(trimmed) > MaxIDUTF8Bytes {
		return "", fmt.Errorf("%w: %s exceeds %d UTF-8 bytes", ErrInvalidArgument, label, MaxIDUTF8Bytes)
	}
	return trimmed, nil
}

// ReputationDebtLedger tracks persistent non-resettable reputation debt,
// bounded 65,536-entry FIFO job replay protection, and chronological guards.
type ReputationDebtLedger struct {
	config       Config
	peers        map[string]*PeerState
	peerOrder    []string
	resolvedJobs map[string]Verdict
	ring         []string
	ringHead     int
	ringCount    int
}

// NewReputationDebtLedger constructs a ledger with validated policy config.
func NewReputationDebtLedger(cfg Config) (*ReputationDebtLedger, error) {
	if !validBps(cfg.BaseRateBps) ||
		!validBps(cfg.MinFloorBps) ||
		!validBps(cfg.ProbationRateBps) ||
		!validBps(cfg.SlashAuditBoostBps) ||
		!validBps(cfg.CleanBoostDecayBps) ||
		cfg.CleanRepGain <= 0 ||
		cfg.DivergenceRepSlash <= 0 ||
		cfg.GraduationVerifiedJobs <= 0 {
		return nil, fmt.Errorf("%w: invalid ledger config", ErrInvalidArgument)
	}
	return &ReputationDebtLedger{
		config:       cfg,
		peers:        make(map[string]*PeerState),
		resolvedJobs: make(map[string]Verdict),
		ring:         make([]string, MaxResolvedJobs),
	}, nil
}

// CreateDefaultReputationDebtLedger returns the canonical 4-peer topology ledger.
func CreateDefaultReputationDebtLedger() *ReputationDebtLedger {
	l, err := NewReputationDebtLedger(DefaultConfig())
	if err != nil {
		panic(err)
	}
	if _, err := l.RegisterFounder("peer-alpha-01", 0, 500); err != nil {
		panic(err)
	}
	if _, err := l.RegisterFounder("peer-beta-02", 0, 500); err != nil {
		panic(err)
	}
	if _, err := l.RegisterProbationaryPeer("peer-gamma-03", 10, DefaultProbationInitialRep); err != nil {
		panic(err)
	}
	if _, err := l.RegisterProbationaryPeer("peer-delta-04", 30, DefaultProbationInitialRep); err != nil {
		panic(err)
	}
	return l
}

func (l *ReputationDebtLedger) Config() Config        { return l.config }
func (l *ReputationDebtLedger) PeerCount() int        { return len(l.peers) }
func (l *ReputationDebtLedger) ResolvedJobCount() int { return len(l.resolvedJobs) }

func (l *ReputationDebtLedger) HasResolvedJob(jobID string) bool {
	if strings.ContainsRune(jobID, '|') || strings.IndexByte(jobID, 0) >= 0 {
		return false
	}
	_, ok := l.resolvedJobs[trimASCIIWhitespace(jobID)]
	return ok
}

func (l *ReputationDebtLedger) RegisterFounder(peerID string, day, initialRep int64) (PeerState, error) {
	return l.RegisterPeer(peerID, day, initialRep, true)
}

func (l *ReputationDebtLedger) RegisterProbationaryPeer(peerID string, day, initialRep int64) (PeerState, error) {
	return l.RegisterPeer(peerID, day, initialRep, false)
}

func (l *ReputationDebtLedger) RegisterPeer(peerID string, day, initialRep int64, graduated bool) (PeerState, error) {
	id, err := requireCleanID(peerID, "peerId")
	if err != nil {
		return PeerState{}, err
	}
	if day < 0 || initialRep < 0 {
		return PeerState{}, fmt.Errorf("%w: negative day or initialRep", ErrInvalidArgument)
	}
	if _, exists := l.peers[id]; exists {
		return PeerState{}, fmt.Errorf("%w: %s", ErrDuplicatePeer, id)
	}
	if len(l.peers) >= MaxPeers {
		return PeerState{}, ErrPeerCapacity
	}
	p := &PeerState{
		PeerID:     id,
		JoinedDay:  day,
		Reputation: initialRep,
		Graduated:  graduated,
	}
	l.refreshDerived(p)
	l.peers[id] = p
	l.peerOrder = append(l.peerOrder, id)
	return *p, nil
}

func (l *ReputationDebtLedger) GetPeer(peerID string) (PeerState, bool) {
	if strings.ContainsRune(peerID, '|') || strings.IndexByte(peerID, 0) >= 0 {
		return PeerState{}, false
	}
	p, ok := l.peers[trimASCIIWhitespace(peerID)]
	if !ok {
		return PeerState{}, false
	}
	return *p, true
}

func (l *ReputationDebtLedger) ComputePeerAuditRateBps(peerID string) (int, error) {
	id, err := requireCleanID(peerID, "peerId")
	if err != nil {
		return 0, err
	}
	p, ok := l.peers[id]
	if !ok {
		return 0, fmt.Errorf("%w: %s", ErrUnknownPeer, id)
	}
	return l.computeRate(p), nil
}

func (l *ReputationDebtLedger) IsPeerE1Eligible(peerID string) (bool, error) {
	id, err := requireCleanID(peerID, "peerId")
	if err != nil {
		return false, err
	}
	p, ok := l.peers[id]
	if !ok {
		return false, fmt.Errorf("%w: %s", ErrUnknownPeer, id)
	}
	return p.ReputationDebt == 0, nil
}

func (l *ReputationDebtLedger) ResolveAuditedJob(jobID, workerID string, diverged bool, currentDay int64) (JobResolution, error) {
	cleanJob, err := requireCleanID(jobID, "jobId")
	if err != nil {
		return JobResolution{}, err
	}
	cleanWorker, err := requireCleanID(workerID, "workerId")
	if err != nil {
		return JobResolution{}, err
	}
	if currentDay < 0 {
		return JobResolution{}, fmt.Errorf("%w: negative currentDay", ErrInvalidArgument)
	}
	if _, exists := l.resolvedJobs[cleanJob]; exists {
		return JobResolution{}, fmt.Errorf("%w: %s", ErrJobReplay, cleanJob)
	}
	p, ok := l.peers[cleanWorker]
	if !ok {
		return JobResolution{}, fmt.Errorf("%w: %s", ErrUnknownPeer, cleanWorker)
	}
	if currentDay < p.JoinedDay {
		return JobResolution{}, fmt.Errorf("%w: %d < %d", ErrBackdatedDay, currentDay, p.JoinedDay)
	}

	if !diverged {
		l.recordResolvedJob(cleanJob, VerdictClean)
		p.VerifiedJobs = SaturatingAddInt64(p.VerifiedJobs, 1)
		p.ConsecutiveCleanAudits = SaturatingAddInt64(p.ConsecutiveCleanAudits, 1)

		gain := l.config.CleanRepGain
		pay := gain
		if p.ReputationDebt < pay {
			pay = p.ReputationDebt
		}
		p.ReputationDebt -= pay
		repGained := gain - pay
		p.Reputation = SaturatingAddInt64(p.Reputation, repGained)

		if p.AuditBoostBps > 0 {
			p.AuditBoostBps -= l.config.CleanBoostDecayBps
			if p.AuditBoostBps < 0 {
				p.AuditBoostBps = 0
			}
		}
		if !p.Graduated && p.VerifiedJobs >= l.config.GraduationVerifiedJobs && p.ReputationDebt == 0 {
			p.Graduated = true
		}
		l.refreshDerived(p)

		return JobResolution{
			JobID:           cleanJob,
			WorkerID:        cleanWorker,
			Verdict:         VerdictClean,
			RepBurned:       0,
			DebtAdded:       0,
			DebtPaid:        pay,
			RepGained:       repGained,
			NewAuditRateBps: p.CurrentAuditRateBps,
			E1EligibleAfter: p.E1DispatchEligible,
		}, nil
	}

	return l.applySlash(cleanJob, p, VerdictWorkerSlashed), nil
}

func (l *ReputationDebtLedger) ResolveAuditorSlash(jobID, auditorID string) (JobResolution, error) {
	cleanJob, err := requireCleanID(jobID, "jobId")
	if err != nil {
		return JobResolution{}, err
	}
	cleanAuditor, err := requireCleanID(auditorID, "auditorId")
	if err != nil {
		return JobResolution{}, err
	}
	if _, exists := l.resolvedJobs[cleanJob]; exists {
		return JobResolution{}, fmt.Errorf("%w: %s", ErrJobReplay, cleanJob)
	}
	p, ok := l.peers[cleanAuditor]
	if !ok {
		return JobResolution{}, fmt.Errorf("%w: %s", ErrUnknownPeer, cleanAuditor)
	}
	return l.applySlash(cleanJob, p, VerdictAuditorSlashed), nil
}

func (l *ReputationDebtLedger) Summary() LedgerSummary {
	out := LedgerSummary{
		ActivePeers:      len(l.peers),
		ResolvedJobCount: len(l.resolvedJobs),
		Peers:            make([]PeerState, 0, len(l.peerOrder)),
	}
	for _, id := range l.peerOrder {
		p := l.peers[id]
		if p.Graduated {
			out.GraduatedPeers++
		}
		if p.ReputationDebt > 0 {
			out.BarredDebtPeers++
		}
		out.TotalSlashes = SaturatingAddInt64(out.TotalSlashes, p.SlashCount)
		out.TotalDebt = SaturatingAddInt64(out.TotalDebt, p.ReputationDebt)
		out.Peers = append(out.Peers, *p)
	}
	return out
}

func (l *ReputationDebtLedger) applySlash(cleanJob string, p *PeerState, verdict Verdict) JobResolution {
	l.recordResolvedJob(cleanJob, verdict)
	p.SlashCount = SaturatingAddInt64(p.SlashCount, 1)
	p.ConsecutiveCleanAudits = 0

	slash := l.config.DivergenceRepSlash
	repBurned := p.Reputation
	if slash < repBurned {
		repBurned = slash
	}
	debtAdded := slash - repBurned
	p.Reputation -= repBurned
	p.ReputationDebt = SaturatingAddInt64(p.ReputationDebt, debtAdded)

	p.AuditBoostBps += l.config.SlashAuditBoostBps
	if p.AuditBoostBps > BpsDenominator {
		p.AuditBoostBps = BpsDenominator
	}
	l.refreshDerived(p)

	return JobResolution{
		JobID:           cleanJob,
		WorkerID:        p.PeerID,
		Verdict:         verdict,
		RepBurned:       repBurned,
		DebtAdded:       debtAdded,
		DebtPaid:        0,
		RepGained:       0,
		NewAuditRateBps: p.CurrentAuditRateBps,
		E1EligibleAfter: p.E1DispatchEligible,
	}
}

func (l *ReputationDebtLedger) recordResolvedJob(jobID string, verdict Verdict) {
	if l.ringCount >= MaxResolvedJobs {
		oldest := l.ring[l.ringHead]
		delete(l.resolvedJobs, oldest)
		l.ring[l.ringHead] = jobID
		l.ringHead = (l.ringHead + 1) % MaxResolvedJobs
	} else {
		idx := (l.ringHead + l.ringCount) % MaxResolvedJobs
		l.ring[idx] = jobID
		l.ringCount++
	}
	l.resolvedJobs[jobID] = verdict
}

func (l *ReputationDebtLedger) computeRate(p *PeerState) int {
	rate, err := ComputeAuditRateBps(p.Reputation, p.ReputationDebt, p.Graduated, p.AuditBoostBps, l.config)
	if err != nil {
		panic(err)
	}
	return rate
}

func (l *ReputationDebtLedger) refreshDerived(p *PeerState) {
	p.CurrentAuditRateBps = l.computeRate(p)
	p.E1DispatchEligible = IsE1DispatchEligible(p.ReputationDebt)
}
