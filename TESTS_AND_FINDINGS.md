# Tests and Verification Findings (`kairos-reputation-debt` v1.0.0)

This report documents the automated verification suite, 7-language bit-for-bit conformance results, and security engineering findings for **`kairos-reputation-debt` v1.0.0**.

---

## 1. 7-Language Verification Matrix

Executed end-to-end via `bash scripts/verify_all.sh` (all temporary build artifacts isolated inside `mktemp -d` and removed on exit; `PYTHONDONTWRITEBYTECODE=1` prevents bytecode writes inside the repository):

| # | Language / Artifact | Compiler / Runtime Flags | Tests & Checks | Parity (`diff -u` vs JS) | Status |
| ---: | --- | --- | --- | ---: | :---: |
| 0 | Clean-Room & MIT Hygiene | `grep -rnE` forbidden license / path / secret scan | 0 forbidden patterns across entire tree | N/A | **PASS** |
| 1 | JavaScript / ESM + `.d.ts` | Node 22+, `node --test`, `npm pack --dry-run` | 10/10 unit tests + 50-field emitter + tarball audit | baseline | **PASS** |
| 2 | Java 21 | `javac --release 21 -Xlint:all -Werror` | Embedded unit assertions + 50-field emitter (0 warnings) | `0` bytes | **PASS** |
| 3 | ISO C11 | `cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined` | Embedded unit assertions + 50-field emitter (ASan/UBSan/LSan clean) | `0` bytes | **PASS** |
| 4 | C++20 | `c++ -std=c++20 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined` | Embedded unit assertions + 50-field emitter (ASan/UBSan/LSan clean) | `0` bytes | **PASS** |
| 5 | Go | `go vet ./...` + `go test -race -count=1 ./...` + `go run ./cmd/emit` | 4/4 race-detector tests + 50-field emitter | `0` bytes | **PASS** |
| 6 | Rust | `rustc --test -D warnings` + `rustc -O -D warnings` | 4/4 unit tests + 50-field emitter (0 crates, 0 warnings) | `0` bytes | **PASS** |
| 7 | Python 3 | `python3 -m unittest discover -s python -v` | 8/8 unittest cases + 50-field emitter (stdlib only) | `0` bytes | **PASS** |

### Canonical Conformance Fingerprint

- **Vector File**: `vectors/reputation_debt_vectors.json` (`50/50` exact type-and-value matches)
- **Canonical JSON Size**: `1,384` bytes (including trailing LF)
- **Canonical JSON SHA-256**: `f1899ead37b033dc389b94182289e6adb50148c271f5580d21d01897a8f08f83`
- **Cross-Language Diff**: `0` bytes across all 6 pairs (`js == java21 == c11 == cpp20 == go == rust == python`)

---

## 2. Canonical 50-Field Vector Breakdown

| Scenario Group | Canonical Keys | Expected Values | Invariant Verified |
| --- | --- | --- | --- |
| **1. Probationary Slash (`rep=20`)** | `prob_slash_rep_burned`, `prob_slash_debt_added`, `prob_slash_rate_bps`, `prob_slash_e1`, `prob_slash_boost_bps` | `20`, `100`, `10000`, `false`, `2500` | Exact liability conservation (`20 + 100 = 120`), immediate `10,000 bps` escalation & E1 ban |
| **2. Mid-Recovery (5 Clean Jobs)** | `prob_mid5_debt`, `prob_mid5_rep`, `prob_mid5_graduated`, `prob_mid5_rate_bps`, `prob_mid5_e1` | `50`, `0`, `false`, `10000`, `false` | Debt-first retirement; zero reputation accrual and no graduation while `debt > 0` |
| **3. 10th Clean Job (Trap Guard)** | `prob_clean10_debt`, `prob_clean10_rep`, `prob_clean10_graduated`, `prob_clean10_rate_bps`, `prob_clean10_e1`, `prob_clean10_boost_bps` | `0`, `0`, `true`, `10000`, `true`, `0` | Graduation at `v=10 && debt=0`, yet Zero-Reputation Trap Guard holds `10,000 bps` at `(graduated && rep == 0)` |
| **4. 11th Clean Job (Full Recovery)** | `prob_clean11_rep`, `prob_clean11_debt`, `prob_clean11_rate_bps`, `prob_clean11_e1` | `10`, `0`, `800`, `true` | Positive reputation (`rep=10 > 0`) restores graduated normal audit rate (`800 bps`) |
| **5. Depleted Repeat Slash (`rep=0`)** | `depleted_reslash_rep_burned`, `depleted_reslash_debt_added`, `depleted_reslash_total_debt`, `depleted_reslash_boost_bps`, `depleted_reslash_rate_bps`, `depleted_reslash_e1` | `0`, `120`, `220`, `5000`, `10000`, `false` | Eliminates `R_min = 0` free-option loop; compounds full `120` debt per repeat defection |
| **6. Founder Partial Slash & Decay** | `founder_slash_rep_burned`, `founder_slash_debt_added`, `founder_slash_rep_after`, `founder_slash_rate_bps`, `founder_slash_e1`, `founder_clean_rep_after`, `founder_clean_rate_bps` | `120`, `0`, `380`, `3300`, `true`, `390`, `3050` | Partial slash absorbs from rep without debt; boost escalates `800 + 2500 = 3300` and decays `-250` to `3050` |
| **7. Graduated Exact-Zero Depletion** | `exact_zero_debt`, `exact_zero_rep`, `exact_zero_rate_bps`, `exact_zero_e1` | `0`, `0`, `10000`, `true` | Zero-Reputation Trap Guard triggers even without debt when a founder hits exact `rep == 0` |
| **8. Auditor Slash** | `auditor_slash_rep_burned`, `auditor_slash_debt_added`, `auditor_slash_rate_bps`, `auditor_slash_e1` | `20`, `100`, `10000`, `false` | Symmetric debt enforcement for misbehaving auditors (no `currentDay` parameter) |
| **9. Replay & Backdate Atomicity** | `replay_rejected`, `backdate_rejected`, `backdate_job_unconsumed_ok` | `true`, `true`, `true` | Duplicate job rejected; `day < joinedDay` rejected without consuming `jobId` |
| **10. `INT64_MAX` Saturation** | `i64max_rep_saturated`, `i64max_debt_saturated` | `9223372036854775807`, `9223372036854775807` | Overflow-free saturation at `2^63 - 1` for both `reputation` and `reputationDebt` |
| **11. `65,536` FIFO Replay Cap** | `fifo_cap_count`, `fifo_retained_rejected`, `fifo_evicted_accepted`, `fifo_after_evict_count` | `65536`, `true`, `true`, `65536` | Exact FIFO eviction after `65,539` jobs (`j-3` rejected, evicted `j-0` accepted, count stays `65,536`) |

