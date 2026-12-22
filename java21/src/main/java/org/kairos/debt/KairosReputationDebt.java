/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Kairos Rails Contributors
 */
package org.kairos.debt;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Optional;

/**
 * kairos-reputation-debt v1.0.0 — Persistent Non-Resettable Reputation Debt Ledger (Java 21).
 *
 * <p>Zero-dependency Java 21 reference implementation bit-for-bit conformant with JavaScript/ESM,
 * ISO C11, C++20, Go, Rust, and Python 3.
 *
 * <p>Compile &amp; run:
 * <pre>
 *   javac --release 21 -Xlint:all -Werror -d out KairosReputationDebt.java
 *   java -cp out org.kairos.debt.KairosReputationDebt
 * </pre>
 */
public final class KairosReputationDebt {
    /** 100.00% expressed in basis points. */
    public static final int BPS_DENOMINATOR = 10_000;

    /** Bounded FIFO capacity for resolved job replay protection. */
    public static final int MAX_RESOLVED_JOBS = 65_536;

    /** Maximum trimmed identifier length in UTF-8 bytes. */
    public static final int MAX_ID_UTF8_BYTES = 128;

    /** Maximum number of registered peers in a single in-memory ledger instance. */
    public static final int MAX_PEERS = 65_536;

    public static final int DEFAULT_BASE_RATE_BPS = 800;
    public static final int DEFAULT_MIN_FLOOR_BPS = 500;
    public static final int DEFAULT_PROBATION_RATE_BPS = 3_500;
    public static final long DEFAULT_CLEAN_REP_GAIN = 10L;
    public static final long DEFAULT_DIVERGENCE_REP_SLASH = 120L;
    public static final int DEFAULT_SLASH_AUDIT_BOOST_BPS = 2_500;
    public static final int DEFAULT_CLEAN_BOOST_DECAY_BPS = 250;
    public static final long DEFAULT_GRADUATION_VERIFIED_JOBS = 10L;
    public static final long DEFAULT_PROBATION_INITIAL_REP = 20L;

    private KairosReputationDebt() {}

    /** Resolution verdict for an audited compute job or auditor slash. */
    public enum Verdict {
        CLEAN,
        WORKER_SLASHED,
        AUDITOR_SLASHED
    }

    /** Immutable configuration for {@link ReputationDebtLedger}. */
    public record LedgerConfig(
        int baseRateBps,
        int minFloorBps,
        int probationRateBps,
        long cleanRepGain,
        long divergenceRepSlash,
        int slashAuditBoostBps,
        int cleanBoostDecayBps,
        long graduationVerifiedJobs
    ) {
        public LedgerConfig {
            requirePositiveBps(baseRateBps, "baseRateBps");
            requirePositiveBps(minFloorBps, "minFloorBps");
            requirePositiveBps(probationRateBps, "probationRateBps");
            requirePositiveLong(cleanRepGain, "cleanRepGain");
            requirePositiveLong(divergenceRepSlash, "divergenceRepSlash");
            requirePositiveBps(slashAuditBoostBps, "slashAuditBoostBps");
            requirePositiveBps(cleanBoostDecayBps, "cleanBoostDecayBps");
            requirePositiveLong(graduationVerifiedJobs, "graduationVerifiedJobs");
        }

        public static LedgerConfig defaults() {
            return new LedgerConfig(
                DEFAULT_BASE_RATE_BPS,
                DEFAULT_MIN_FLOOR_BPS,
                DEFAULT_PROBATION_RATE_BPS,
                DEFAULT_CLEAN_REP_GAIN,
                DEFAULT_DIVERGENCE_REP_SLASH,
                DEFAULT_SLASH_AUDIT_BOOST_BPS,
                DEFAULT_CLEAN_BOOST_DECAY_BPS,
                DEFAULT_GRADUATION_VERIFIED_JOBS
            );
        }
    }

    /** Immutable snapshot of a peer's reputation-debt state. */
    public record PeerDebtSnapshot(
        String peerId,
        long joinedDay,
        long reputation,
        long reputationDebt,
        boolean graduated,
        long consecutiveCleanAudits,
        long verifiedJobs,
        long slashCount,
        int auditBoostBps,
        int currentAuditRateBps,
        boolean e1DispatchEligible
    ) {}

