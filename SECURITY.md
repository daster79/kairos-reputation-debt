# Security Policy

## Supported Versions

| Release Line | Status | Security Fixes |
| --- | --- | --- |
| `1.x` (`kairos-reputation-debt`) | Active | Supported |

## Threat Model & In-Scope Security Invariants

`kairos-reputation-debt` provides a deterministic in-memory reputation-debt state machine. Any bypass of the following invariants is treated as a high- or critical-severity security vulnerability:

1. **Non-Resettable Liability Conservation (`repBurned + debtAdded == S`)**: Any slashing path where a peer with reputation $R < S$ absorbs less than the full penalty $S$, resets to zero without accruing `reputationDebt`, or avoids compounding debt on repeat slashes at `reputation == 0`.
2. **E1 High-Trust Dispatch Gate (`e1DispatchEligible == (reputationDebt == 0)`)**: Any path allowing a peer with `reputationDebt > 0` to become eligible for E1 high-trust dispatch before retiring 100% of its debt.
3. **Mandatory 100% Audit Escalation & Zero-Reputation Trap Guard**: Any path reducing `currentAuditRateBps` below `10,000 bps` while `reputationDebt > 0` OR while `graduated == true && reputation == 0`.
4. **Debt-First Clean Retirement & Graduation Gate**: Any path crediting positive `reputation` before `reputationDebt == 0`, or graduating a probationary peer while `reputationDebt > 0` or `verifiedJobs < graduationVerifiedJobs`.
5. **Signed 64-Bit Saturating Arithmetic (`INT64_MAX`)**: Any signed integer overflow, wraparound into negative debt/reputation, or silent IEEE-754 double precision loss above `Number.MAX_SAFE_INTEGER`.
6. **Atomic Replay & Chronological Backdate Guards**: Any duplicate job ID within the active `65,536`-entry FIFO replay window being accepted, any `currentDay < peer.joinedDay` being accepted, or any rejected call partially mutating peer state or consuming the job ID in the replay window.
7. **Identifier Sanitization & Cross-Language Determinism**: Any acceptance of `|`, NUL (`\0`), whitespace-only IDs, or trimmed IDs exceeding `128` UTF-8 bytes, or any state-transition divergence across the 7 reference implementations (JavaScript/ESM, Java 21, ISO C11, C++20, Go, Rust, Python 3).

## Integration Boundaries (Out of Scope for In-Memory Primitives)

Applications embedding `kairos-reputation-debt` are responsible for:
- Crash-safe persistence, write-ahead logging, and replicated consensus ordering across nodes.
- Sybil admission control (e.g., staked invitation bonds or identity cost) preventing trivial account abandonment and fresh keypair creation.
- Authenticated transport, cryptographic verification of audit verdicts, and replay protection across process restarts or beyond the `65,536`-job rolling window.

## Reporting a Vulnerability

Please **do not** open a public GitHub issue for suspected security vulnerabilities.

1. Prepare a minimal reproduction (input sequence, failing test case, or cross-language JSON diff) along with expected vs. actual behavior.
2. Report privately via the repository's GitHub Security Advisories channel.
3. Maintainers aim to acknowledge reports within **72 hours**, confirm severity within **7 days**, and release a coordinated fix with regression vectors across all 7 languages.