---

## 3. Key Security & Engineering Findings

### Finding 1: Zero-Reputation Trap Guard at the 10th Clean Job Boundary
When a probationary peer starting at `rep = 20` is slashed by `120`, its exact debt is `100` and its audit boost is `2,500 bps`. Under default recovery (`cleanRepGain = 10`, `cleanBoostDecayBps = 250`, `graduationVerifiedJobs = 10`), the 10th clean job retires the last `10` debt, decays the last `250 bps` boost, and crosses the `10`-job graduation threshold simultaneously—producing `(debt = 0, rep = 0, graduated = true, boost = 0)`. Checking `debt > 0 || (graduated && rep == 0)` prevents an immediate drop to `800 bps` while reputation is still zero; only the 11th clean job (`rep = 10`) restores normal `800 bps` sampling.

### Finding 2: JavaScript `Number.MAX_SAFE_INTEGER` vs. Exact `INT64_MAX` Parity
JavaScript `number` (IEEE-754 double) loses integer precision above `9,007,199,254,740,991` ($2^{53}-1$), whereas Java (`long`), C11/C++20 (`int64_t`), Go (`int64`), Rust (`i64`), and Python (`int`) represent `INT64_MAX = 9,223,372,036,854,775,807` ($2^{63}-1$) exactly. Backing `ReputationDebtLedger` internally with exact `BigInt` values clamped to `[0n, INT64_MAX]` guarantees 100% cross-language precision parity while failing closed (`RangeError`) if a caller requests a `number` view of a value exceeding `Number.MAX_SAFE_INTEGER`.

### Finding 3: Atomic Pre-Checks Prevent Backdate Griefing
If `resolvedJobs` recorded a `jobId` prior to checking `currentDay >= peer.joinedDay`, an attacker could poison valid future `jobId`s by submitting backdated duplicates first. Ordering all validation checks (ID sanitization -> replay check -> peer existence -> chronological check) strictly prior to state mutation guarantees zero side effects on failure, directly verified by `backdate_job_unconsumed_ok == true`.

### Finding 4: Tombstone-Free `65,536` FIFO Eviction in ISO C11
Naive open-addressing hash tables using tombstones degrade under continuous FIFO eviction churn (eventually filling the probe table with tombstones). Implementing **Knuth Algorithm R backward-shift deletion** on a `131,072`-slot (`2^17`, load factor $\le 50\%$) power-of-two table paired with a `65,536`-slot ring buffer keeps lookup, insertion, and eviction $O(1)$ indefinitely with zero tombstones and clean deterministic `free()` under AddressSanitizer / LeakSanitizer.

### Finding 5: ASCII-Only Whitespace Normalization Across 7 Languages
Standard library `trim()` functions differ across languages regarding non-ASCII Unicode whitespace (e.g., U+00A0 NBSP or U+202F). Restricting identifier trimming to the explicit 6-byte ASCII whitespace set (`' '`, `'\t'`, `'\n'`, `'\r'`, `'\f'`, `'\v'`) guarantees identical acceptance and canonicalization across all 7 runtimes.
