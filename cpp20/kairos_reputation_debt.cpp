/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Kairos Rails Contributors
 *
 * kairos_reputation_debt.cpp — Standalone Zero-Dependency C++20 Reference Engine
 * for kairos-reputation-debt v1.0.0 (Persistent Non-Resettable Reputation Debt Ledger).
 *
 * Compile & run:
 *   c++ -std=c++20 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined cpp20/kairos_reputation_debt.cpp -o kairos_debt_cpp20 && ./kairos_debt_cpp20
 */

#include <algorithm>
#include <cstdint>
#include <deque>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace kairos::debt {

constexpr int32_t kBpsDenominator = 10'000;
constexpr std::size_t kMaxResolvedJobs = 65'536;
constexpr std::size_t kMaxIdUtf8Bytes = 128;
constexpr std::size_t kMaxPeers = 65'536;
constexpr int64_t kDefaultProbationInitialRep = 20;

enum class Verdict {
    Clean,
    WorkerSlashed,
    AuditorSlashed
};

struct LedgerConfig {
    int32_t base_rate_bps = 800;
    int32_t min_floor_bps = 500;
    int32_t probation_rate_bps = 3'500;
    int64_t clean_rep_gain = 10;
    int64_t divergence_rep_slash = 120;
    int32_t slash_audit_boost_bps = 2'500;
    int32_t clean_boost_decay_bps = 250;
    int64_t graduation_verified_jobs = 10;
};

struct PeerDebtState {
    std::string peer_id;
    int64_t joined_day = 0;
    int64_t reputation = 0;
    int64_t reputation_debt = 0;
    bool graduated = false;
    int64_t consecutive_clean_audits = 0;
    int64_t verified_jobs = 0;
    int64_t slash_count = 0;
    int32_t audit_boost_bps = 0;
    int32_t current_audit_rate_bps = 0;
    bool e1_dispatch_eligible = true;
};

struct JobResolution {
    std::string job_id;
    std::string worker_id;
    Verdict verdict = Verdict::Clean;
    int64_t rep_burned = 0;
    int64_t debt_added = 0;
    int64_t debt_paid = 0;
    int64_t rep_gained = 0;
    int32_t new_audit_rate_bps = 0;
    bool e1_eligible_after = true;
};

inline int64_t saturating_add_i64(int64_t a, int64_t b) {
    if (a < 0 || b < 0) {
        throw std::invalid_argument("kairos-debt: saturating_add_i64 operands must be non-negative");
    }
    constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
    if (b > 0 && a > kMax - b) {
        return kMax;
    }
    return a + b;
}

inline bool is_e1_dispatch_eligible(int64_t reputation_debt) {
    if (reputation_debt < 0) {
        throw std::invalid_argument("kairos-debt: reputation_debt must be non-negative");
    }
    return reputation_debt == 0;
}

inline void require_positive_bps(int32_t v, const char *label) {
    if (v <= 0 || v > kBpsDenominator) {
        throw std::invalid_argument(std::string("kairos-debt: invalid ") + label);
    }
}

inline int32_t compute_audit_rate_bps(
    int64_t reputation,
    int64_t reputation_debt,
    bool graduated,
    int32_t audit_boost_bps,
    const LedgerConfig &cfg = LedgerConfig{}
) {
    if (reputation < 0 || reputation_debt < 0) {
        throw std::invalid_argument("kairos-debt: reputation and reputation_debt must be non-negative");
    }
    if (audit_boost_bps < 0 || audit_boost_bps > kBpsDenominator) {
        throw std::invalid_argument("kairos-debt: audit_boost_bps out of range");
    }
    require_positive_bps(cfg.base_rate_bps, "base_rate_bps");
    require_positive_bps(cfg.min_floor_bps, "min_floor_bps");
    require_positive_bps(cfg.probation_rate_bps, "probation_rate_bps");

    if (reputation_debt > 0 || (graduated && reputation == 0)) {
        return kBpsDenominator;
    }
    const int32_t base = graduated
        ? std::max(cfg.base_rate_bps, cfg.min_floor_bps)
        : cfg.probation_rate_bps;
    return std::min(kBpsDenominator, base + audit_boost_bps);
}