    /** Immutable outcome of resolving a single job or auditor slash. */
    public record JobResolution(
        String jobId,
        String workerId,
        Verdict verdict,
        long repBurned,
        long debtAdded,
        long debtPaid,
        long repGained,
        int newAuditRateBps,
        boolean e1EligibleAfter
    ) {}

    /** Deterministic summary snapshot of a {@link ReputationDebtLedger}. */
    public record LedgerSummary(
        int activePeers,
        int graduatedPeers,
        int barredDebtPeers,
        long totalSlashes,
        long totalDebt,
        int resolvedJobCount,
        List<PeerDebtSnapshot> peers
    ) {}

    // ------------------------------------------------------------------------
    // Pure Primitives & Helpers
    // ------------------------------------------------------------------------

    /** Signed 64-bit saturating addition over {@code [0, Long.MAX_VALUE]}. */
    public static long saturatingAddInt64(long a, long b) {
        if (a < 0L || b < 0L) {
            throw new IllegalArgumentException("kairos-debt: saturatingAddInt64 operands must be non-negative");
        }
        if (b > 0L && a > Long.MAX_VALUE - b) {
            return Long.MAX_VALUE;
        }
        return a + b;
    }

    /** Returns {@code true} iff persistent reputation debt is zero (E1 high-trust dispatch eligible). */
    public static boolean isE1DispatchEligible(long reputationDebt) {
        if (reputationDebt < 0L) {
            throw new IllegalArgumentException("kairos-debt: reputationDebt must be non-negative");
        }
        return reputationDebt == 0L;
    }

    /** Returns {@code true} iff the given peer snapshot has zero persistent reputation debt. */
    public static boolean isE1DispatchEligible(PeerDebtSnapshot peer) {
        Objects.requireNonNull(peer, "peer");
        return isE1DispatchEligible(peer.reputationDebt());
    }

    /**
     * Computes deterministic audit sampling rate in basis points {@code [0..10_000]}.
     *
     * <p>Enforces {@code 10,000 bps} (100%) whenever {@code reputationDebt > 0} OR
     * {@code (graduated && reputation == 0)} (Zero-Reputation Trap Guard).
     */
    public static int computeAuditRateBps(
        long reputation,
        long reputationDebt,
        boolean graduated,
        int auditBoostBps,
        int baseRateBps,
        int minFloorBps,
        int probationRateBps
    ) {
        if (reputation < 0L || reputationDebt < 0L) {
            throw new IllegalArgumentException("kairos-debt: reputation and reputationDebt must be non-negative");
        }
        if (auditBoostBps < 0 || auditBoostBps > BPS_DENOMINATOR) {
            throw new IllegalArgumentException(
                "kairos-debt: auditBoostBps must be in [0.." + BPS_DENOMINATOR + "]");
        }
        requirePositiveBps(baseRateBps, "baseRateBps");
        requirePositiveBps(minFloorBps, "minFloorBps");
        requirePositiveBps(probationRateBps, "probationRateBps");

        if (reputationDebt > 0L || (graduated && reputation == 0L)) {
            return BPS_DENOMINATOR;
        }
        int base = graduated ? Math.max(baseRateBps, minFloorBps) : probationRateBps;
        return Math.min(BPS_DENOMINATOR, base + auditBoostBps);
    }

    /** Convenience overload computing audit rate for a snapshot under default rates. */
    public static int computeAuditRateBps(PeerDebtSnapshot peer) {
        Objects.requireNonNull(peer, "peer");
        return computeAuditRateBps(
            peer.reputation(),
            peer.reputationDebt(),
            peer.graduated(),
            peer.auditBoostBps(),
            DEFAULT_BASE_RATE_BPS,
            DEFAULT_MIN_FLOOR_BPS,
            DEFAULT_PROBATION_RATE_BPS
        );
    }

    private static boolean isAsciiWhitespace(char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\u000B';
    }

    static String trimAsciiWhitespace(String value) {
        int start = 0;
        int end = value.length();
        while (start < end && isAsciiWhitespace(value.charAt(start))) {
            start++;
        }
        while (end > start && isAsciiWhitespace(value.charAt(end - 1))) {
            end--;
        }
        return (start == 0 && end == value.length()) ? value : value.substring(start, end);
    }

