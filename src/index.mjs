/**
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Kairos Rails Contributors
 *
 * kairos-reputation-debt v1.0.0 — Persistent Non-Resettable Reputation Debt Ledger.
 * Zero-dependency ESM reference implementation (Node 20+), bit-for-bit conformant
 * with Java 21, ISO C11, C++20, Go, Rust, and Python 3.
 */

export const BPS_DENOMINATOR = 10_000;
export const MAX_RESOLVED_JOBS = 65_536;
export const MAX_ID_UTF8_BYTES = 128;
export const MAX_PEERS = 65_536;
export const INT64_MAX = 9223372036854775807n;

export const DEFAULT_BASE_RATE_BPS = 800;
export const DEFAULT_MIN_FLOOR_BPS = 500;
export const DEFAULT_PROBATION_RATE_BPS = 3_500;
export const DEFAULT_CLEAN_REP_GAIN = 10;
export const DEFAULT_DIVERGENCE_REP_SLASH = 120;
export const DEFAULT_SLASH_AUDIT_BOOST_BPS = 2_500;
export const DEFAULT_CLEAN_BOOST_DECAY_BPS = 250;
export const DEFAULT_GRADUATION_VERIFIED_JOBS = 10;
export const DEFAULT_PROBATION_INITIAL_REP = 20;

const MAX_SAFE_BIGINT = BigInt(Number.MAX_SAFE_INTEGER);

function isAsciiWhitespaceCode(code) {
  return (
    code === 0x20 || // ' '
    code === 0x09 || // '\t'
    code === 0x0a || // '\n'
    code === 0x0d || // '\r'
    code === 0x0c || // '\f'
    code === 0x0b    // '\v'
  );
}

function trimAsciiWhitespace(value) {
  let start = 0;
  let end = value.length;
  while (start < end && isAsciiWhitespaceCode(value.charCodeAt(start))) {
    start += 1;
  }
  while (end > start && isAsciiWhitespaceCode(value.charCodeAt(end - 1))) {
    end -= 1;
  }
  return start === 0 && end === value.length ? value : value.slice(start, end);
}

function requireCleanId(value, label) {
  if (typeof value !== "string") {
    throw new TypeError(`kairos-debt: ${label} must be a string`);
  }
  if (value.includes("|") || value.includes("\0")) {
    throw new Error(`kairos-debt: ${label} must not contain '|' delimiter or NUL`);
  }
  const trimmed = trimAsciiWhitespace(value);
  if (trimmed.length === 0) {
    throw new Error(`kairos-debt: empty ${label}`);
  }
  if (Buffer.byteLength(trimmed, "utf8") > MAX_ID_UTF8_BYTES) {
    throw new RangeError(`kairos-debt: ${label} exceeds ${MAX_ID_UTF8_BYTES} UTF-8 bytes`);
  }
  return trimmed;
}

function requireNonNegSafeInt(value, label) {
  if (!Number.isSafeInteger(value) || value < 0) {
    throw new RangeError(`kairos-debt: ${label} must be a non-negative safe integer (got ${value})`);
  }
  return value;
}

function requirePositiveBps(value, label) {
  if (!Number.isSafeInteger(value) || value <= 0 || value > BPS_DENOMINATOR) {
    throw new RangeError(
      `kairos-debt: ${label} must be an integer in [1..${BPS_DENOMINATOR}] (got ${value})`,
    );
  }
  return value;
}

function requireBoostBps(value, label) {
  if (!Number.isSafeInteger(value) || value < 0 || value > BPS_DENOMINATOR) {
    throw new RangeError(
      `kairos-debt: ${label} must be an integer in [0..${BPS_DENOMINATOR}] (got ${value})`,
    );
  }
  return value;
}

function toNonNegInt64(value, label) {
  if (typeof value === "bigint") {
    if (value < 0n || value > INT64_MAX) {
      throw new RangeError(`kairos-debt: ${label} must be in [0..${INT64_MAX}] (got ${value})`);
    }
    return value;
  }
  if (typeof value === "number") {
    requireNonNegSafeInt(value, label);
    return BigInt(value);
  }
  throw new TypeError(`kairos-debt: ${label} must be a safe integer or bigint`);
}

function toPositiveInt64(value, label) {
  const n = toNonNegInt64(value, label);
  if (n <= 0n) {
    throw new RangeError(`kairos-debt: ${label} must be positive (got ${value})`);
  }
  return n;
}

