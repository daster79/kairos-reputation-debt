# Persistent Non-Resettable Reputation Debt Ledger (`kairos-reputation-debt` v1.0.0)

**Eliminating Zero-Floor Reputation Resets via Debt-First Retirement, Mandatory 100% Audit Escalation, Zero-Reputation Trap Guards, and 7-Language Deterministic Conformance**

- **Version**: `1.0.0`
- **Date**: 2026-12-22
- **License**: MIT (`SPDX-License-Identifier: MIT`)
- **Reference Implementations**: JavaScript (ESM + TypeScript declarations), Java 21, ISO C11, C++20, Go, Rust, Python 3 (zero external runtime dependencies)
- **Canonical Conformance Digest (SHA-256)**: `f1899ead37b033dc389b94182289e6adb50148c271f5580d21d01897a8f08f83` (`1,384` bytes, 50/50 exact fields across 7/7 languages)

---

## Abstract

Conventional distributed reputation systems clamp slashed balances at a non-negative floor $R_{\min} = 0$, updating reputation as $R' = \max(0, R - S)$. While syntactically simple, zero-floor clamping creates an asymmetric economic vulnerability: any worker whose reputation $R$ is smaller than the slash penalty $S$—especially probationary workers or already-depleted defectors at $R = 0$—absorbs only $\min(R, S)$ of the intended punishment and suffers zero marginal reputation loss on repeated defections. Whenever the audit sampling rate $p_{\text{audit}} < 1$, a depleted worker enjoys strictly positive expected value (+EV) from repeated fraud.

This whitepaper specifies **`kairos-reputation-debt` v1.0.0**, a standalone, zero-dependency, deterministic reputation-debt ledger that eliminates $R_{\min} = 0$ resets completely. Any slash magnitude exceeding available reputation spills atomically into a persistent, non-resettable liability account `reputationDebt`, satisfying exact liability conservation ($\text{repBurned} + \text{debtAdded} = S$). Peers carrying `reputationDebt > 0` are barred from E1 high-trust dispatch (`e1DispatchEligible == (debt == 0)`), escalated to `10,000 bps` (100% mandatory auditing), and required to retire debt first on verified clean jobs before accruing a single unit of positive reputation or graduating from probation. A dedicated **Zero-Reputation Trap Guard** maintains `10,000 bps` auditing whenever a graduated peer holds `reputation == 0`—closing the subtle boundary transition where debt hits zero simultaneously with graduation. The ledger enforces signed 64-bit saturating arithmetic (`INT64_MAX = 9,223,372,036,854,775,807`), atomic chronological backdate rejection (`currentDay >= joinedDay`), strict identifier sanitization, and a bounded `65,536`-entry FIFO replay protection window. All invariants are verified bit-for-bit identically across seven independent zero-dependency implementations.

---

## 1. Motivation: Why `R_min = 0` Creates Positive-EV Repeat Defection

Consider a decentralized compute or verification network in which a worker earns instantaneous defection surplus $V_{\text{cheat}} > 0$ by skipping work or returning fabricated output, is audited with probability $p_{\text{audit}} \in (0, 1]$, and faces a nominal reputation slash $S > 0$ when divergence is detected. Let $\alpha > 0$ denote the worker's marginal valuation per unit of reputation (discounted future job flow).