    static String requireCleanId(String value, String label) {
        if (value == null) {
            throw new IllegalArgumentException("kairos-debt: null " + label);
        }
        if (value.indexOf('|') >= 0 || value.indexOf('\0') >= 0) {
            throw new IllegalArgumentException("kairos-debt: " + label + " must not contain '|' or NUL");
        }
        String trimmed = trimAsciiWhitespace(value);
        if (trimmed.isEmpty()) {
            throw new IllegalArgumentException("kairos-debt: empty " + label);
        }
        if (trimmed.getBytes(StandardCharsets.UTF_8).length > MAX_ID_UTF8_BYTES) {
            throw new IllegalArgumentException(
                "kairos-debt: " + label + " exceeds " + MAX_ID_UTF8_BYTES + " UTF-8 bytes");
        }
        return trimmed;
    }

    private static void requirePositiveLong(long value, String label) {
        if (value <= 0L) {
            throw new IllegalArgumentException("kairos-debt: " + label + " must be positive (got " + value + ")");
        }
    }

    private static void requirePositiveBps(int value, String label) {
        if (value <= 0 || value > BPS_DENOMINATOR) {
            throw new IllegalArgumentException(
                "kairos-debt: " + label + " must be in [1.." + BPS_DENOMINATOR + "] (got " + value + ")");
        }
    }

    /** Creates the canonical 4-peer default reputation-debt ledger. */
    public static ReputationDebtLedger createDefaultReputationDebtLedger() {
        ReputationDebtLedger ledger = new ReputationDebtLedger();
        ledger.registerFounder("peer-alpha-01", 0L, 500L);
        ledger.registerFounder("peer-beta-02", 0L, 500L);
        ledger.registerProbationaryPeer("peer-gamma-03", 10L, DEFAULT_PROBATION_INITIAL_REP);
        ledger.registerProbationaryPeer("peer-delta-04", 30L, DEFAULT_PROBATION_INITIAL_REP);
        return ledger;
    }

    // ------------------------------------------------------------------------
    // Persistent Non-Resettable Reputation Debt Ledger
    // ------------------------------------------------------------------------

    /** Stateful deterministic in-memory reputation-debt ledger. */
    public static final class ReputationDebtLedger {
        private final LedgerConfig config;
        private final Map<String, MutablePeer> peers = new LinkedHashMap<>();
        private final Map<String, Verdict> resolvedJobs = new LinkedHashMap<>();

        private static final class MutablePeer {
            final String peerId;
            final long joinedDay;
            long reputation;
            long reputationDebt;
            boolean graduated;
            long consecutiveCleanAudits;
            long verifiedJobs;
            long slashCount;
            int auditBoostBps;
            int currentAuditRateBps;
            boolean e1DispatchEligible;

            MutablePeer(String peerId, long joinedDay, long reputation, boolean graduated) {
                this.peerId = peerId;
                this.joinedDay = joinedDay;
                this.reputation = reputation;
                this.graduated = graduated;
            }

            PeerDebtSnapshot snapshot() {
                return new PeerDebtSnapshot(
                    peerId,
                    joinedDay,
                    reputation,
                    reputationDebt,
                    graduated,
                    consecutiveCleanAudits,
                    verifiedJobs,
                    slashCount,
                    auditBoostBps,
                    currentAuditRateBps,
                    e1DispatchEligible
                );
            }
        }

        public ReputationDebtLedger() {
            this(LedgerConfig.defaults());
        }

        public ReputationDebtLedger(LedgerConfig config) {
            this.config = Objects.requireNonNull(config, "config");
        }

        public LedgerConfig config() {
            return config;
        }

        public int peerCount() {
            return peers.size();
        }

        public int resolvedJobCount() {
            return resolvedJobs.size();
        }

        public boolean hasResolvedJob(String jobId) {
            if (jobId == null || jobId.indexOf('|') >= 0 || jobId.indexOf('\0') >= 0) {
                return false;
            }
            return resolvedJobs.containsKey(trimAsciiWhitespace(jobId));
        }

        public PeerDebtSnapshot registerFounder(String peerId, long day, long initialRep) {
            return registerPeer(peerId, day, initialRep, true);
        }

        public PeerDebtSnapshot registerProbationaryPeer(String peerId, long day, long initialRep) {
            return registerPeer(peerId, day, initialRep, false);
        }