function toSafeNumber(value, label) {
  if (value < 0n || value > MAX_SAFE_BIGINT) {
    throw new RangeError(
      `kairos-debt: ${label} (${value}) exceeds Number.MAX_SAFE_INTEGER; use *BigInt API for full int64 precision`,
    );
  }
  return Number(value);
}

/**
 * Signed 64-bit saturating addition over [0, INT64_MAX].
 * @param {bigint} a
 * @param {bigint} b
 * @returns {bigint}
 */
export function saturatingAddInt64(a, b) {
  const lhs = toNonNegInt64(a, "a");
  const rhs = toNonNegInt64(b, "b");
  if (rhs > 0n && lhs > INT64_MAX - rhs) {
    return INT64_MAX;
  }
  return lhs + rhs;
}

/**
 * Returns true if and only if a peer has zero persistent reputation debt (E1 high-trust dispatch eligibility).
 * Accepts either a peer state object with `reputationDebt` or a raw non-negative integer/bigint debt value.
 *
 * @param {{ reputationDebt: number | bigint } | number | bigint} peerOrDebt
 * @returns {boolean}
 */
export function isE1DispatchEligible(peerOrDebt) {
  if (peerOrDebt !== null && typeof peerOrDebt === "object") {
    if (!("reputationDebt" in peerOrDebt)) {
      throw new TypeError("kairos-debt: peer state must contain reputationDebt");
    }
    return toNonNegInt64(peerOrDebt.reputationDebt, "reputationDebt") === 0n;
  }
  return toNonNegInt64(peerOrDebt, "reputationDebt") === 0n;
}

/**
 * Computes the deterministic audit sampling rate in basis points [0..10,000] for a peer state.
 *
 * Rules:
 * - If `reputationDebt > 0` OR `(graduated && reputation == 0)` -> `10,000 bps` (100% mandatory audit).
 * - Otherwise `base = graduated ? max(baseRateBps, minFloorBps) : probationRateBps`,
 *   returning `min(10,000, base + auditBoostBps)`.
 *
 * @param {{ reputation: number | bigint, reputationDebt: number | bigint, graduated: boolean, auditBoostBps: number }} state
 * @param {{ baseRateBps?: number, minFloorBps?: number, probationRateBps?: number } | null} [policy]
 * @returns {number}
 */
export function computeAuditRateBps(state, policy = null) {
  if (state === null || typeof state !== "object") {
    throw new TypeError("kairos-debt: state must be an object");
  }
  if (typeof state.graduated !== "boolean") {
    throw new TypeError("kairos-debt: state.graduated must be a boolean");
  }
  const rep = toNonNegInt64(state.reputation, "state.reputation");
  const debt = toNonNegInt64(state.reputationDebt, "state.reputationDebt");
  const boost = requireBoostBps(state.auditBoostBps, "state.auditBoostBps");

  const p = policy ?? {};
  const baseRateBps = requirePositiveBps(p.baseRateBps ?? DEFAULT_BASE_RATE_BPS, "baseRateBps");
  const minFloorBps = requirePositiveBps(p.minFloorBps ?? DEFAULT_MIN_FLOOR_BPS, "minFloorBps");
  const probationRateBps = requirePositiveBps(
    p.probationRateBps ?? DEFAULT_PROBATION_RATE_BPS,
    "probationRateBps",
  );

  if (debt > 0n || (state.graduated && rep === 0n)) {
    return BPS_DENOMINATOR;
  }
  const base = state.graduated ? Math.max(baseRateBps, minFloorBps) : probationRateBps;
  return Math.min(BPS_DENOMINATOR, base + boost);
}

/**
 * Persistent Non-Resettable Reputation Debt Ledger.
 */
export class ReputationDebtLedger {
  #peers = new Map();
  #resolvedJobs = new Map();
  #cleanRepGain;
  #divergenceRepSlash;
  #graduationVerifiedJobs;