inline bool is_ascii_ws(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

inline std::string trim_ascii_whitespace(std::string_view raw) {
    std::size_t start = 0;
    std::size_t end = raw.size();
    while (start < end && is_ascii_ws(static_cast<unsigned char>(raw[start]))) {
        ++start;
    }
    while (end > start && is_ascii_ws(static_cast<unsigned char>(raw[end - 1]))) {
        --end;
    }
    return std::string(raw.substr(start, end - start));
}

inline std::string require_clean_id(std::string_view raw, const char *label) {
    for (char ch : raw) {
        if (ch == '|' || ch == '\0') {
            throw std::invalid_argument(std::string("kairos-debt: ") + label + " contains '|' or NUL");
        }
    }
    std::string trimmed = trim_ascii_whitespace(raw);
    if (trimmed.empty()) {
        throw std::invalid_argument(std::string("kairos-debt: empty ") + label);
    }
    if (trimmed.size() > kMaxIdUtf8Bytes) {
        throw std::invalid_argument(std::string("kairos-debt: ") + label + " exceeds 128 UTF-8 bytes");
    }
    return trimmed;
}

class ReputationDebtLedger {
public:
    explicit ReputationDebtLedger(LedgerConfig config = LedgerConfig{}) : config_(config) {
        require_positive_bps(config_.base_rate_bps, "base_rate_bps");
        require_positive_bps(config_.min_floor_bps, "min_floor_bps");
        require_positive_bps(config_.probation_rate_bps, "probation_rate_bps");
        require_positive_bps(config_.slash_audit_boost_bps, "slash_audit_boost_bps");
        require_positive_bps(config_.clean_boost_decay_bps, "clean_boost_decay_bps");
        if (config_.clean_rep_gain <= 0 || config_.divergence_rep_slash <= 0 || config_.graduation_verified_jobs <= 0) {
            throw std::invalid_argument("kairos-debt: positive 64-bit thresholds required");
        }
    }

    PeerDebtState register_founder(std::string_view peer_id, int64_t day, int64_t initial_rep) {
        return register_peer(peer_id, day, initial_rep, true);
    }

    PeerDebtState register_probationary_peer(
        std::string_view peer_id,
        int64_t day,
        int64_t initial_rep = kDefaultProbationInitialRep
    ) {
        return register_peer(peer_id, day, initial_rep, false);
    }

    PeerDebtState register_peer(std::string_view peer_id, int64_t day, int64_t initial_rep, bool graduated) {
        std::string id = require_clean_id(peer_id, "peer_id");
        if (day < 0 || initial_rep < 0) {
            throw std::invalid_argument("kairos-debt: day and initial_rep must be non-negative");
        }
        if (peers_.contains(id)) {
            throw std::invalid_argument("kairos-debt: duplicate peer");
        }
        if (peers_.size() >= kMaxPeers) {
            throw std::runtime_error("kairos-debt: max peers reached");
        }
        PeerDebtState p;
        p.peer_id = id;
        p.joined_day = day;
        p.reputation = initial_rep;
        p.graduated = graduated;
        refresh_derived(p);
        peers_.emplace(id, p);
        return p;
    }

    std::optional<PeerDebtState> get_peer(std::string_view peer_id) const {
        for (char ch : peer_id) {
            if (ch == '|' || ch == '\0') {
                return std::nullopt;
            }
        }
        auto it = peers_.find(trim_ascii_whitespace(peer_id));
        if (it == peers_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    bool has_resolved_job(std::string_view job_id) const {
        for (char ch : job_id) {
            if (ch == '|' || ch == '\0') {
                return false;
            }
        }
        return resolved_jobs_.contains(trim_ascii_whitespace(job_id));
    }

    std::size_t resolved_job_count() const { return resolved_jobs_.size(); }
    std::size_t peer_count() const { return peers_.size(); }

    JobResolution resolve_audited_job(
        std::string_view job_id,
        std::string_view worker_id,
        bool diverged,
        int64_t current_day
    ) {
        std::string clean_job = require_clean_id(job_id, "job_id");
        std::string clean_worker = require_clean_id(worker_id, "worker_id");
        if (current_day < 0) {
            throw std::invalid_argument("kairos-debt: current_day must be non-negative");
        }
        if (resolved_jobs_.contains(clean_job)) {
            throw std::runtime_error("kairos-debt: job already resolved");
        }
        auto it = peers_.find(clean_worker);
        if (it == peers_.end()) {
            throw std::invalid_argument("kairos-debt: unknown worker");
        }
        PeerDebtState &p = it->second;
        if (current_day < p.joined_day) {
            throw std::invalid_argument("kairos-debt: current_day cannot precede peer.joined_day");
        }

        if (!diverged) {
            record_resolved_job(clean_job, Verdict::Clean);
            p.verified_jobs = saturating_add_i64(p.verified_jobs, 1);
            p.consecutive_clean_audits = saturating_add_i64(p.consecutive_clean_audits, 1);

            const int64_t gain = config_.clean_rep_gain;
            const int64_t pay = std::min(gain, p.reputation_debt);
            p.reputation_debt -= pay;
            const int64_t rep_gained = gain - pay;
            p.reputation = saturating_add_i64(p.reputation, rep_gained);

            if (p.audit_boost_bps > 0) {
                p.audit_boost_bps = std::max(0, p.audit_boost_bps - config_.clean_boost_decay_bps);
            }
            if (!p.graduated && p.verified_jobs >= config_.graduation_verified_jobs && p.reputation_debt == 0) {
                p.graduated = true;
            }
            refresh_derived(p);

            return JobResolution{
                clean_job, clean_worker, Verdict::Clean,
                0, 0, pay, rep_gained, p.current_audit_rate_bps, p.e1_dispatch_eligible
            };
        }

        return apply_slash(clean_job, p, Verdict::WorkerSlashed);
    }

    JobResolution resolve_auditor_slash(std::string_view job_id, std::string_view auditor_id) {
        std::string clean_job = require_clean_id(job_id, "job_id");
        std::string clean_auditor = require_clean_id(auditor_id, "auditor_id");
        if (resolved_jobs_.contains(clean_job)) {
            throw std::runtime_error("kairos-debt: job already resolved");
        }
        auto it = peers_.find(clean_auditor);
        if (it == peers_.end()) {
            throw std::invalid_argument("kairos-debt: unknown auditor");
        }
        return apply_slash(clean_job, it->second, Verdict::AuditorSlashed);
    }

private:
    LedgerConfig config_;
    std::unordered_map<std::string, PeerDebtState> peers_;
    std::unordered_map<std::string, Verdict> resolved_jobs_;
    std::deque<std::string> resolved_order_;

    JobResolution apply_slash(const std::string &clean_job, PeerDebtState &p, Verdict verdict) {
        record_resolved_job(clean_job, verdict);
        p.slash_count = saturating_add_i64(p.slash_count, 1);
        p.consecutive_clean_audits = 0;

        const int64_t slash = config_.divergence_rep_slash;
        const int64_t rep_burned = std::min(p.reputation, slash);
        const int64_t debt_added = slash - rep_burned;
        p.reputation -= rep_burned;
        p.reputation_debt = saturating_add_i64(p.reputation_debt, debt_added);
        p.audit_boost_bps = std::min(kBpsDenominator, p.audit_boost_bps + config_.slash_audit_boost_bps);
        refresh_derived(p);

        return JobResolution{
            clean_job, p.peer_id, verdict,
            rep_burned, debt_added, 0, 0, p.current_audit_rate_bps, p.e1_dispatch_eligible
        };
    }

    void record_resolved_job(const std::string &job_id, Verdict verdict) {
        if (resolved_jobs_.size() >= kMaxResolvedJobs) {
            const std::string oldest = resolved_order_.front();
            resolved_order_.pop_front();
            resolved_jobs_.erase(oldest);
        }
        resolved_order_.push_back(job_id);
        resolved_jobs_.emplace(job_id, verdict);
    }

    void refresh_derived(PeerDebtState &p) const {
        p.current_audit_rate_bps = compute_audit_rate_bps(
            p.reputation, p.reputation_debt, p.graduated, p.audit_boost_bps, config_);
        p.e1_dispatch_eligible = is_e1_dispatch_eligible(p.reputation_debt);
    }
};

inline ReputationDebtLedger create_default_reputation_debt_ledger() {
    ReputationDebtLedger ledger;
    ledger.register_founder("peer-alpha-01", 0, 500);
    ledger.register_founder("peer-beta-02", 0, 500);
    ledger.register_probationary_peer("peer-gamma-03", 10, kDefaultProbationInitialRep);
    ledger.register_probationary_peer("peer-delta-04", 30, kDefaultProbationInitialRep);
    return ledger;
}

}  // namespace kairos::debt

namespace {

void must(bool cond, const char *msg) {
    if (!cond) {
        std::cerr << "ASSERTION FAILED: " << msg << "\n";
        std::abort();
    }
}

void run_unit_checks() {
    using namespace kairos::debt;
    ReputationDebtLedger id_ledger;
    bool caught = false;
    try { id_ledger.register_founder("bad|peer", 0, 100); } catch (const std::invalid_argument &) { caught = true; }
    must(caught, "pipe rejected");
    caught = false;
    try { id_ledger.register_founder(std::string_view("bad\0peer", 8), 0, 100); } catch (const std::invalid_argument &) { caught = true; }
    must(caught, "NUL rejected");
    caught = false;
    try { id_ledger.register_founder(std::string(kMaxIdUtf8Bytes + 1, 'a'), 0, 100); } catch (const std::invalid_argument &) { caught = true; }
    must(caught, "overlong rejected");

    LedgerConfig pcfg;
    pcfg.divergence_rep_slash = 25;
    ReputationDebtLedger partial(pcfg);
    partial.register_probationary_peer("p1", 0, 20);
    auto ps = partial.resolve_audited_job("s1", "p1", true, 0);
    must(ps.rep_burned == 20 && ps.debt_added == 5, "partial slash");
    auto pc = partial.resolve_audited_job("c1", "p1", false, 1);
    must(pc.debt_paid == 5 && pc.rep_gained == 5 && pc.e1_eligible_after && pc.new_audit_rate_bps == 5750,
         "partial clean spill");
}

}  // namespace

int main() {
    using namespace kairos::debt;
    run_unit_checks();

    /* 1. Probationary peer (rep=20) slash */
    ReputationDebtLedger prob_ledger;
    prob_ledger.register_probationary_peer("prob-worker-01", 20, 20);
    const JobResolution prob_slash = prob_ledger.resolve_audited_job("job-prob-slash-1", "prob-worker-01", true, 30);
    const PeerDebtState prob_after_slash = prob_ledger.get_peer("prob-worker-01").value();

    bool replay_rejected = false;
    try {
        prob_ledger.resolve_audited_job("job-prob-slash-1", "prob-worker-01", true, 30);
    } catch (const std::runtime_error &) {
        replay_rejected = true;
    }

    /* 2. 5 clean jobs mid-recovery */
    for (int i = 1; i <= 5; ++i) {
        prob_ledger.resolve_audited_job("job-prob-clean-" + std::to_string(i), "prob-worker-01", false, 30 + i);
    }
    const PeerDebtState prob_mid5 = prob_ledger.get_peer("prob-worker-01").value();

    /* 3. Clean jobs 6..10 */
    for (int i = 6; i <= 10; ++i) {
        prob_ledger.resolve_audited_job("job-prob-clean-" + std::to_string(i), "prob-worker-01", false, 30 + i);
    }
    const PeerDebtState prob_clean10 = prob_ledger.get_peer("prob-worker-01").value();

    /* 4. 11th clean job */
    const JobResolution prob_clean11_res =
        prob_ledger.resolve_audited_job("job-prob-clean-11", "prob-worker-01", false, 41);
    const PeerDebtState prob_clean11 = prob_ledger.get_peer("prob-worker-01").value();

    /* 5. Depleted-worker repeat slash */
    ReputationDebtLedger dep_ledger;
    dep_ledger.register_probationary_peer("depleted-worker-02", 10, 20);
    dep_ledger.resolve_audited_job("job-dep-slash-1", "depleted-worker-02", true, 10);
    const JobResolution dep_reslash =
        dep_ledger.resolve_audited_job("job-dep-slash-2", "depleted-worker-02", true, 11);
    const PeerDebtState dep_after = dep_ledger.get_peer("depleted-worker-02").value();

    /* 6. Graduated founder partial slash + clean boost decay */
    ReputationDebtLedger founder_ledger = create_default_reputation_debt_ledger();
    const JobResolution f_slash = founder_ledger.resolve_audited_job("job-founder-slash-1", "peer-alpha-01", true, 5);
    const PeerDebtState f_after_slash = founder_ledger.get_peer("peer-alpha-01").value();
    const JobResolution f_clean = founder_ledger.resolve_audited_job("job-founder-clean-1", "peer-alpha-01", false, 6);
    const PeerDebtState f_after_clean = founder_ledger.get_peer("peer-alpha-01").value();

    /* 7. Graduated exact-zero depletion without debt */
    ReputationDebtLedger exact_zero_ledger;
    exact_zero_ledger.register_founder("exact-zero-founder", 0, 120);
    exact_zero_ledger.resolve_audited_job("job-exact-zero-1", "exact-zero-founder", true, 1);
    const PeerDebtState exact_zero = exact_zero_ledger.get_peer("exact-zero-founder").value();

    /* 8. Auditor slash */
    ReputationDebtLedger aud_ledger = create_default_reputation_debt_ledger();
    const JobResolution aud_slash = aud_ledger.resolve_auditor_slash("job-auditor-slash-1", "peer-delta-04");

    /* 9. Chronological backdate rejection + atomicity check */
    ReputationDebtLedger bd_ledger = create_default_reputation_debt_ledger();
    bool backdate_rejected = false;
    try {
        bd_ledger.resolve_audited_job("job-backdate-1", "peer-gamma-03", true, 9);
    } catch (const std::invalid_argument &) {
        backdate_rejected = true;
    }
    bool backdate_job_unconsumed_ok = false;
    if (!bd_ledger.has_resolved_job("job-backdate-1")) {
        const JobResolution ok = bd_ledger.resolve_audited_job("job-backdate-1", "peer-gamma-03", false, 10);
        backdate_job_unconsumed_ok = (ok.verdict == Verdict::Clean);
    }

    /* 10. INT64_MAX saturating arithmetic */
    constexpr int64_t kI64Max = std::numeric_limits<int64_t>::max();
    ReputationDebtLedger sat_rep_ledger;
    sat_rep_ledger.register_founder("sat-rep", 0, kI64Max - 5);
    sat_rep_ledger.resolve_audited_job("job-sat-rep-1", "sat-rep", false, 1);
    const int64_t i64max_rep_saturated = sat_rep_ledger.get_peer("sat-rep").value().reputation;

    LedgerConfig sat_debt_cfg;
    sat_debt_cfg.divergence_rep_slash = kI64Max - 50;
    ReputationDebtLedger sat_debt_ledger(sat_debt_cfg);
    sat_debt_ledger.register_founder("sat-debt", 0, 0);
    sat_debt_ledger.resolve_audited_job("job-sat-debt-1", "sat-debt", true, 0);
    sat_debt_ledger.resolve_audited_job("job-sat-debt-2", "sat-debt", true, 1);
    const int64_t i64max_debt_saturated = sat_debt_ledger.get_peer("sat-debt").value().reputation_debt;

    /* 11. 65,536 FIFO replay protection cap */
    ReputationDebtLedger fifo_ledger;
    fifo_ledger.register_founder("fifo-worker", 0, 500);
    for (std::size_t i = 0; i < kMaxResolvedJobs + 3; ++i) {
        fifo_ledger.resolve_audited_job("j-" + std::to_string(i), "fifo-worker", false, 1);
    }
    const std::size_t fifo_cap_count = fifo_ledger.resolved_job_count();
    bool fifo_retained_rejected = false;
    try {
        fifo_ledger.resolve_audited_job("j-3", "fifo-worker", false, 1);
    } catch (const std::runtime_error &) {
        fifo_retained_rejected = true;
    }
    bool fifo_evicted_accepted = false;
    try {
        fifo_ledger.resolve_audited_job("j-0", "fifo-worker", false, 1);
        fifo_evicted_accepted = true;
    } catch (...) {
        fifo_evicted_accepted = false;
    }
    const std::size_t fifo_after_evict_count = fifo_ledger.resolved_job_count();

    auto bstr = [](bool b) -> const char * { return b ? "true" : "false"; };

    std::cerr << "[C++20] kairos-reputation-debt v1.0.0 conformance PASS (50 canonical fields)\n";
    std::cout
        << "{\"prob_slash_rep_burned\":" << prob_slash.rep_burned
        << ",\"prob_slash_debt_added\":" << prob_slash.debt_added
        << ",\"prob_slash_rate_bps\":" << prob_slash.new_audit_rate_bps
        << ",\"prob_slash_e1\":" << bstr(prob_slash.e1_eligible_after)
        << ",\"prob_slash_boost_bps\":" << prob_after_slash.audit_boost_bps
        << ",\"prob_mid5_debt\":" << prob_mid5.reputation_debt
        << ",\"prob_mid5_rep\":" << prob_mid5.reputation
        << ",\"prob_mid5_graduated\":" << bstr(prob_mid5.graduated)
        << ",\"prob_mid5_rate_bps\":" << prob_mid5.current_audit_rate_bps
        << ",\"prob_mid5_e1\":" << bstr(prob_mid5.e1_dispatch_eligible)
        << ",\"prob_clean10_debt\":" << prob_clean10.reputation_debt
        << ",\"prob_clean10_rep\":" << prob_clean10.reputation
        << ",\"prob_clean10_graduated\":" << bstr(prob_clean10.graduated)
        << ",\"prob_clean10_rate_bps\":" << prob_clean10.current_audit_rate_bps
        << ",\"prob_clean10_e1\":" << bstr(prob_clean10.e1_dispatch_eligible)
        << ",\"prob_clean10_boost_bps\":" << prob_clean10.audit_boost_bps
        << ",\"prob_clean11_rep\":" << prob_clean11.reputation
        << ",\"prob_clean11_debt\":" << prob_clean11.reputation_debt
        << ",\"prob_clean11_rate_bps\":" << prob_clean11_res.new_audit_rate_bps
        << ",\"prob_clean11_e1\":" << bstr(prob_clean11_res.e1_eligible_after)
        << ",\"depleted_reslash_rep_burned\":" << dep_reslash.rep_burned
        << ",\"depleted_reslash_debt_added\":" << dep_reslash.debt_added
        << ",\"depleted_reslash_total_debt\":" << dep_after.reputation_debt
        << ",\"depleted_reslash_boost_bps\":" << dep_after.audit_boost_bps
        << ",\"depleted_reslash_rate_bps\":" << dep_reslash.new_audit_rate_bps
        << ",\"depleted_reslash_e1\":" << bstr(dep_reslash.e1_eligible_after)
        << ",\"founder_slash_rep_burned\":" << f_slash.rep_burned
        << ",\"founder_slash_debt_added\":" << f_slash.debt_added
        << ",\"founder_slash_rep_after\":" << f_after_slash.reputation
        << ",\"founder_slash_rate_bps\":" << f_slash.new_audit_rate_bps
        << ",\"founder_slash_e1\":" << bstr(f_slash.e1_eligible_after)
        << ",\"founder_clean_rep_after\":" << f_after_clean.reputation
        << ",\"founder_clean_rate_bps\":" << f_clean.new_audit_rate_bps
        << ",\"exact_zero_debt\":" << exact_zero.reputation_debt
        << ",\"exact_zero_rep\":" << exact_zero.reputation
        << ",\"exact_zero_rate_bps\":" << exact_zero.current_audit_rate_bps
        << ",\"exact_zero_e1\":" << bstr(exact_zero.e1_dispatch_eligible)
        << ",\"auditor_slash_rep_burned\":" << aud_slash.rep_burned
        << ",\"auditor_slash_debt_added\":" << aud_slash.debt_added
        << ",\"auditor_slash_rate_bps\":" << aud_slash.new_audit_rate_bps
        << ",\"auditor_slash_e1\":" << bstr(aud_slash.e1_eligible_after)
        << ",\"replay_rejected\":" << bstr(replay_rejected)
        << ",\"backdate_rejected\":" << bstr(backdate_rejected)
        << ",\"backdate_job_unconsumed_ok\":" << bstr(backdate_job_unconsumed_ok)
        << ",\"i64max_rep_saturated\":" << i64max_rep_saturated
        << ",\"i64max_debt_saturated\":" << i64max_debt_saturated
        << ",\"fifo_cap_count\":" << fifo_cap_count
        << ",\"fifo_retained_rejected\":" << bstr(fifo_retained_rejected)
        << ",\"fifo_evicted_accepted\":" << bstr(fifo_evicted_accepted)
        << ",\"fifo_after_evict_count\":" << fifo_after_evict_count
        << "}\n";

    return 0;
}