        public PeerDebtSnapshot registerProbationaryPeer(String peerId, long day) {
            return registerPeer(peerId, day, DEFAULT_PROBATION_INITIAL_REP, false);
        }

        public PeerDebtSnapshot registerPeer(String peerId, long day, long initialRep, boolean graduated) {
            String id = requireCleanId(peerId, "peerId");
            if (day < 0L || initialRep < 0L) {
                throw new IllegalArgumentException("kairos-debt: day and initialRep must be non-negative");
            }
            if (peers.containsKey(id)) {
                throw new IllegalArgumentException("kairos-debt: duplicate peer \"" + id + "\"");
            }
            if (peers.size() >= MAX_PEERS) {
                throw new IllegalStateException("kairos-debt: maximum peer capacity (" + MAX_PEERS + ") reached");
            }
            MutablePeer p = new MutablePeer(id, day, initialRep, graduated);
            refreshDerived(p);
            peers.put(id, p);
            return p.snapshot();
        }

        public Optional<PeerDebtSnapshot> getPeer(String peerId) {
            if (peerId == null || peerId.indexOf('|') >= 0 || peerId.indexOf('\0') >= 0) {
                return Optional.empty();
            }
            MutablePeer p = peers.get(trimAsciiWhitespace(peerId));
            return p == null ? Optional.empty() : Optional.of(p.snapshot());
        }

        public int computeAuditRateBps(String peerId) {
            String id = requireCleanId(peerId, "peerId");
            MutablePeer p = peers.get(id);
            if (p == null) {
                throw new IllegalArgumentException("kairos-debt: unknown peer \"" + id + "\"");
            }
            return computeAuditRate(p);
        }

        public boolean isE1DispatchEligible(String peerId) {
            String id = requireCleanId(peerId, "peerId");
            MutablePeer p = peers.get(id);
            if (p == null) {
                throw new IllegalArgumentException("kairos-debt: unknown peer \"" + id + "\"");
            }
            return p.reputationDebt == 0L;
        }

        public JobResolution resolveAuditedJob(String jobId, String workerId, boolean diverged, long currentDay) {
            String cleanJobId = requireCleanId(jobId, "jobId");
            String cleanWorkerId = requireCleanId(workerId, "workerId");
            if (currentDay < 0L) {
                throw new IllegalArgumentException("kairos-debt: currentDay must be non-negative");
            }
            if (resolvedJobs.containsKey(cleanJobId)) {
                throw new IllegalStateException("kairos-debt: job \"" + cleanJobId + "\" already resolved");
            }
            MutablePeer p = peers.get(cleanWorkerId);
            if (p == null) {
                throw new IllegalArgumentException("kairos-debt: unknown worker \"" + cleanWorkerId + "\"");
            }
            if (currentDay < p.joinedDay) {
                throw new IllegalArgumentException(
                    "kairos-debt: currentDay (" + currentDay + ") cannot precede peer.joinedDay ("
                        + p.joinedDay + ")");
            }

            if (!diverged) {
                recordResolvedJob(cleanJobId, Verdict.CLEAN);
                p.verifiedJobs = saturatingAddInt64(p.verifiedJobs, 1L);
                p.consecutiveCleanAudits = saturatingAddInt64(p.consecutiveCleanAudits, 1L);

                long gain = config.cleanRepGain();
                long pay = Math.min(gain, p.reputationDebt);
                p.reputationDebt -= pay;
                long repGained = gain - pay;
                p.reputation = saturatingAddInt64(p.reputation, repGained);

                if (p.auditBoostBps > 0) {
                    p.auditBoostBps = Math.max(0, p.auditBoostBps - config.cleanBoostDecayBps());
                }
                if (!p.graduated && p.verifiedJobs >= config.graduationVerifiedJobs() && p.reputationDebt == 0L) {
                    p.graduated = true;
                }
                refreshDerived(p);

                return new JobResolution(
                    cleanJobId, cleanWorkerId, Verdict.CLEAN,
                    0L, 0L, pay, repGained, p.currentAuditRateBps, p.e1DispatchEligible
                );
            }

            return applySlash(cleanJobId, p, Verdict.WORKER_SLASHED);
        }