  constructor(config = null) {
    const c = config ?? {};
    this.baseRateBps = requirePositiveBps(c.baseRateBps ?? DEFAULT_BASE_RATE_BPS, "baseRateBps");
    this.minFloorBps = requirePositiveBps(c.minFloorBps ?? DEFAULT_MIN_FLOOR_BPS, "minFloorBps");
    this.probationRateBps = requirePositiveBps(
      c.probationRateBps ?? DEFAULT_PROBATION_RATE_BPS,
      "probationRateBps",
    );
    this.#cleanRepGain = toPositiveInt64(c.cleanRepGain ?? DEFAULT_CLEAN_REP_GAIN, "cleanRepGain");
    this.#divergenceRepSlash = toPositiveInt64(
      c.divergenceRepSlash ?? DEFAULT_DIVERGENCE_REP_SLASH,
      "divergenceRepSlash",
    );
    this.slashAuditBoostBps = requirePositiveBps(
      c.slashAuditBoostBps ?? DEFAULT_SLASH_AUDIT_BOOST_BPS,
      "slashAuditBoostBps",
    );
    this.cleanBoostDecayBps = requirePositiveBps(
      c.cleanBoostDecayBps ?? DEFAULT_CLEAN_BOOST_DECAY_BPS,
      "cleanBoostDecayBps",
    );
    this.#graduationVerifiedJobs = toPositiveInt64(
      c.graduationVerifiedJobs ?? DEFAULT_GRADUATION_VERIFIED_JOBS,
      "graduationVerifiedJobs",
    );
  }

  get cleanRepGain() {
    return toSafeNumber(this.#cleanRepGain, "cleanRepGain");
  }

  get cleanRepGainBigInt() {
    return this.#cleanRepGain;
  }

  get divergenceRepSlash() {
    return toSafeNumber(this.#divergenceRepSlash, "divergenceRepSlash");
  }

  get divergenceRepSlashBigInt() {
    return this.#divergenceRepSlash;
  }

  get graduationVerifiedJobs() {
    return toSafeNumber(this.#graduationVerifiedJobs, "graduationVerifiedJobs");
  }

  get graduationVerifiedJobsBigInt() {
    return this.#graduationVerifiedJobs;
  }

  registerFounder(peerId, day, initialRep) {
    return this.registerPeer(peerId, day, initialRep, true);
  }

  registerProbationaryPeer(peerId, day, initialRep = DEFAULT_PROBATION_INITIAL_REP) {
    return this.registerPeer(peerId, day, initialRep, false);
  }

  registerPeer(peerId, day, initialRep, graduated) {
    const snap = this.registerPeerBigInt(
      peerId,
      toNonNegInt64(day, "day"),
      toNonNegInt64(initialRep, "initialRep"),
      graduated,
    );
    return this.#toNumberPeer(snap);
  }

  registerPeerBigInt(peerId, day, initialRep, graduated) {
    const id = requireCleanId(peerId, "peerId");
    const joinedDay = toNonNegInt64(day, "day");
    const rep = toNonNegInt64(initialRep, "initialRep");
    if (typeof graduated !== "boolean") {
      throw new TypeError("kairos-debt: graduated must be a boolean");
    }
    if (this.#peers.has(id)) {
      throw new Error(`kairos-debt: duplicate peer "${id}"`);
    }
    if (this.#peers.size >= MAX_PEERS) {
      throw new Error(`kairos-debt: maximum peer capacity (${MAX_PEERS}) reached`);
    }
    const st = {
      peerId: id,
      joinedDay,
      reputation: rep,
      reputationDebt: 0n,
      graduated,
      consecutiveCleanAudits: 0n,
      verifiedJobs: 0n,
      slashCount: 0n,
      auditBoostBps: 0,
      currentAuditRateBps: 0,
      e1DispatchEligible: true,
    };
    this.#refreshDerived(st);
    this.#peers.set(id, st);
    return { ...st };
  }

  getPeer(peerId) {
    const snap = this.getPeerBigInt(peerId);
    return snap ? this.#toNumberPeer(snap) : undefined;
  }

  getPeerBigInt(peerId) {
    if (typeof peerId !== "string" || peerId.includes("|") || peerId.includes("\0")) {
      return undefined;
    }
    const p = this.#peers.get(trimAsciiWhitespace(peerId));
    return p ? { ...p } : undefined;
  }

  getPeerCount() {
    return this.#peers.size;
  }

  getResolvedJobCount() {
    return this.#resolvedJobs.size;
  }

  hasResolvedJob(jobId) {
    if (typeof jobId !== "string" || jobId.includes("|") || jobId.includes("\0")) {
      return false;
    }
    return this.#resolvedJobs.has(trimAsciiWhitespace(jobId));
  }

  computeAuditRateBps(peerId) {
    const id = requireCleanId(peerId, "peerId");
    const p = this.#peers.get(id);
    if (!p) {
      throw new Error(`kairos-debt: unknown peer "${id}"`);
    }
    return this.#computeAuditRate(p);
  }

  isE1DispatchEligible(peerId) {
    const id = requireCleanId(peerId, "peerId");
    const p = this.#peers.get(id);
    if (!p) {
      throw new Error(`kairos-debt: unknown peer "${id}"`);
    }
    return p.reputationDebt === 0n;
  }

  resolveAuditedJob(jobId, workerId, diverged, currentDay) {
    const res = this.resolveAuditedJobBigInt(
      jobId,
      workerId,
      diverged,
      toNonNegInt64(currentDay, "currentDay"),
    );
    return this.#toNumberResolution(res);
  }

  resolveAuditedJobBigInt(jobId, workerId, diverged, currentDay) {
    const cleanJobId = requireCleanId(jobId, "jobId");
    const cleanWorkerId = requireCleanId(workerId, "workerId");
    if (typeof diverged !== "boolean") {
      throw new TypeError("kairos-debt: diverged must be a boolean");
    }
    const day = toNonNegInt64(currentDay, "currentDay");

    if (this.#resolvedJobs.has(cleanJobId)) {
      throw new Error(`kairos-debt: job "${cleanJobId}" already resolved`);
    }
    const p = this.#peers.get(cleanWorkerId);
    if (!p) {
      throw new Error(`kairos-debt: unknown worker "${cleanWorkerId}"`);
    }
    if (day < p.joinedDay) {
      throw new RangeError(
        `kairos-debt: currentDay (${day}) cannot precede peer.joinedDay (${p.joinedDay})`,
      );
    }

    if (!diverged) {
      this.#recordResolvedJob(cleanJobId, "CLEAN");
      p.verifiedJobs = saturatingAddInt64(p.verifiedJobs, 1n);
      p.consecutiveCleanAudits = saturatingAddInt64(p.consecutiveCleanAudits, 1n);

      const gain = this.#cleanRepGain;
      const pay = gain < p.reputationDebt ? gain : p.reputationDebt;
      p.reputationDebt -= pay;
      const repGained = gain - pay;
      p.reputation = saturatingAddInt64(p.reputation, repGained);

      if (p.auditBoostBps > 0) {
        p.auditBoostBps = Math.max(0, p.auditBoostBps - this.cleanBoostDecayBps);
      }
      if (!p.graduated && p.verifiedJobs >= this.#graduationVerifiedJobs && p.reputationDebt === 0n) {
        p.graduated = true;
      }
      this.#refreshDerived(p);

      return {
        jobId: cleanJobId,
        workerId: cleanWorkerId,
        verdict: "CLEAN",
        repBurned: 0n,
        debtAdded: 0n,
        debtPaid: pay,
        repGained,
        newAuditRateBps: p.currentAuditRateBps,
        e1EligibleAfter: p.e1DispatchEligible,
      };
    }

    return this.#applySlash(cleanJobId, p, "WORKER_SLASHED");
  }

  resolveAuditorSlash(jobId, auditorId) {
    return this.#toNumberResolution(this.resolveAuditorSlashBigInt(jobId, auditorId));
  }

  resolveAuditorSlashBigInt(jobId, auditorId) {
    const cleanJobId = requireCleanId(jobId, "jobId");
    const cleanAuditorId = requireCleanId(auditorId, "auditorId");
    if (this.#resolvedJobs.has(cleanJobId)) {
      throw new Error(`kairos-debt: job "${cleanJobId}" already resolved`);
    }
    const p = this.#peers.get(cleanAuditorId);
    if (!p) {
      throw new Error(`kairos-debt: unknown auditor "${cleanAuditorId}"`);
    }
    return this.#applySlash(cleanJobId, p, "AUDITOR_SLASHED");
  }

  summary() {
    const s = this.summaryBigInt();
    return {
      activePeers: s.activePeers,
      graduatedPeers: s.graduatedPeers,
      barredDebtPeers: s.barredDebtPeers,
      totalSlashes: toSafeNumber(s.totalSlashes, "totalSlashes"),
      totalDebt: toSafeNumber(s.totalDebt, "totalDebt"),
      resolvedJobCount: s.resolvedJobCount,
      peers: s.peers.map((p) => this.#toNumberPeer(p)),
    };
  }

  summaryBigInt() {
    let graduatedPeers = 0;
    let barredDebtPeers = 0;
    let totalSlashes = 0n;
    let totalDebt = 0n;
    const peers = [];
    for (const p of this.#peers.values()) {
      if (p.graduated) graduatedPeers += 1;
      if (p.reputationDebt > 0n) barredDebtPeers += 1;
      totalSlashes = saturatingAddInt64(totalSlashes, p.slashCount);
      totalDebt = saturatingAddInt64(totalDebt, p.reputationDebt);
      peers.push({ ...p });
    }
    return {
      activePeers: this.#peers.size,
      graduatedPeers,
      barredDebtPeers,
      totalSlashes,
      totalDebt,
      resolvedJobCount: this.#resolvedJobs.size,
      peers,
    };
  }

  #applySlash(cleanJobId, p, verdict) {
    this.#recordResolvedJob(cleanJobId, verdict);
    p.slashCount = saturatingAddInt64(p.slashCount, 1n);
    p.consecutiveCleanAudits = 0n;

    const slash = this.#divergenceRepSlash;
    const repBurned = p.reputation < slash ? p.reputation : slash;
    const debtAdded = slash - repBurned;
    p.reputation -= repBurned;
    p.reputationDebt = saturatingAddInt64(p.reputationDebt, debtAdded);
    p.auditBoostBps = Math.min(BPS_DENOMINATOR, p.auditBoostBps + this.slashAuditBoostBps);
    this.#refreshDerived(p);

    return {
      jobId: cleanJobId,
      workerId: p.peerId,
      verdict,
      repBurned,
      debtAdded,
      debtPaid: 0n,
      repGained: 0n,
      newAuditRateBps: p.currentAuditRateBps,
      e1EligibleAfter: p.e1DispatchEligible,
    };
  }

  #recordResolvedJob(jobId, verdict) {
    if (this.#resolvedJobs.size >= MAX_RESOLVED_JOBS) {
      const oldestKey = this.#resolvedJobs.keys().next().value;
      if (oldestKey !== undefined) {
        this.#resolvedJobs.delete(oldestKey);
      }
    }
    this.#resolvedJobs.set(jobId, verdict);
  }

  #computeAuditRate(p) {
    if (p.reputationDebt > 0n || (p.graduated && p.reputation === 0n)) {
      return BPS_DENOMINATOR;
    }
    const base = p.graduated ? Math.max(this.baseRateBps, this.minFloorBps) : this.probationRateBps;
    return Math.min(BPS_DENOMINATOR, base + p.auditBoostBps);
  }

  #refreshDerived(p) {
    p.currentAuditRateBps = this.#computeAuditRate(p);
    p.e1DispatchEligible = p.reputationDebt === 0n;
  }

  #toNumberPeer(p) {
    return {
      peerId: p.peerId,
      joinedDay: toSafeNumber(p.joinedDay, "joinedDay"),
      reputation: toSafeNumber(p.reputation, "reputation"),
      reputationDebt: toSafeNumber(p.reputationDebt, "reputationDebt"),
      graduated: p.graduated,
      consecutiveCleanAudits: toSafeNumber(p.consecutiveCleanAudits, "consecutiveCleanAudits"),
      verifiedJobs: toSafeNumber(p.verifiedJobs, "verifiedJobs"),
      slashCount: toSafeNumber(p.slashCount, "slashCount"),
      auditBoostBps: p.auditBoostBps,
      currentAuditRateBps: p.currentAuditRateBps,
      e1DispatchEligible: p.e1DispatchEligible,
    };
  }

  #toNumberResolution(r) {
    return {
      jobId: r.jobId,
      workerId: r.workerId,
      verdict: r.verdict,
      repBurned: toSafeNumber(r.repBurned, "repBurned"),
      debtAdded: toSafeNumber(r.debtAdded, "debtAdded"),
      debtPaid: toSafeNumber(r.debtPaid, "debtPaid"),
      repGained: toSafeNumber(r.repGained, "repGained"),
      newAuditRateBps: r.newAuditRateBps,
      e1EligibleAfter: r.e1EligibleAfter,
    };
  }
}

/**
 * Creates a canonical 4-peer default reputation-debt ledger (2 graduated founders, 2 probationary peers).
 * @returns {ReputationDebtLedger}
 */
export function createDefaultReputationDebtLedger() {
  const ledger = new ReputationDebtLedger();
  ledger.registerFounder("peer-alpha-01", 0, 500);
  ledger.registerFounder("peer-beta-02", 0, 500);
  ledger.registerProbationaryPeer("peer-gamma-03", 10, DEFAULT_PROBATION_INITIAL_REP);
  ledger.registerProbationaryPeer("peer-delta-04", 30, DEFAULT_PROBATION_INITIAL_REP);
  return ledger;
}
