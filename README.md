# kairos-reputation-debt

[![CI](https://github.com/daster79/kairos-reputation-debt/actions/workflows/ci.yml/badge.svg)](https://github.com/daster79/kairos-reputation-debt/actions/workflows/ci.yml)
[![npm](https://img.shields.io/npm/v/kairos-reputation-debt)](https://www.npmjs.com/package/kairos-reputation-debt)
[![Release v1.0.0](https://img.shields.io/badge/release-v1.0.0-blue)](https://github.com/daster79/kairos-reputation-debt/releases/tag/v1.0.0)
[![Go Reference](https://pkg.go.dev/badge/github.com/daster79/kairos-reputation-debt/go.svg)](https://pkg.go.dev/github.com/daster79/kairos-reputation-debt/go)
[![License: MIT](https://img.shields.io/badge/License-MIT-green.svg)](./LICENSE)

**Persistent Non-Resettable Reputation Debt Ledger (`v1.0.0`)** — zero-dependency MIT open-source reference implementation, formal whitepaper, and 7-language bit-for-bit conformance suite.

- **npm package (Node.js / TypeScript ESM + `.d.ts`):** https://www.npmjs.com/package/kairos-reputation-debt (`npm install kairos-reputation-debt`)
- **GitHub release & `SHA256SUMS.txt`:** https://github.com/daster79/kairos-reputation-debt/releases/tag/v1.0.0
- **Go module (`go/v1.0.0`):** `go get github.com/daster79/kairos-reputation-debt/go@v1.0.0`
- **Formal whitepaper & proofs:** [`WHITEPAPER.md`](./WHITEPAPER.md) | **Tests & findings:** [`TESTS_AND_FINDINGS.md`](./TESTS_AND_FINDINGS.md)

Eliminates the `R_min = 0` zero-floor reset vulnerability in distributed reputation systems:
- **Exact Liability Conservation**: Slashes exceeding current reputation spill atomically into persistent `reputationDebt` (`repBurned = min(rep, slash)`, `debtAdded = max(0, slash - rep)`), so `repBurned + debtAdded == slash` even when `rep == 0`.
- **E1 High-Trust Dispatch Gate**: `isE1DispatchEligible` requires `reputationDebt == 0` — indebted peers are strictly barred from high-trust dispatch.
- **100% Mandatory Audit Escalation & Zero-Reputation Trap Guard**: `computeAuditRateBps` locks at `10,000 bps` (100%) whenever `reputationDebt > 0` **or** `(graduated && reputation == 0)`.
- **Debt-First Clean Retirement**: Clean jobs retire `reputationDebt` first (`pay = min(gain, debt)`, `debt' = debt - pay`, `rep' = satAdd(rep, gain - pay)`) and block probation graduation until `verifiedJobs >= 10 && debt == 0`.
- **Hardened Determinism**: Signed 64-bit saturating arithmetic (`INT64_MAX = 9,223,372,036,854,775,807`), atomic chronological backdate rejection (`currentDay >= joinedDay`), `|` / NUL / `128`-byte UTF-8 ID sanitization, and a bounded `65,536`-entry FIFO replay protection window.
- **Zero External Dependencies** across all 7 languages: **JavaScript/ESM (+ TypeScript declarations)**, **Java 21**, **ISO C11**, **C++20**, **Go**, **Rust**, and **Python 3**.

---

## Quick Start (Node.js / TypeScript)

```bash
npm install kairos-reputation-debt
```

```ts
import {
  ReputationDebtLedger,
  createDefaultReputationDebtLedger,
  computeAuditRateBps,
  isE1DispatchEligible,
  BPS_DENOMINATOR,
  MAX_RESOLVED_JOBS,
  MAX_ID_UTF8_BYTES,
} from "kairos-reputation-debt";

const ledger = new ReputationDebtLedger();
ledger.registerProbationaryPeer("worker-01", 20, 20); // rate = 3,500 bps, E1 = true

// 1. Slash beyond reputation (rep=20, slash=120 -> repBurned=20, debtAdded=100)
const slash = ledger.resolveAuditedJob("job-slash-1", "worker-01", true, 30);
// slash = { repBurned: 20, debtAdded: 100, newAuditRateBps: 10000, e1EligibleAfter: false, ... }

// 2. 10 clean jobs retire 100 debt (10 * 10) and graduate the peer at (debt=0, rep=0).
//    Zero-Reputation Trap Guard keeps audit rate at 10,000 bps while (graduated && rep == 0)!
for (let i = 1; i <= 10; i++) {
  ledger.resolveAuditedJob(`job-clean-${i}`, "worker-01", false, 30 + i);
}
const p10 = ledger.getPeer("worker-01")!;
// p10: { reputationDebt: 0, reputation: 0, graduated: true, currentAuditRateBps: 10000, e1DispatchEligible: true }
console.log(computeAuditRateBps(p10), isE1DispatchEligible(p10)); // 10000, true

// 3. 11th clean job establishes positive reputation (rep=10) -> normal graduated rate (800 bps)
const c11 = ledger.resolveAuditedJob("job-clean-11", "worker-01", false, 41);
// c11: { repGained: 10, newAuditRateBps: 800, e1EligibleAfter: true, ... }
```

For full 64-bit integer values above `Number.MAX_SAFE_INTEGER` up to `INT64_MAX` (`9223372036854775807n`), use the exact `BigInt` methods: `registerPeerBigInt`, `resolveAuditedJobBigInt`, `resolveAuditorSlashBigInt`, `getPeerBigInt`, and `summaryBigInt`.

---

## Core State Transition Summary (Default Policy)

| Transition | Formula | Notes |
| --- | --- | --- |
| **Slash (`diverged=true` or auditor slash)** | `repBurned = min(rep, 120)`<br>`debtAdded = max(0, 120 - rep)`<br>`rep' = rep - repBurned`<br>`debt' = satAdd64(debt, debtAdded)`<br>`boost' = min(10000, boost + 2500)` | `repBurned + debtAdded == 120` always; depleted `rep == 0` compounds full `120` debt |
| **Clean (`diverged=false`)** | `pay = min(10, debt)`<br>`debt' = debt - pay`<br>`rep' = satAdd64(rep, 10 - pay)`<br>`boost' = max(0, boost - 250)`<br>`graduated' = graduated \|\| (verifiedJobs' >= 10 && debt' == 0)` | Debt retired strictly before positive reputation accrues |
| **Audit Rate (`bps`)** | `10,000` if `debt > 0 \|\| (graduated && rep == 0)`<br>else `min(10000, (graduated ? max(800, 500) : 3500) + boost)` | Zero-Reputation Trap Guard holds `10,000 bps` until `rep > 0` |
| **E1 Dispatch** | `debt == 0` | Immediate ban whenever `debt > 0` |
| **Replay & Chronology** | Reject duplicate `jobId` in `65,536`-entry FIFO window; reject `day < joinedDay` | Atomic pre-checks — zero mutation on error |

---

## Repository Structure (7 Zero-Dependency Languages)

| Path | Language / Role | Toolchain Check |
| --- | --- | --- |
| [`src/index.mjs`](src/index.mjs), [`src/index.d.ts`](src/index.d.ts) | Root npm ESM package + TypeScript declarations | `node --test test/*.test.mjs` + `npm pack --dry-run` |
| [`java21/src/main/java/org/kairos/debt/KairosReputationDebt.java`](java21/src/main/java/org/kairos/debt/KairosReputationDebt.java) | Java 21 (zero external JARs) | `javac --release 21 -Xlint:all -Werror` |
| [`c11/kairos_reputation_debt.c`](c11/kairos_reputation_debt.c) | ISO C11 (Knuth Alg. R FIFO hash table, clean `free`) | `cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined` |
| [`cpp20/kairos_reputation_debt.cpp`](cpp20/kairos_reputation_debt.cpp) | C++20 (STL RAII) | `c++ -std=c++20 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined` |
| [`go/debt.go`](go/debt.go), [`go/debt_test.go`](go/debt_test.go), [`go/cmd/emit/main.go`](go/cmd/emit/main.go) | Go (`go 1.22`) | `go vet ./...` + `go test -race -count=1 ./...` |
| [`rust/kairos_reputation_debt.rs`](rust/kairos_reputation_debt.rs) | Rust (0 crates) | `rustc --test -D warnings` + `rustc -O -D warnings` |
| [`python/kairos_reputation_debt.py`](python/kairos_reputation_debt.py), [`python/test_kairos_reputation_debt.py`](python/test_kairos_reputation_debt.py) | Python 3 (stdlib only) | `python3 -m unittest discover -s python -v` |
| [`vectors/reputation_debt_vectors.json`](vectors/reputation_debt_vectors.json) | 50-field canonical conformance vectors | Verified byte-for-byte across all 7 languages |
| [`WHITEPAPER.md`](WHITEPAPER.md) | Formal specification & economic proofs | Conservation, Debt-First Retirement, Trap Guard |
| [`TESTS_AND_FINDINGS.md`](TESTS_AND_FINDINGS.md) | Verification report & adversarial edge-case findings | 7/7 parity + sanitizer + race evidence |

---

## Verification (All 7 Languages + 0-Byte Diff Parity)

Run the complete local verification suite (MIT clean-room hygiene + all 7 toolchains + `diff -u` byte-for-byte parity + 50/50 vector validation + `npm pack --dry-run`):

```bash
bash scripts/verify_all.sh
# or:
make verify
```

Expected canonical conformance digest across all 7 languages:
- **Canonical JSON**: `1,384` bytes (`50/50` exact fields matching `vectors/reputation_debt_vectors.json`)
- **SHA-256**: `f1899ead37b033dc389b94182289e6adb50148c271f5580d21d01897a8f08f83`
- **Cross-language `diff -u`**: `0` bytes across all 6 pairs (`js == java21 == c11 == cpp20 == go == rust == python`)

---

## Documentation, Security & Citation

- **Formal Specification**: [`WHITEPAPER.md`](WHITEPAPER.md)
- **Verification & Findings**: [`TESTS_AND_FINDINGS.md`](TESTS_AND_FINDINGS.md)
- **Security Policy**: [`SECURITY.md`](SECURITY.md)
- **Citation Metadata**: [`CITATION.cff`](CITATION.cff)
- **License**: [MIT License](LICENSE)