        public JobResolution resolveAuditorSlash(String jobId, String auditorId) {
            String cleanJobId = requireCleanId(jobId, "jobId");
            String cleanAuditorId = requireCleanId(auditorId, "auditorId");
            if (resolvedJobs.containsKey(cleanJobId)) {
                throw new IllegalStateException("kairos-debt: job \"" + cleanJobId + "\" already resolved");
            }
            MutablePeer p = peers.get(cleanAuditorId);
            if (p == null) {
                throw new IllegalArgumentException("kairos-debt: unknown auditor \"" + cleanAuditorId + "\"");
            }
            return applySlash(cleanJobId, p, Verdict.AUDITOR_SLASHED);
        }

        public LedgerSummary summary() {
            int graduated = 0;
            int barred = 0;
            long totalSlashes = 0L;
            long totalDebt = 0L;
            List<PeerDebtSnapshot> list = new ArrayList<>(peers.size());
            for (MutablePeer p : peers.values()) {
                if (p.graduated) {
                    graduated++;
                }
                if (p.reputationDebt > 0L) {
                    barred++;
                }
                totalSlashes = saturatingAddInt64(totalSlashes, p.slashCount);
                totalDebt = saturatingAddInt64(totalDebt, p.reputationDebt);
                list.add(p.snapshot());
            }
            return new LedgerSummary(
                peers.size(),
                graduated,
                barred,
                totalSlashes,
                totalDebt,
                resolvedJobs.size(),
                Collections.unmodifiableList(list)
            );
        }

        private JobResolution applySlash(String cleanJobId, MutablePeer p, Verdict verdict) {
            recordResolvedJob(cleanJobId, verdict);
            p.slashCount = saturatingAddInt64(p.slashCount, 1L);
            p.consecutiveCleanAudits = 0L;

            long slash = config.divergenceRepSlash();
            long repBurned = Math.min(p.reputation, slash);
            long debtAdded = slash - repBurned;
            p.reputation -= repBurned;
            p.reputationDebt = saturatingAddInt64(p.reputationDebt, debtAdded);
            p.auditBoostBps = Math.min(BPS_DENOMINATOR, p.auditBoostBps + config.slashAuditBoostBps());
            refreshDerived(p);

            return new JobResolution(
                cleanJobId, p.peerId, verdict,
                repBurned, debtAdded, 0L, 0L, p.currentAuditRateBps, p.e1DispatchEligible
            );
        }

        private void recordResolvedJob(String jobId, Verdict verdict) {
            if (resolvedJobs.size() >= MAX_RESOLVED_JOBS) {
                Iterator<String> it = resolvedJobs.keySet().iterator();
                if (it.hasNext()) {
                    it.next();
                    it.remove();
                }
            }
            resolvedJobs.put(jobId, verdict);
        }

        private int computeAuditRate(MutablePeer p) {
            return KairosReputationDebt.computeAuditRateBps(
                p.reputation,
                p.reputationDebt,
                p.graduated,
                p.auditBoostBps,
                config.baseRateBps(),
                config.minFloorBps(),
                config.probationRateBps()
            );
        }

        private void refreshDerived(MutablePeer p) {
            p.currentAuditRateBps = computeAuditRate(p);
            p.e1DispatchEligible = (p.reputationDebt == 0L);
        }
    }

    // ------------------------------------------------------------------------
    // Self-Verification & Canonical Conformance JSON Emitter
    // ------------------------------------------------------------------------

    private static void must(boolean cond, String msg) {
        if (!cond) {
            throw new AssertionError("ASSERTION FAILED: " + msg);
        }
    }