Under a classical zero-floor ledger ($R' = \max(0, R - S)$), the effective reputation destroyed on a detected slash is bounded above by the worker's current balance:

$$\Delta R_{\text{eff}}(R) = R - \max(0, R - S) = \min(R, S)$$

The worker's single-job expected payoff from defection is therefore:

$$\mathbb{E}[\pi_{\text{zero-floor}}(R)] = (1 - p_{\text{audit}}) \cdot V_{\text{cheat}} - p_{\text{audit}} \cdot \alpha \min(R, S)$$

This creates two acute failure modes:

1. **Probationary Under-Deterrence**: A newly admitted probationary peer starting at $R_0 = 20$ with nominal slash $S = 120$ loses only $20$ reputation units—an **83.33% discount** on the protocol's intended penalty—even when caught on its first defection.
2. **Depleted-Worker Free-Option (+EV Loop)**: Once $R = 0$, $\min(R, S) = 0$ identically. For any audit rate $p_{\text{audit}} < 1$:
   $$\mathbb{E}[\pi_{\text{zero-floor}}(0)] = (1 - p_{\text{audit}}) \cdot V_{\text{cheat}} > 0$$
   Every subsequent defection is a strictly positive-EV free option with zero additional reputation cost. Worse, on any clean job the worker immediately jumps from $R = 0$ back into positive reputation ($R = G$), erasing the historical deficit.

Replacing the zero floor with a persistent, debt-first liability ledger closes both failure modes simultaneously:
- **Full Liability Capture**: Slashes beyond $R$ spill into `reputationDebt` so the marginal penalty remains $S$ even when $R = 0$.
- **Zero Evasion Window ($p_{\text{audit}} = 1$)**: While $D > 0$ (or while a graduated worker holds $R = 0$), audit probability locks at `10,000 bps` ($p_{\text{audit}} = 1.0$), driving $(1 - p_{\text{audit}}) V_{\text{cheat}} = 0$ and making defection strictly negative-EV:
  $$\mathbb{E}[\pi_{\text{debt}}(0, D)] = 0 - 1 \cdot \alpha S = -\alpha S < 0$$
- **High-Trust Isolation**: E1 high-trust dispatch is strictly gated on $D = 0$, preventing indebted peers from entering sensitive or low-redundancy execution lanes until full rehabilitation.

---

## 2. Formal State Machine Specification

### 2.1 Constants and Default Policy

| Constant | Default Value | Description |
| --- | --- | --- |
| `BPS_DENOMINATOR` | `10,000` | `100.00%` expressed in basis points |
| `MAX_RESOLVED_JOBS` | `65,536` | Bounded FIFO replay-protection window capacity |
| `MAX_ID_UTF8_BYTES` | `128` | Maximum trimmed identifier length in UTF-8 bytes |
| `MAX_PEERS` | `65,536` | Bounded in-memory peer table capacity |
| `INT64_MAX` | `9,223,372,036,854,775,807` | Exact signed 64-bit saturating arithmetic ceiling ($2^{63} - 1$) |
| `baseRateBps` | `800` | Graduated normal audit rate (`8.00%`) |
| `minFloorBps` | `500` | Minimum graduated audit floor (`5.00%`) |
| `probationRateBps` | `3,500` | Un-graduated probationary audit rate (`35.00%`) |
| `cleanRepGain` ($G$) | `10` | Credit earned per verified clean audited job |
| `divergenceRepSlash` ($S$) | `120` | Reputation slash magnitude per detected divergence |
| `slashAuditBoostBps` | `2,500` | Audit boost added per slash (`+25.00%`) |
| `cleanBoostDecayBps` | `250` | Audit boost decayed per clean job (`-2.50%`) |
| `graduationVerifiedJobs` ($V_{\text{grad}}$) | `10` | Minimum verified clean jobs required to graduate |
| `DEFAULT_PROBATION_INITIAL_REP` | `20` | Default initial reputation for probationary peers |

Configuration validation requires:
- Every basis-point parameter (`baseRateBps`, `minFloorBps`, `probationRateBps`, `slashAuditBoostBps`, `cleanBoostDecayBps`) $\in [1, 10\,000]$.
- Every 64-bit magnitude parameter (`cleanRepGain`, `divergenceRepSlash`, `graduationVerifiedJobs`) $\in [1, 2^{63}-1]$.

### 2.2 Peer State Space

Each registered peer $u$ maintains a deterministic state tuple:

$$\sigma_u = \big(j_0,\; R,\; D,\; g,\; c,\; v,\; k,\; b\big)$$

where:
- $j_0 \in [0, \text{INT64\_MAX}]$: immutable `joinedDay` timestamp (monotone epoch day of registration).
- $R \in [0, \text{INT64\_MAX}]$: non-negative `reputation`.
- $D \in [0, \text{INT64\_MAX}]$: persistent non-resettable `reputationDebt`.
- $g \in \{\text{false}, \text{true}\}$: `graduated` status (`true` for founders, `false` for probationary peers until graduation).
- $c \in [0, \text{INT64\_MAX}]$: `consecutiveCleanAudits` streak counter.
- $v \in [0, \text{INT64\_MAX}]$: cumulative `verifiedJobs` count.
- $k \in [0, \text{INT64\_MAX}]$: cumulative `slashCount`.
- $b \in [0, 10\,000]$: decaying `auditBoostBps`.

Derived security outputs recomputed after every transition:
- `e1DispatchEligible`: $e_1(\sigma_u) \equiv (D = 0)$.
- `currentAuditRateBps`: $r_{\text{audit}}(\sigma_u)$ as defined in Section 4.2.

### 2.3 Identifier Sanitization Grammar

Every peer identifier and job identifier is canonicalized by `requireCleanId(raw)`:
1. Reject if `raw` contains the pipe delimiter `|` (`0x7C`) or NUL byte `\0` (`0x00`) anywhere in the untrimmed input (preventing field-boundary injection in downstream signed messages or hash preimages).
2. Trim leading and trailing ASCII whitespace bytes strictly from the set `{' ', '\t', '\n', '\r', '\f', '\v'}` (`0x20, 0x09, 0x0A, 0x0D, 0x0C, 0x0B`). Using ASCII-only whitespace ensures identical trimming across C11, C++20, Go, Rust, Java 21, Python 3, and JavaScript without Unicode-version drift.
3. Reject if the trimmed string is empty (`len == 0`) or its UTF-8 byte length exceeds `MAX_ID_UTF8_BYTES = 128`.

---

## 3. Non-Resettable Liability Conservation Theorem

### 3.1 Slash Transition Rule

On a worker divergence slash (`resolveAuditedJob(..., diverged = true, currentDay)`) or auditor misbehavior slash (`resolveAuditorSlash(jobId, auditorId)`), the ledger executes:

$$\begin{aligned}
k' &= \operatorname{satAdd}_{64}(k, 1) \\
c' &= 0 \\
r_{\text{burn}} &= \min(R,\; S) \\
d_{\text{add}} &= \max(0,\; S - R) = S - r_{\text{burn}} \\
R' &= R - r_{\text{burn}} \\
D' &= \operatorname{satAdd}_{64}(D,\; d_{\text{add}}) \\
b' &= \min(10\,000,\; b + \Delta b_{\text{slash}})
\end{aligned}$$

### 3.2 Theorem 1 (Exact Liability Conservation & Depleted Compounding)

**Theorem 1.** *For every peer state $\sigma = (j_0, R, D, g, c, v, k, b)$ with $R \ge 0$, $D \ge 0$, and every slash magnitude $S \in [1, \text{INT64\_MAX}]$:*
1. *(Conservation)* $r_{\text{burn}} + d_{\text{add}} = S$ identically, with $0 \le r_{\text{burn}} \le R$ and $d_{\text{add}} \ge 0$.
2. *(Non-Negativity)* $R' \ge 0$ and $D' \ge D \ge 0$, with $R' \cdot D' = 0$ whenever $R \cdot D = 0$ before the slash.
3. *(Depleted Compounding)* If $R = 0$ prior to $m$ consecutive slashes without intervening clean jobs, then for every slash $i \in \{1, \dots, m\}$, $r_{\text{burn}, i} = 0$, $d_{\text{add}, i} = S$, and $D_m = \min(\text{INT64\_MAX}, D_0 + m \cdot S)$.

*Proof.*
- Case $R \ge S$: $r_{\text{burn}} = S$, $d_{\text{add}} = 0$, so $r_{\text{burn}} + d_{\text{add}} = S$, $R' = R - S \ge 0$, and $D' = D$. If $R \cdot D = 0$ and $R \ge S > 0$, then $D = 0$, so $R' \cdot D' = 0$.
- Case $R < S$: $r_{\text{burn}} = R$, $d_{\text{add}} = S - R > 0$, so $r_{\text{burn}} + d_{\text{add}} = R + (S - R) = S$, $R' = 0$, and $D' = \operatorname{satAdd}_{64}(D, S - R) \ge D$. Because $R' = 0$, $R' \cdot D' = 0$ unconditionally.
- When $R = 0$, each slash enters the second case with $r_{\text{burn}} = 0$ and $d_{\text{add}} = S$, yielding $D_i = \operatorname{satAdd}_{64}(D_{i-1}, S)$. By induction on $m$, $D_m = \min(\text{INT64\_MAX}, D_0 + m \cdot S)$. $\square$

### 3.3 Concrete Slash Traces (Default Policy: $S = 120, \Delta b_{\text{slash}} = 2500$)

| Scenario | Before $(R, D, g, b)$ | $r_{\text{burn}}$ | $d_{\text{add}}$ | After $(R', D', b')$ | Rate (`bps`) | E1 Eligible |
| --- | --- | ---: | ---: | --- | ---: | :---: |
| Probationary worker slash | $(20, 0, \bot, 0)$ | `20` | `100` | $(0, 100, 2500)$ | `10,000` | `false` |
| Depleted worker repeat slash | $(0, 100, \bot, 2500)$ | `0` | `120` | $(0, 220, 5000)$ | `10,000` | `false` |
| Graduated founder partial slash | $(500, 0, \top, 0)$ | `120` | `0` | $(380, 0, 2500)$ | `3,300` | `true` |
| Graduated exact-zero slash | $(120, 0, \top, 0)$ | `120` | `0` | $(0, 0, 2500)$ | `10,000` | `true` |
| Probationary auditor slash | $(20, 0, \bot, 0)$ | `20` | `100` | $(0, 100, 2500)$ | `10,000` | `false` |

---

## 4. Debt-First Clean Retirement & Zero-Reputation Trap Guard

### 4.1 Clean Job Transition Rule

On a verified clean audited job (`resolveAuditedJob(..., diverged = false, currentDay)`):

$$\begin{aligned}
v' &= \operatorname{satAdd}_{64}(v, 1) \\
c' &= \operatorname{satAdd}_{64}(c, 1) \\
p &= \min(G,\; D) \\
D' &= D - p \\
g_{\text{rep}} &= G - p \\
R' &= \operatorname{satAdd}_{64}(R,\; g_{\text{rep}}) \\
b' &= \max(0,\; b - \Delta b_{\text{decay}}) \\
g' &= g \;\lor\; \big(v' \ge V_{\text{grad}} \;\land\; D' = 0\big)
\end{aligned}$$

### 4.2 Theorem 2 (Debt-First Mutual Exclusion & Rehabilitation Horizon)

**Theorem 2.** *Starting from any valid initial state with $R \cdot D = 0$, the invariant $R \cdot D = 0$ is preserved across all clean and slash transitions. Furthermore, a peer carrying debt $D > 0$ must complete at least $\lceil D / G \rceil$ clean jobs to reach $D = 0$, and at least $\lfloor D / G \rfloor + 1$ clean jobs to acquire strictly positive reputation $R > 0$.*

*Proof.* On a clean job, if $D \ge G$, then $p = G$, so $g_{\text{rep}} = 0$ and $R' = R = 0$ (since $D > 0$ implies $R = 0$ by inductive hypothesis), preserving $R' \cdot D' = 0$. If $0 < D < G$, then $p = D$, so $D' = 0$ and $R' = \operatorname{satAdd}_{64}(0, G - D) > 0$, preserving $R' \cdot D' = 0$. If $D = 0$, then $p = 0$ and $D' = 0$, preserving $R' \cdot D' = 0$. On slashes, Theorem 1 preserves $R' \cdot D' = 0$. When $D$ is a positive multiple of $G$ (e.g., $D = 100, G = 10$), exactly $D/G = 10$ clean jobs reduce $(R, D)$ to $(0, 0)$, and the $(D/G + 1)$-th clean job (job #11) is the first job that produces $R > 0$. $\square$

### 4.3 Theorem 3 (Zero-Reputation Trap Guard)

Audit sampling rate in basis points is defined purely as a function of peer state and rate policy:

$$r_{\text{audit}}(\sigma) = \begin{cases}
10\,000 & \text{if } D > 0 \;\lor\; (g = \top \land R = 0) \\
\min\big(10\,000,\; \max(r_{\text{base}}, r_{\text{floor}}) + b\big) & \text{if } g = \top \land D = 0 \land R > 0 \\
\min\big(10\,000,\; r_{\text{prob}} + b\big) & \text{if } g = \bot \land D = 0
\end{cases}$$

**Why `(graduated && R == 0) -> 10,000 bps` is security-critical:**
Consider the canonical probationary slash trajectory ($R_0 = 20, S = 120, G = 10, V_{\text{grad}} = 10, \Delta b_{\text{slash}} = 2500, \Delta b_{\text{decay}} = 250$):

| Step | Event | $v$ | $R$ | $D$ | $b$ (`bps`) | Graduated | Audit Rate (`bps`) | E1 Eligible |
| ---: | --- | ---: | ---: | ---: | ---: | :---: | ---: | :---: |
| 0 | Register probationary | 0 | 20 | 0 | 0 | `false` | `3,500` | `true` |
| 1 | Slash #1 ($S=120$) | 0 | 0 | 100 | 2,500 | `false` | `10,000` | `false` |
| 2..6 | Clean jobs #1..#5 | 5 | 0 | 50 | 1,250 | `false` | `10,000` | `false` |
| 7..10 | Clean jobs #6..#9 | 9 | 0 | 10 | 250 | `false` | `10,000` | `false` |
| 11 | **Clean job #10** | **10** | **0** | **0** | **0** | **`true`** | **`10,000` (Trap Guard)** | **`true`** |
| 12 | **Clean job #11** | **11** | **10** | **0** | **0** | **`true`** | **`800` (Normal)** | **`true`** |

At Step 11 (Clean job #10), three events coincide simultaneously: debt reaches $0$, boost decays to $0$, and $v = 10 \ge V_{\text{grad}}$ triggers graduation ($g = \top$). However, the worker still has **$R = 0$ reputation at stake**. Without the Zero-Reputation Trap Guard, the audit rate would drop instantaneously from `10,000 bps` (100%) to `800 bps` (8%), offering a graduated worker with zero positive balance a 92% un-audited window. The same condition also guards a graduated founder slashed from $R = 120$ to exact zero ($R = 0, D = 0$). Only after Step 12 (Clean job #11) establishes strictly positive reputation ($R = 10 > 0$) does the audit rate relax to `800 bps`.

---

## 5. Arithmetic Saturation, Atomicity, Chronology, and Bounded FIFO Replay

### 5.1 Signed 64-Bit Saturating Arithmetic

All monotonic counters and balances ($R, D, v, c, k$) live in $[0, 2^{63}-1]$ (`INT64_MAX = 9,223,372,036,854,775,807`). Addition uses overflow-free saturation:

$$\operatorname{satAdd}_{64}(a, b) = \begin{cases}
\text{INT64\_MAX} & \text{if } b > 0 \land a > \text{INT64\_MAX} - b \\
a + b & \text{otherwise}
\end{cases}$$

This eliminates signed integer overflow undefined behavior in C11/C++20 (verified under `-fsanitize=undefined`), wraparound into negative debt in Java/Go/Rust, and unbounded memory growth in Python. In JavaScript/TypeScript, where IEEE-754 `number` loses integer precision above `Number.MAX_SAFE_INTEGER` ($2^{53}-1$), the reference implementation stores all 64-bit quantities internally as exact `BigInt` values clamped to `[0n, INT64_MAX]`, exposes standard `number` APIs that fail closed (`RangeError`) rather than silently truncating, and provides `*BigInt` APIs (`registerPeerBigInt`, `resolveAuditedJobBigInt`, `getPeerBigInt`, `summaryBigInt`) for exact full-range `int64` interoperability.

### 5.2 Atomic Pre-Check Ordering & Chronological Backdate Guard

Every `resolveAuditedJob(jobId, workerId, diverged, currentDay)` call validates **all preconditions before mutating any state**:
1. Sanitize `jobId` and `workerId` (`requireCleanId`).
2. Validate `currentDay >= 0` (and `<= INT64_MAX`).
3. Reject if `jobId` is present in the active `resolvedJobs` replay window.
4. Resolve `workerId` in `peers`; reject if unknown.
5. Enforce chronological monotonicity: reject if `currentDay < peer.joinedDay`.

Because all five checks precede `_recordResolvedJob`, a rejected replay or backdated request neither mutates peer counters nor consumes `jobId` in the replay table. A valid retry of the same `jobId` with `currentDay >= peer.joinedDay` succeeds cleanly.

### 5.3 Bounded `65,536`-Entry FIFO Replay Protection Window

Unbounded replay maps allow memory exhaustion DoS over long-running ledgers. `kairos-reputation-debt` bounds the replay set at exactly `MAX_RESOLVED_JOBS = 65,536` entries with deterministic FIFO eviction:

- If `|resolvedJobs| == 65,536`, evict the oldest inserted `jobId` prior to inserting the new `jobId`.
- All 7 implementations achieve $O(1)$ amortized lookup, insertion, and FIFO eviction:
  - **JavaScript**: insertion-ordered `Map` (`keys().next().value`).
  - **Java 21**: `LinkedHashMap` (`keySet().iterator().next()`).
  - **Python 3**: `collections.OrderedDict.popitem(last=False)`.
  - **Go**: `65,536`-slot circular slice ring buffer + `map[string]Verdict`.
  - **Rust**: `VecDeque<String>` + `HashMap<String, Verdict>`.
  - **C++20**: `std::deque<std::string>` + `std::unordered_map<std::string, Verdict>`.
  - **ISO C11**: heap-allocated `65,536`-slot ring buffer + `131,072`-slot (`2^17`, load factor $\le 50\%$) FNV-1a open-addressing hash table using **Knuth Algorithm R backward-shift deletion**—zero tombstones, zero performance decay across arbitrary eviction churn, and complete heap cleanup on `krd_ledger_destroy` for LeakSanitizer compliance.

---

## 6. 7-Language Bit-for-Bit Conformance Proof

All seven standalone implementations execute the identical 11-scenario conformance suite covering 50 canonical fields (serialized in `vectors/reputation_debt_vectors.json`):
1. Probationary `rep=20` slash (`repBurned=20, debtAdded=100, rate=10000, e1=false, boost=2500`)
2. Mid-recovery after 5 clean jobs (`debt=50, rep=0, graduated=false, rate=10000, e1=false`)
3. 10th clean job Zero-Reputation Trap Guard (`debt=0, rep=0, graduated=true, rate=10000, e1=true, boost=0`)
4. 11th clean job normal rate recovery (`rep=10, debt=0, rate=800, e1=true`)
5. Depleted-worker repeat slash at `rep=0` (`repBurned=0, debtAdded=120, totalDebt=220, boost=5000, rate=10000, e1=false`)
6. Graduated founder partial slash + clean boost decay (`rep=380, rate=3300` -> `rep=390, rate=3050`)
7. Graduated exact-zero depletion without debt (`debt=0, rep=0, rate=10000, e1=true`)
8. Auditor slash without `currentDay` (`repBurned=20, debtAdded=100, rate=10000, e1=false`)
9. Atomic replay rejection (`replay_rejected=true`)
10. Atomic chronological backdate rejection + non-consumption (`backdate_rejected=true, backdate_job_unconsumed_ok=true`)
11. `INT64_MAX` (`9223372036854775807`) saturation for both `reputation` and `reputationDebt`
12. `65,536`-entry FIFO replay cap (`fifo_cap_count=65536`, `j-3` rejected, `j-0` re-accepted, `fifo_after_evict_count=65536`)

Every language produces the **exact same 1,384-byte canonical JSON** (`diff -u` = `0` bytes across all 6 cross-language pairs):

```
SHA-256: f1899ead37b033dc389b94182289e6adb50148c271f5580d21d01897a8f08f83
Length:  1384 bytes
Fields:  50 / 50 exact type-and-value match
```

---

## 7. Security Boundaries & Composability

`kairos-reputation-debt` is deliberately factored as a pure, zero-dependency economic ledger kernel so it composes cleanly with higher-level protocol layers:
- **Sybil Admission & Whitewashing Resistance**: Persistent debt makes staying on a slashed identity strictly worse than honest operation, but does not by itself prevent an adversary from abandoning a deeply indebted keypair if new identities are free. Production deployments pair `kairos-reputation-debt` with staked invitation bonds, proof-of-personhood, or hardware attestation so identity abandonment destroys inviter stake.
- **Persistence & Consensus**: Embedding systems are responsible for durable WAL/snapshot persistence and deterministic transaction ordering across replicas.
- **Unpredictable Audit Sampling**: Downstream schedulers feeding `currentAuditRateBps` into audit selection must derive randomness from unbiasable post-assignment epoch entropy.
