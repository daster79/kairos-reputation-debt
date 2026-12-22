// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kairos Rails Contributors

export declare const BPS_DENOMINATOR: number;
export declare const MAX_RESOLVED_JOBS: number;
export declare const MAX_ID_UTF8_BYTES: number;
export declare const MAX_PEERS: number;
export declare const INT64_MAX: bigint;

export declare const DEFAULT_BASE_RATE_BPS: number;
export declare const DEFAULT_MIN_FLOOR_BPS: number;
export declare const DEFAULT_PROBATION_RATE_BPS: number;
export declare const DEFAULT_CLEAN_REP_GAIN: number;
export declare const DEFAULT_DIVERGENCE_REP_SLASH: number;
export declare const DEFAULT_SLASH_AUDIT_BOOST_BPS: number;
export declare const DEFAULT_CLEAN_BOOST_DECAY_BPS: number;
export declare const DEFAULT_GRADUATION_VERIFIED_JOBS: number;
export declare const DEFAULT_PROBATION_INITIAL_REP: number;

export type DebtVerdict = "CLEAN" | "WORKER_SLASHED" | "AUDITOR_SLASHED";

export interface AuditRateState {
  reputation: number | bigint;
  reputationDebt: number | bigint;
  graduated: boolean;
  auditBoostBps: number;
}

export interface AuditRatePolicy {
  baseRateBps?: number;
  minFloorBps?: number;
  probationRateBps?: number;
}

export interface ReputationDebtConfig {
  baseRateBps?: number;
  minFloorBps?: number;
  probationRateBps?: number;
  cleanRepGain?: number | bigint;
  divergenceRepSlash?: number | bigint;
  slashAuditBoostBps?: number;
  cleanBoostDecayBps?: number;
  graduationVerifiedJobs?: number | bigint;
}

export interface PeerDebtState {
  peerId: string;
  joinedDay: number;
  reputation: number;
  reputationDebt: number;
  graduated: boolean;
  consecutiveCleanAudits: number;
  verifiedJobs: number;
  slashCount: number;
  auditBoostBps: number;
  currentAuditRateBps: number;
  e1DispatchEligible: boolean;
}

export interface PeerDebtStateBigInt {
  peerId: string;
  joinedDay: bigint;
  reputation: bigint;
  reputationDebt: bigint;
  graduated: boolean;
  consecutiveCleanAudits: bigint;
  verifiedJobs: bigint;
  slashCount: bigint;
  auditBoostBps: number;
  currentAuditRateBps: number;
  e1DispatchEligible: boolean;
}

export interface JobResolution {
  jobId: string;
  workerId: string;
  verdict: DebtVerdict;
  repBurned: number;
  debtAdded: number;
  debtPaid: number;
  repGained: number;
  newAuditRateBps: number;
  e1EligibleAfter: boolean;
}

export interface JobResolutionBigInt {
  jobId: string;
  workerId: string;
  verdict: DebtVerdict;
  repBurned: bigint;
  debtAdded: bigint;
  debtPaid: bigint;
  repGained: bigint;
  newAuditRateBps: number;
  e1EligibleAfter: boolean;
}

export interface LedgerSummary {
  activePeers: number;
  graduatedPeers: number;
  barredDebtPeers: number;
  totalSlashes: number;
  totalDebt: number;
  resolvedJobCount: number;
  peers: PeerDebtState[];
}

export interface LedgerSummaryBigInt {
  activePeers: number;
  graduatedPeers: number;
  barredDebtPeers: number;
  totalSlashes: bigint;
  totalDebt: bigint;
  resolvedJobCount: number;
  peers: PeerDebtStateBigInt[];
}

export declare function saturatingAddInt64(a: number | bigint, b: number | bigint): bigint;

export declare function isE1DispatchEligible(
  peerOrDebt: Readonly<{ reputationDebt: number | bigint }> | number | bigint,
): boolean;

export declare function computeAuditRateBps(
  state: Readonly<AuditRateState>,
  policy?: Readonly<AuditRatePolicy> | null,
): number;

export declare class ReputationDebtLedger {
  readonly baseRateBps: number;
  readonly minFloorBps: number;
  readonly probationRateBps: number;
  readonly slashAuditBoostBps: number;
  readonly cleanBoostDecayBps: number;
  readonly cleanRepGain: number;
  readonly cleanRepGainBigInt: bigint;
  readonly divergenceRepSlash: number;
  readonly divergenceRepSlashBigInt: bigint;
  readonly graduationVerifiedJobs: number;
  readonly graduationVerifiedJobsBigInt: bigint;

  constructor(config?: Readonly<ReputationDebtConfig> | null);

  registerFounder(peerId: string, day: number, initialRep: number): PeerDebtState;
  registerProbationaryPeer(peerId: string, day: number, initialRep?: number): PeerDebtState;
  registerPeer(peerId: string, day: number, initialRep: number, graduated: boolean): PeerDebtState;
  registerPeerBigInt(
    peerId: string,
    day: bigint,
    initialRep: bigint,
    graduated: boolean,
  ): PeerDebtStateBigInt;

  getPeer(peerId: string): PeerDebtState | undefined;
  getPeerBigInt(peerId: string): PeerDebtStateBigInt | undefined;
  getPeerCount(): number;
  getResolvedJobCount(): number;
  hasResolvedJob(jobId: string): boolean;

  computeAuditRateBps(peerId: string): number;
  isE1DispatchEligible(peerId: string): boolean;

  resolveAuditedJob(
    jobId: string,
    workerId: string,
    diverged: boolean,
    currentDay: number,
  ): JobResolution;
  resolveAuditedJobBigInt(
    jobId: string,
    workerId: string,
    diverged: boolean,
    currentDay: bigint,
  ): JobResolutionBigInt;

  resolveAuditorSlash(jobId: string, auditorId: string): JobResolution;
  resolveAuditorSlashBigInt(jobId: string, auditorId: string): JobResolutionBigInt;

  summary(): LedgerSummary;
  summaryBigInt(): LedgerSummaryBigInt;
}

export declare function createDefaultReputationDebtLedger(): ReputationDebtLedger;