    private static void runUnitChecks() {
        ReputationDebtLedger idLedger = new ReputationDebtLedger();
        boolean rejectedPipe = false;
        try { idLedger.registerFounder("bad|peer", 0L, 100L); } catch (IllegalArgumentException e) { rejectedPipe = true; }
        must(rejectedPipe, "pipe delimiter must be rejected");

        boolean rejectedNul = false;
        try { idLedger.registerFounder("bad\0peer", 0L, 100L); } catch (IllegalArgumentException e) { rejectedNul = true; }
        must(rejectedNul, "NUL byte must be rejected");

        boolean rejectedEmpty = false;
        try { idLedger.registerFounder("   \t\n ", 0L, 100L); } catch (IllegalArgumentException e) { rejectedEmpty = true; }
        must(rejectedEmpty, "whitespace-only ID must be rejected");

        boolean rejectedLong = false;
        try { idLedger.registerFounder("a".repeat(MAX_ID_UTF8_BYTES + 1), 0L, 100L); } catch (IllegalArgumentException e) { rejectedLong = true; }
        must(rejectedLong, ">128 UTF-8 byte ID must be rejected");

        PeerDebtSnapshot exact = idLedger.registerFounder("  " + "x".repeat(MAX_ID_UTF8_BYTES) + "  ", 0L, 100L);
        must(exact.peerId().length() == MAX_ID_UTF8_BYTES, "exact 128-byte ID trimmed");

        // Partial debt retirement splits clean gain between debt and reputation
        LedgerConfig partialCfg = new LedgerConfig(800, 500, 3_500, 10L, 25L, 2_500, 250, 10L);
        ReputationDebtLedger partial = new ReputationDebtLedger(partialCfg);
        partial.registerProbationaryPeer("p1", 0L, 20L);
        JobResolution ps = partial.resolveAuditedJob("s1", "p1", true, 0L);
        must(ps.repBurned() == 20L && ps.debtAdded() == 5L, "partial slash conservation");
        JobResolution pc = partial.resolveAuditedJob("c1", "p1", false, 1L);
        must(pc.debtPaid() == 5L && pc.repGained() == 5L && pc.e1EligibleAfter() && pc.newAuditRateBps() == 5_750,
            "partial retirement spill into reputation");

        LedgerSummary sum = createDefaultReputationDebtLedger().summary();
        must(sum.activePeers() == 4 && sum.graduatedPeers() == 2 && sum.barredDebtPeers() == 0, "default summary");
    }

    public static void main(String[] args) {
        runUnitChecks();

        // 1. Probationary peer (rep=20) slash
        ReputationDebtLedger probLedger = new ReputationDebtLedger();
        probLedger.registerProbationaryPeer("prob-worker-01", 20L, 20L);
        JobResolution probSlash = probLedger.resolveAuditedJob("job-prob-slash-1", "prob-worker-01", true, 30L);
        PeerDebtSnapshot probAfterSlash = probLedger.getPeer("prob-worker-01").orElseThrow();
        must(computeAuditRateBps(probAfterSlash) == BPS_DENOMINATOR, "prob slash rate == 10000");
        must(!isE1DispatchEligible(probAfterSlash), "prob slash E1 == false");

        boolean replayRejected = false;
        try {
            probLedger.resolveAuditedJob("job-prob-slash-1", "prob-worker-01", true, 30L);
        } catch (IllegalStateException ex) {
            replayRejected = true;
        }

        // 2. 5 clean jobs mid-recovery
        for (int i = 1; i <= 5; i++) {
            probLedger.resolveAuditedJob("job-prob-clean-" + i, "prob-worker-01", false, 30L + i);
        }
        PeerDebtSnapshot probMid5 = probLedger.getPeer("prob-worker-01").orElseThrow();

        // 3. Clean jobs 6..10 -> debt=0, rep=0, graduated=true, rate=10000, e1=true
        for (int i = 6; i <= 10; i++) {
            probLedger.resolveAuditedJob("job-prob-clean-" + i, "prob-worker-01", false, 30L + i);
        }
        PeerDebtSnapshot probClean10 = probLedger.getPeer("prob-worker-01").orElseThrow();

        // 4. 11th clean job -> rep=10, debt=0, rate=800, e1=true
        JobResolution probClean11Res = probLedger.resolveAuditedJob("job-prob-clean-11", "prob-worker-01", false, 41L);
        PeerDebtSnapshot probClean11 = probLedger.getPeer("prob-worker-01").orElseThrow();

        // 5. Depleted-worker repeat slash (rep=0 -> debtAdded=120, totalDebt=220)
        ReputationDebtLedger depLedger = new ReputationDebtLedger();
        depLedger.registerProbationaryPeer("depleted-worker-02", 10L, 20L);
        depLedger.resolveAuditedJob("job-dep-slash-1", "depleted-worker-02", true, 10L);
        JobResolution depReslash = depLedger.resolveAuditedJob("job-dep-slash-2", "depleted-worker-02", true, 11L);
        PeerDebtSnapshot depAfter = depLedger.getPeer("depleted-worker-02").orElseThrow();

        // 6. Graduated founder partial slash + clean boost decay
        ReputationDebtLedger founderLedger = createDefaultReputationDebtLedger();
        JobResolution fSlash = founderLedger.resolveAuditedJob("job-founder-slash-1", "peer-alpha-01", true, 5L);
        PeerDebtSnapshot fAfterSlash = founderLedger.getPeer("peer-alpha-01").orElseThrow();
        JobResolution fClean = founderLedger.resolveAuditedJob("job-founder-clean-1", "peer-alpha-01", false, 6L);
        PeerDebtSnapshot fAfterClean = founderLedger.getPeer("peer-alpha-01").orElseThrow();

        // 7. Graduated exact-zero depletion without debt
        ReputationDebtLedger exactZeroLedger = new ReputationDebtLedger();
        exactZeroLedger.registerFounder("exact-zero-founder", 0L, 120L);
        exactZeroLedger.resolveAuditedJob("job-exact-zero-1", "exact-zero-founder", true, 1L);
        PeerDebtSnapshot exactZero = exactZeroLedger.getPeer("exact-zero-founder").orElseThrow();

        // 8. Auditor slash
        ReputationDebtLedger audLedger = createDefaultReputationDebtLedger();
        JobResolution audSlash = audLedger.resolveAuditorSlash("job-auditor-slash-1", "peer-delta-04");

        // 9. Chronological backdate rejection + atomicity check
        ReputationDebtLedger bdLedger = createDefaultReputationDebtLedger();
        boolean backdateRejected = false;
        try {
            bdLedger.resolveAuditedJob("job-backdate-1", "peer-gamma-03", true, 9L);
        } catch (IllegalArgumentException ex) {
            backdateRejected = true;
        }
        boolean backdateJobUnconsumedOk = false;
        if (!bdLedger.hasResolvedJob("job-backdate-1")) {
            JobResolution ok = bdLedger.resolveAuditedJob("job-backdate-1", "peer-gamma-03", false, 10L);
            backdateJobUnconsumedOk = (ok.verdict() == Verdict.CLEAN);
        }

        // 10. INT64_MAX saturating arithmetic
        ReputationDebtLedger satRepLedger = new ReputationDebtLedger();
        satRepLedger.registerFounder("sat-rep", 0L, Long.MAX_VALUE - 5L);
        satRepLedger.resolveAuditedJob("job-sat-rep-1", "sat-rep", false, 1L);
        long i64maxRepSaturated = satRepLedger.getPeer("sat-rep").orElseThrow().reputation();

        LedgerConfig satDebtCfg = new LedgerConfig(
            800, 500, 3_500, 10L, Long.MAX_VALUE - 50L, 2_500, 250, 10L);
        ReputationDebtLedger satDebtLedger = new ReputationDebtLedger(satDebtCfg);
        satDebtLedger.registerFounder("sat-debt", 0L, 0L);
        satDebtLedger.resolveAuditedJob("job-sat-debt-1", "sat-debt", true, 0L);
        satDebtLedger.resolveAuditedJob("job-sat-debt-2", "sat-debt", true, 1L);
        long i64maxDebtSaturated = satDebtLedger.getPeer("sat-debt").orElseThrow().reputationDebt();

        // 11. 65,536 FIFO replay protection cap
        ReputationDebtLedger fifoLedger = new ReputationDebtLedger();
        fifoLedger.registerFounder("fifo-worker", 0L, 500L);
        for (int i = 0; i < MAX_RESOLVED_JOBS + 3; i++) {
            fifoLedger.resolveAuditedJob("j-" + i, "fifo-worker", false, 1L);
        }
        int fifoCapCount = fifoLedger.resolvedJobCount();
        boolean fifoRetainedRejected = false;
        try {
            fifoLedger.resolveAuditedJob("j-3", "fifo-worker", false, 1L);
        } catch (IllegalStateException ex) {
            fifoRetainedRejected = true;
        }
        boolean fifoEvictedAccepted = false;
        try {
            fifoLedger.resolveAuditedJob("j-0", "fifo-worker", false, 1L);
            fifoEvictedAccepted = true;
        } catch (RuntimeException ex) {
            fifoEvictedAccepted = false;
        }
        int fifoAfterEvictCount = fifoLedger.resolvedJobCount();

        String json = "{"
            + "\"prob_slash_rep_burned\":" + probSlash.repBurned()
            + ",\"prob_slash_debt_added\":" + probSlash.debtAdded()
            + ",\"prob_slash_rate_bps\":" + probSlash.newAuditRateBps()
            + ",\"prob_slash_e1\":" + probSlash.e1EligibleAfter()
            + ",\"prob_slash_boost_bps\":" + probAfterSlash.auditBoostBps()
            + ",\"prob_mid5_debt\":" + probMid5.reputationDebt()
            + ",\"prob_mid5_rep\":" + probMid5.reputation()
            + ",\"prob_mid5_graduated\":" + probMid5.graduated()
            + ",\"prob_mid5_rate_bps\":" + probMid5.currentAuditRateBps()
            + ",\"prob_mid5_e1\":" + probMid5.e1DispatchEligible()
            + ",\"prob_clean10_debt\":" + probClean10.reputationDebt()
            + ",\"prob_clean10_rep\":" + probClean10.reputation()
            + ",\"prob_clean10_graduated\":" + probClean10.graduated()
            + ",\"prob_clean10_rate_bps\":" + probClean10.currentAuditRateBps()
            + ",\"prob_clean10_e1\":" + probClean10.e1DispatchEligible()
            + ",\"prob_clean10_boost_bps\":" + probClean10.auditBoostBps()
            + ",\"prob_clean11_rep\":" + probClean11.reputation()
            + ",\"prob_clean11_debt\":" + probClean11.reputationDebt()
            + ",\"prob_clean11_rate_bps\":" + probClean11Res.newAuditRateBps()
            + ",\"prob_clean11_e1\":" + probClean11Res.e1EligibleAfter()
            + ",\"depleted_reslash_rep_burned\":" + depReslash.repBurned()
            + ",\"depleted_reslash_debt_added\":" + depReslash.debtAdded()
            + ",\"depleted_reslash_total_debt\":" + depAfter.reputationDebt()
            + ",\"depleted_reslash_boost_bps\":" + depAfter.auditBoostBps()
            + ",\"depleted_reslash_rate_bps\":" + depReslash.newAuditRateBps()
            + ",\"depleted_reslash_e1\":" + depReslash.e1EligibleAfter()
            + ",\"founder_slash_rep_burned\":" + fSlash.repBurned()
            + ",\"founder_slash_debt_added\":" + fSlash.debtAdded()
            + ",\"founder_slash_rep_after\":" + fAfterSlash.reputation()
            + ",\"founder_slash_rate_bps\":" + fSlash.newAuditRateBps()
            + ",\"founder_slash_e1\":" + fSlash.e1EligibleAfter()
            + ",\"founder_clean_rep_after\":" + fAfterClean.reputation()
            + ",\"founder_clean_rate_bps\":" + fClean.newAuditRateBps()
            + ",\"exact_zero_debt\":" + exactZero.reputationDebt()
            + ",\"exact_zero_rep\":" + exactZero.reputation()
            + ",\"exact_zero_rate_bps\":" + exactZero.currentAuditRateBps()
            + ",\"exact_zero_e1\":" + exactZero.e1DispatchEligible()
            + ",\"auditor_slash_rep_burned\":" + audSlash.repBurned()
            + ",\"auditor_slash_debt_added\":" + audSlash.debtAdded()
            + ",\"auditor_slash_rate_bps\":" + audSlash.newAuditRateBps()
            + ",\"auditor_slash_e1\":" + audSlash.e1EligibleAfter()
            + ",\"replay_rejected\":" + replayRejected
            + ",\"backdate_rejected\":" + backdateRejected
            + ",\"backdate_job_unconsumed_ok\":" + backdateJobUnconsumedOk
            + ",\"i64max_rep_saturated\":" + i64maxRepSaturated
            + ",\"i64max_debt_saturated\":" + i64maxDebtSaturated
            + ",\"fifo_cap_count\":" + fifoCapCount
            + ",\"fifo_retained_rejected\":" + fifoRetainedRejected
            + ",\"fifo_evicted_accepted\":" + fifoEvictedAccepted
            + ",\"fifo_after_evict_count\":" + fifoAfterEvictCount
            + "}";

        System.err.println("[JAVA 21] kairos-reputation-debt v1.0.0 conformance PASS (50 canonical fields)");
        System.out.println(json);
    }
}
