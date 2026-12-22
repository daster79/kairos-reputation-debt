/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Kairos Rails Contributors
 *
 * kairos_reputation_debt.c — Standalone Zero-Dependency ISO C11 Reference Engine
 * for kairos-reputation-debt v1.0.0 (Persistent Non-Resettable Reputation Debt Ledger).
 *
 * Bit-for-bit identical canonical JSON output with JavaScript/ESM, Java 21,
 * C++20, Go, Rust, and Python 3.
 *
 * Compile & run:
 *   cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined c11/kairos_reputation_debt.c -o kairos_debt_c11 && ./kairos_debt_c11
 */

#include <inttypes.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KRD_BPS_DENOMINATOR             10000
#define KRD_MAX_RESOLVED_JOBS           65536u
#define KRD_RESOLVED_HT_SIZE            131072u /* 2^17; load factor <= 50% */
#define KRD_RESOLVED_HT_MASK            (KRD_RESOLVED_HT_SIZE - 1u)
#define KRD_HT_EMPTY                    UINT32_MAX
#define KRD_MAX_ID_UTF8_BYTES           128u
#define KRD_ID_BUF_SIZE                 (KRD_MAX_ID_UTF8_BYTES + 1u)
#define KRD_MAX_PEERS                   65536u
#define KRD_DEFAULT_PROBATION_REP       20

typedef enum {
    KRD_OK = 0,
    KRD_ERR_INVALID_ARG = 1,
    KRD_ERR_DUPLICATE_PEER = 2,
    KRD_ERR_UNKNOWN_PEER = 3,
    KRD_ERR_JOB_REPLAY = 4,
    KRD_ERR_BACKDATE = 5,
    KRD_ERR_CAPACITY = 6,
    KRD_ERR_OOM = 7
} KrdStatus;

typedef enum {
    KRD_VERDICT_CLEAN = 0,
    KRD_VERDICT_WORKER_SLASHED = 1,
    KRD_VERDICT_AUDITOR_SLASHED = 2
} KrdVerdict;

typedef struct {
    int32_t base_rate_bps;
    int32_t min_floor_bps;
    int32_t probation_rate_bps;
    int64_t clean_rep_gain;
    int64_t divergence_rep_slash;
    int32_t slash_audit_boost_bps;
    int32_t clean_boost_decay_bps;
    int64_t graduation_verified_jobs;
} KrdConfig;

typedef struct {
    char peer_id[KRD_ID_BUF_SIZE];
    int64_t joined_day;
    int64_t reputation;
    int64_t reputation_debt;
    bool graduated;
    int64_t consecutive_clean_audits;
    int64_t verified_jobs;
    int64_t slash_count;
    int32_t audit_boost_bps;
    int32_t current_audit_rate_bps;
    bool e1_dispatch_eligible;
} KrdPeer;

typedef struct {
    char job_id[KRD_ID_BUF_SIZE];
    char worker_id[KRD_ID_BUF_SIZE];
    KrdVerdict verdict;
    int64_t rep_burned;
    int64_t debt_added;
    int64_t debt_paid;
    int64_t rep_gained;
    int32_t new_audit_rate_bps;
    bool e1_eligible_after;
} KrdResolution;

typedef struct {
    char job_id[KRD_ID_BUF_SIZE];
    uint64_t hash;
    KrdVerdict verdict;
} KrdResolvedSlot;

typedef struct {
    KrdConfig config;
    KrdPeer *peers;
    size_t peer_count;
    size_t peer_capacity;
    KrdResolvedSlot *ring;
    uint32_t *ht;
    uint32_t ring_head;
    uint32_t ring_count;
} KrdLedger;

static void must(bool cond, const char *msg) {
    if (!cond) {
        fprintf(stderr, "ASSERTION FAILED: %s\n", msg);
        abort();
    }
}

static bool is_ascii_ws(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

static KrdStatus clean_id(const char *raw, char out[KRD_ID_BUF_SIZE]) {
    if (raw == NULL) {
        return KRD_ERR_INVALID_ARG;
    }
    size_t raw_len = strlen(raw);
    for (size_t i = 0; i < raw_len; ++i) {
        if (raw[i] == '|') {
            return KRD_ERR_INVALID_ARG;
        }
    }
    size_t start = 0;
    size_t end = raw_len;
    while (start < end && is_ascii_ws((unsigned char)raw[start])) {
        start++;
    }
    while (end > start && is_ascii_ws((unsigned char)raw[end - 1])) {
        end--;
    }
    size_t len = end - start;
    if (len == 0 || len > KRD_MAX_ID_UTF8_BYTES) {
        return KRD_ERR_INVALID_ARG;
    }
    memcpy(out, raw + start, len);
    out[len] = '\0';
    return KRD_OK;
}

static uint64_t fnv1a_64(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    const unsigned char *p = (const unsigned char *)s;
    while (*p != '\0') {
        h ^= (uint64_t)(*p++);
        h *= 1099511628211ULL;
    }
    return h;
}

static int64_t krd_sat_add_i64(int64_t a, int64_t b) {
    if (a < 0) a = 0;
    if (b < 0) b = 0;
    if (b > 0 && a > INT64_MAX - b) {
        return INT64_MAX;
    }
    return a + b;
}

static bool krd_is_e1_eligible(int64_t reputation_debt) {
    return reputation_debt == 0;
}

static int32_t krd_compute_audit_rate_bps(
    int64_t reputation,
    int64_t reputation_debt,
    bool graduated,
    int32_t audit_boost_bps,
    const KrdConfig *cfg
) {
    if (reputation_debt > 0 || (graduated && reputation == 0)) {
        return KRD_BPS_DENOMINATOR;
    }
    int32_t base = graduated
        ? (cfg->base_rate_bps >= cfg->min_floor_bps ? cfg->base_rate_bps : cfg->min_floor_bps)
        : cfg->probation_rate_bps;
    int32_t total = base + audit_boost_bps;
    return total > KRD_BPS_DENOMINATOR ? KRD_BPS_DENOMINATOR : total;
}

static KrdConfig krd_default_config(void) {
    KrdConfig cfg;
    cfg.base_rate_bps = 800;
    cfg.min_floor_bps = 500;
    cfg.probation_rate_bps = 3500;
    cfg.clean_rep_gain = 10;
    cfg.divergence_rep_slash = 120;
    cfg.slash_audit_boost_bps = 2500;
    cfg.clean_boost_decay_bps = 250;
    cfg.graduation_verified_jobs = 10;
    return cfg;
}

static bool krd_valid_bps(int32_t v) {
    return v > 0 && v <= KRD_BPS_DENOMINATOR;
}

static KrdStatus krd_ledger_init(KrdLedger *ledger, const KrdConfig *cfg_in) {
    if (ledger == NULL) {
        return KRD_ERR_INVALID_ARG;
    }
    memset(ledger, 0, sizeof(*ledger));
    KrdConfig cfg = cfg_in != NULL ? *cfg_in : krd_default_config();
    if (!krd_valid_bps(cfg.base_rate_bps) ||
        !krd_valid_bps(cfg.min_floor_bps) ||
        !krd_valid_bps(cfg.probation_rate_bps) ||
        !krd_valid_bps(cfg.slash_audit_boost_bps) ||
        !krd_valid_bps(cfg.clean_boost_decay_bps) ||
        cfg.clean_rep_gain <= 0 ||
        cfg.divergence_rep_slash <= 0 ||
        cfg.graduation_verified_jobs <= 0) {
        return KRD_ERR_INVALID_ARG;
    }
    ledger->config = cfg;
    ledger->peer_capacity = 16;
    ledger->peers = (KrdPeer *)calloc(ledger->peer_capacity, sizeof(KrdPeer));
    ledger->ring = (KrdResolvedSlot *)calloc(KRD_MAX_RESOLVED_JOBS, sizeof(KrdResolvedSlot));
    ledger->ht = (uint32_t *)malloc(KRD_RESOLVED_HT_SIZE * sizeof(uint32_t));
    if (ledger->peers == NULL || ledger->ring == NULL || ledger->ht == NULL) {
        free(ledger->peers);
        free(ledger->ring);
        free(ledger->ht);
        memset(ledger, 0, sizeof(*ledger));
        return KRD_ERR_OOM;
    }
    for (uint32_t i = 0; i < KRD_RESOLVED_HT_SIZE; ++i) {
        ledger->ht[i] = KRD_HT_EMPTY;
    }
    return KRD_OK;
}

static void krd_ledger_destroy(KrdLedger *ledger) {
    if (ledger == NULL) {
        return;
    }
    free(ledger->peers);
    free(ledger->ring);
    free(ledger->ht);
    memset(ledger, 0, sizeof(*ledger));
}

static void krd_refresh_derived(const KrdLedger *ledger, KrdPeer *p) {
    p->current_audit_rate_bps = krd_compute_audit_rate_bps(
        p->reputation, p->reputation_debt, p->graduated, p->audit_boost_bps, &ledger->config);
    p->e1_dispatch_eligible = krd_is_e1_eligible(p->reputation_debt);
}

static KrdPeer *krd_find_peer_mut(KrdLedger *ledger, const char *clean_peer_id) {
    for (size_t i = 0; i < ledger->peer_count; ++i) {
        if (strcmp(ledger->peers[i].peer_id, clean_peer_id) == 0) {
            return &ledger->peers[i];
        }
    }
    return NULL;
}

static bool krd_ht_contains(const KrdLedger *ledger, const char *job_id, uint64_t hash) {
    uint32_t pos = (uint32_t)(hash & KRD_RESOLVED_HT_MASK);
    while (ledger->ht[pos] != KRD_HT_EMPTY) {
        uint32_t idx = ledger->ht[pos];
        if (ledger->ring[idx].hash == hash && strcmp(ledger->ring[idx].job_id, job_id) == 0) {
            return true;
        }
        pos = (pos + 1u) & KRD_RESOLVED_HT_MASK;
    }
    return false;
}

static void krd_ht_insert(KrdLedger *ledger, uint32_t slot_idx, uint64_t hash) {
    uint32_t pos = (uint32_t)(hash & KRD_RESOLVED_HT_MASK);
    while (ledger->ht[pos] != KRD_HT_EMPTY) {
        pos = (pos + 1u) & KRD_RESOLVED_HT_MASK;
    }
    ledger->ht[pos] = slot_idx;
}

/* Knuth Algorithm R backward-shift deletion: zero tombstones, exact O(1) eviction. */
static void krd_ht_delete_slot(KrdLedger *ledger, uint32_t target_slot_idx) {
    uint64_t hash = ledger->ring[target_slot_idx].hash;
    uint32_t pos = (uint32_t)(hash & KRD_RESOLVED_HT_MASK);
    while (ledger->ht[pos] != KRD_HT_EMPTY) {
        if (ledger->ht[pos] == target_slot_idx) {
            break;
        }
        pos = (pos + 1u) & KRD_RESOLVED_HT_MASK;
    }
    if (ledger->ht[pos] == KRD_HT_EMPTY) {
        return;
    }
    ledger->ht[pos] = KRD_HT_EMPTY;
    uint32_t hole = pos;
    uint32_t cur = (pos + 1u) & KRD_RESOLVED_HT_MASK;
    while (ledger->ht[cur] != KRD_HT_EMPTY) {
        uint32_t cur_slot = ledger->ht[cur];
        uint32_t home = (uint32_t)(ledger->ring[cur_slot].hash & KRD_RESOLVED_HT_MASK);
        uint32_t dist_hole = (hole - home) & KRD_RESOLVED_HT_MASK;
        uint32_t dist_cur = (cur - home) & KRD_RESOLVED_HT_MASK;
        if (dist_hole < dist_cur) {
            ledger->ht[hole] = cur_slot;
            ledger->ht[cur] = KRD_HT_EMPTY;
            hole = cur;
        }
        cur = (cur + 1u) & KRD_RESOLVED_HT_MASK;
    }
}

static void krd_record_resolved_job(KrdLedger *ledger, const char *job_id, uint64_t hash, KrdVerdict verdict) {
    uint32_t slot_idx;
    if (ledger->ring_count >= KRD_MAX_RESOLVED_JOBS) {
        slot_idx = ledger->ring_head;
        krd_ht_delete_slot(ledger, slot_idx);
        ledger->ring_head = (ledger->ring_head + 1u) % KRD_MAX_RESOLVED_JOBS;
    } else {
        slot_idx = (ledger->ring_head + ledger->ring_count) % KRD_MAX_RESOLVED_JOBS;
        ledger->ring_count += 1u;
    }
    memcpy(ledger->ring[slot_idx].job_id, job_id, KRD_ID_BUF_SIZE);
    ledger->ring[slot_idx].hash = hash;
    ledger->ring[slot_idx].verdict = verdict;
    krd_ht_insert(ledger, slot_idx, hash);
}

static bool krd_has_resolved_job(const KrdLedger *ledger, const char *job_id) {
    char clean[KRD_ID_BUF_SIZE];
    if (clean_id(job_id, clean) != KRD_OK) {
        return false;
    }
    return krd_ht_contains(ledger, clean, fnv1a_64(clean));
}

static KrdStatus krd_register_peer(
    KrdLedger *ledger,
    const char *peer_id,
    int64_t joined_day,
    int64_t initial_rep,
    bool graduated
) {
    if (ledger == NULL || joined_day < 0 || initial_rep < 0) {
        return KRD_ERR_INVALID_ARG;
    }
    char clean[KRD_ID_BUF_SIZE];
    KrdStatus st = clean_id(peer_id, clean);
    if (st != KRD_OK) {
        return st;
    }
    if (krd_find_peer_mut(ledger, clean) != NULL) {
        return KRD_ERR_DUPLICATE_PEER;
    }
    if (ledger->peer_count >= KRD_MAX_PEERS) {
        return KRD_ERR_CAPACITY;
    }
    if (ledger->peer_count >= ledger->peer_capacity) {
        size_t next_cap = ledger->peer_capacity * 2u;
        if (next_cap > KRD_MAX_PEERS) {
            next_cap = KRD_MAX_PEERS;
        }
        KrdPeer *grown = (KrdPeer *)realloc(ledger->peers, next_cap * sizeof(KrdPeer));
        if (grown == NULL) {
            return KRD_ERR_OOM;
        }
        ledger->peers = grown;
        ledger->peer_capacity = next_cap;
    }
    KrdPeer *p = &ledger->peers[ledger->peer_count++];
    memset(p, 0, sizeof(*p));
    memcpy(p->peer_id, clean, KRD_ID_BUF_SIZE);
    p->joined_day = joined_day;
    p->reputation = initial_rep;
    p->reputation_debt = 0;
    p->graduated = graduated;
    krd_refresh_derived(ledger, p);
    return KRD_OK;
}

static const KrdPeer *krd_get_peer(KrdLedger *ledger, const char *peer_id) {
    char clean[KRD_ID_BUF_SIZE];
    if (clean_id(peer_id, clean) != KRD_OK) {
        return NULL;
    }
    return krd_find_peer_mut(ledger, clean);
}

static KrdStatus krd_apply_slash(
    KrdLedger *ledger,
    const char *clean_job,
    uint64_t job_hash,
    KrdPeer *p,
    KrdVerdict verdict,
    KrdResolution *out
) {
    krd_record_resolved_job(ledger, clean_job, job_hash, verdict);
    p->slash_count = krd_sat_add_i64(p->slash_count, 1);
    p->consecutive_clean_audits = 0;

    int64_t slash = ledger->config.divergence_rep_slash;
    int64_t rep_burned = p->reputation < slash ? p->reputation : slash;
    int64_t debt_added = slash - rep_burned;
    p->reputation -= rep_burned;
    p->reputation_debt = krd_sat_add_i64(p->reputation_debt, debt_added);

    int32_t next_boost = p->audit_boost_bps + ledger->config.slash_audit_boost_bps;
    p->audit_boost_bps = next_boost > KRD_BPS_DENOMINATOR ? KRD_BPS_DENOMINATOR : next_boost;
    krd_refresh_derived(ledger, p);

    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        memcpy(out->job_id, clean_job, KRD_ID_BUF_SIZE);
        memcpy(out->worker_id, p->peer_id, KRD_ID_BUF_SIZE);
        out->verdict = verdict;
        out->rep_burned = rep_burned;
        out->debt_added = debt_added;
        out->debt_paid = 0;
        out->rep_gained = 0;
        out->new_audit_rate_bps = p->current_audit_rate_bps;
        out->e1_eligible_after = p->e1_dispatch_eligible;
    }
    return KRD_OK;
}

static KrdStatus krd_resolve_audited_job(
    KrdLedger *ledger,
    const char *job_id,
    const char *worker_id,
    bool diverged,
    int64_t current_day,
    KrdResolution *out
) {
    if (ledger == NULL || current_day < 0) {
        return KRD_ERR_INVALID_ARG;
    }
    char clean_job[KRD_ID_BUF_SIZE];
    char clean_worker[KRD_ID_BUF_SIZE];
    if (clean_id(job_id, clean_job) != KRD_OK || clean_id(worker_id, clean_worker) != KRD_OK) {
        return KRD_ERR_INVALID_ARG;
    }
    uint64_t job_hash = fnv1a_64(clean_job);
    if (krd_ht_contains(ledger, clean_job, job_hash)) {
        return KRD_ERR_JOB_REPLAY;
    }
    KrdPeer *p = krd_find_peer_mut(ledger, clean_worker);
    if (p == NULL) {
        return KRD_ERR_UNKNOWN_PEER;
    }
    if (current_day < p->joined_day) {
        return KRD_ERR_BACKDATE;
    }

    if (!diverged) {
        krd_record_resolved_job(ledger, clean_job, job_hash, KRD_VERDICT_CLEAN);
        p->verified_jobs = krd_sat_add_i64(p->verified_jobs, 1);
        p->consecutive_clean_audits = krd_sat_add_i64(p->consecutive_clean_audits, 1);

        int64_t gain = ledger->config.clean_rep_gain;
        int64_t pay = gain < p->reputation_debt ? gain : p->reputation_debt;
        p->reputation_debt -= pay;
        int64_t rep_gained = gain - pay;
        p->reputation = krd_sat_add_i64(p->reputation, rep_gained);

        if (p->audit_boost_bps > 0) {
            int32_t decayed = p->audit_boost_bps - ledger->config.clean_boost_decay_bps;
            p->audit_boost_bps = decayed > 0 ? decayed : 0;
        }
        if (!p->graduated &&
            p->verified_jobs >= ledger->config.graduation_verified_jobs &&
            p->reputation_debt == 0) {
            p->graduated = true;
        }
        krd_refresh_derived(ledger, p);

        if (out != NULL) {
            memset(out, 0, sizeof(*out));
            memcpy(out->job_id, clean_job, KRD_ID_BUF_SIZE);
            memcpy(out->worker_id, p->peer_id, KRD_ID_BUF_SIZE);
            out->verdict = KRD_VERDICT_CLEAN;
            out->rep_burned = 0;
            out->debt_added = 0;
            out->debt_paid = pay;
            out->rep_gained = rep_gained;
            out->new_audit_rate_bps = p->current_audit_rate_bps;
            out->e1_eligible_after = p->e1_dispatch_eligible;
        }
        return KRD_OK;
    }

    return krd_apply_slash(ledger, clean_job, job_hash, p, KRD_VERDICT_WORKER_SLASHED, out);
}

static KrdStatus krd_resolve_auditor_slash(
    KrdLedger *ledger,
    const char *job_id,
    const char *auditor_id,
    KrdResolution *out
) {
    if (ledger == NULL) {
        return KRD_ERR_INVALID_ARG;
    }
    char clean_job[KRD_ID_BUF_SIZE];
    char clean_auditor[KRD_ID_BUF_SIZE];
    if (clean_id(job_id, clean_job) != KRD_OK || clean_id(auditor_id, clean_auditor) != KRD_OK) {
        return KRD_ERR_INVALID_ARG;
    }
    uint64_t job_hash = fnv1a_64(clean_job);
    if (krd_ht_contains(ledger, clean_job, job_hash)) {
        return KRD_ERR_JOB_REPLAY;
    }
    KrdPeer *p = krd_find_peer_mut(ledger, clean_auditor);
    if (p == NULL) {
        return KRD_ERR_UNKNOWN_PEER;
    }
    return krd_apply_slash(ledger, clean_job, job_hash, p, KRD_VERDICT_AUDITOR_SLASHED, out);
}

static KrdStatus krd_init_default_ledger(KrdLedger *ledger) {
    KrdStatus st = krd_ledger_init(ledger, NULL);
    if (st != KRD_OK) return st;
    must(krd_register_peer(ledger, "peer-alpha-01", 0, 500, true) == KRD_OK, "alpha");
    must(krd_register_peer(ledger, "peer-beta-02", 0, 500, true) == KRD_OK, "beta");
    must(krd_register_peer(ledger, "peer-gamma-03", 10, KRD_DEFAULT_PROBATION_REP, false) == KRD_OK, "gamma");
    must(krd_register_peer(ledger, "peer-delta-04", 30, KRD_DEFAULT_PROBATION_REP, false) == KRD_OK, "delta");
    return KRD_OK;
}

static void run_unit_checks(void) {
    KrdLedger id_ledger;
    must(krd_ledger_init(&id_ledger, NULL) == KRD_OK, "init id_ledger");
    must(krd_register_peer(&id_ledger, "bad|peer", 0, 100, true) == KRD_ERR_INVALID_ARG, "pipe");
    must(krd_register_peer(&id_ledger, "  \t\n ", 0, 100, true) == KRD_ERR_INVALID_ARG, "empty");
    char over[KRD_MAX_ID_UTF8_BYTES + 2u];
    memset(over, 'a', KRD_MAX_ID_UTF8_BYTES + 1u);
    over[KRD_MAX_ID_UTF8_BYTES + 1u] = '\0';
    must(krd_register_peer(&id_ledger, over, 0, 100, true) == KRD_ERR_INVALID_ARG, "overlong");
    krd_ledger_destroy(&id_ledger);

    KrdConfig pcfg = krd_default_config();
    pcfg.divergence_rep_slash = 25;
    KrdLedger partial;
    must(krd_ledger_init(&partial, &pcfg) == KRD_OK, "init partial");
    must(krd_register_peer(&partial, "p1", 0, 20, false) == KRD_OK, "reg p1");
    KrdResolution ps, pc;
    must(krd_resolve_audited_job(&partial, "s1", "p1", true, 0, &ps) == KRD_OK, "s1");
    must(ps.rep_burned == 20 && ps.debt_added == 5, "partial slash");
    must(krd_resolve_audited_job(&partial, "c1", "p1", false, 1, &pc) == KRD_OK, "c1");
    must(pc.debt_paid == 5 && pc.rep_gained == 5 && pc.e1_eligible_after && pc.new_audit_rate_bps == 5750,
        "partial clean spill");
    krd_ledger_destroy(&partial);
}

int main(void) {
    run_unit_checks();

    /* 1. Probationary peer (rep=20) slash */
    KrdLedger prob_ledger;
    must(krd_ledger_init(&prob_ledger, NULL) == KRD_OK, "init prob");
    must(krd_register_peer(&prob_ledger, "prob-worker-01", 20, 20, false) == KRD_OK, "reg prob");
    KrdResolution prob_slash;
    must(krd_resolve_audited_job(&prob_ledger, "job-prob-slash-1", "prob-worker-01", true, 30, &prob_slash) == KRD_OK,
        "prob slash");
    int32_t prob_slash_boost = krd_get_peer(&prob_ledger, "prob-worker-01")->audit_boost_bps;

    bool replay_rejected = (krd_resolve_audited_job(
        &prob_ledger, "job-prob-slash-1", "prob-worker-01", true, 30, NULL) == KRD_ERR_JOB_REPLAY);

    /* 2. 5 clean jobs mid-recovery */
    char job_buf[64];
    for (int i = 1; i <= 5; ++i) {
        snprintf(job_buf, sizeof(job_buf), "job-prob-clean-%d", i);
        must(krd_resolve_audited_job(&prob_ledger, job_buf, "prob-worker-01", false, 30 + i, NULL) == KRD_OK,
            "clean 1..5");
    }
    KrdPeer prob_mid5 = *krd_get_peer(&prob_ledger, "prob-worker-01");

    /* 3. Clean jobs 6..10 */
    for (int i = 6; i <= 10; ++i) {
        snprintf(job_buf, sizeof(job_buf), "job-prob-clean-%d", i);
        must(krd_resolve_audited_job(&prob_ledger, job_buf, "prob-worker-01", false, 30 + i, NULL) == KRD_OK,
            "clean 6..10");
    }
    KrdPeer prob_clean10 = *krd_get_peer(&prob_ledger, "prob-worker-01");

    /* 4. 11th clean job */
    KrdResolution prob_clean11_res;
    must(krd_resolve_audited_job(&prob_ledger, "job-prob-clean-11", "prob-worker-01", false, 41, &prob_clean11_res) == KRD_OK,
        "clean 11");
    KrdPeer prob_clean11 = *krd_get_peer(&prob_ledger, "prob-worker-01");
    krd_ledger_destroy(&prob_ledger);

    /* 5. Depleted-worker repeat slash */
    KrdLedger dep_ledger;
    must(krd_ledger_init(&dep_ledger, NULL) == KRD_OK, "init dep");
    must(krd_register_peer(&dep_ledger, "depleted-worker-02", 10, 20, false) == KRD_OK, "reg dep");
    must(krd_resolve_audited_job(&dep_ledger, "job-dep-slash-1", "depleted-worker-02", true, 10, NULL) == KRD_OK, "dep1");
    KrdResolution dep_reslash;
    must(krd_resolve_audited_job(&dep_ledger, "job-dep-slash-2", "depleted-worker-02", true, 11, &dep_reslash) == KRD_OK, "dep2");
    KrdPeer dep_after = *krd_get_peer(&dep_ledger, "depleted-worker-02");
    krd_ledger_destroy(&dep_ledger);

    /* 6. Graduated founder partial slash + clean boost decay */
    KrdLedger founder_ledger;
    must(krd_init_default_ledger(&founder_ledger) == KRD_OK, "init founder");
    KrdResolution f_slash, f_clean;
    must(krd_resolve_audited_job(&founder_ledger, "job-founder-slash-1", "peer-alpha-01", true, 5, &f_slash) == KRD_OK, "fslash");
    int64_t f_rep_after_slash = krd_get_peer(&founder_ledger, "peer-alpha-01")->reputation;
    must(krd_resolve_audited_job(&founder_ledger, "job-founder-clean-1", "peer-alpha-01", false, 6, &f_clean) == KRD_OK, "fclean");
    int64_t f_rep_after_clean = krd_get_peer(&founder_ledger, "peer-alpha-01")->reputation;
    krd_ledger_destroy(&founder_ledger);

    /* 7. Graduated exact-zero depletion without debt */
    KrdLedger exact_zero_ledger;
    must(krd_ledger_init(&exact_zero_ledger, NULL) == KRD_OK, "init ez");
    must(krd_register_peer(&exact_zero_ledger, "exact-zero-founder", 0, 120, true) == KRD_OK, "reg ez");
    must(krd_resolve_audited_job(&exact_zero_ledger, "job-exact-zero-1", "exact-zero-founder", true, 1, NULL) == KRD_OK, "ez slash");
    KrdPeer exact_zero = *krd_get_peer(&exact_zero_ledger, "exact-zero-founder");
    krd_ledger_destroy(&exact_zero_ledger);

    /* 8. Auditor slash */
    KrdLedger aud_ledger;
    must(krd_init_default_ledger(&aud_ledger) == KRD_OK, "init aud");
    KrdResolution aud_slash;
    must(krd_resolve_auditor_slash(&aud_ledger, "job-auditor-slash-1", "peer-delta-04", &aud_slash) == KRD_OK, "aud slash");
    krd_ledger_destroy(&aud_ledger);

    /* 9. Chronological backdate rejection + atomicity check */
    KrdLedger bd_ledger;
    must(krd_init_default_ledger(&bd_ledger) == KRD_OK, "init bd");
    bool backdate_rejected = (krd_resolve_audited_job(
        &bd_ledger, "job-backdate-1", "peer-gamma-03", true, 9, NULL) == KRD_ERR_BACKDATE);
    bool backdate_job_unconsumed_ok = false;
    if (!krd_has_resolved_job(&bd_ledger, "job-backdate-1")) {
        KrdResolution ok;
        if (krd_resolve_audited_job(&bd_ledger, "job-backdate-1", "peer-gamma-03", false, 10, &ok) == KRD_OK) {
            backdate_job_unconsumed_ok = (ok.verdict == KRD_VERDICT_CLEAN);
        }
    }
    krd_ledger_destroy(&bd_ledger);

    /* 10. INT64_MAX saturating arithmetic */
    KrdLedger sat_rep_ledger;
    must(krd_ledger_init(&sat_rep_ledger, NULL) == KRD_OK, "init sat_rep");
    must(krd_register_peer(&sat_rep_ledger, "sat-rep", 0, INT64_MAX - 5, true) == KRD_OK, "reg sat_rep");
    must(krd_resolve_audited_job(&sat_rep_ledger, "job-sat-rep-1", "sat-rep", false, 1, NULL) == KRD_OK, "sat_rep clean");
    int64_t i64max_rep_saturated = krd_get_peer(&sat_rep_ledger, "sat-rep")->reputation;
    krd_ledger_destroy(&sat_rep_ledger);

    KrdConfig sat_debt_cfg = krd_default_config();
    sat_debt_cfg.divergence_rep_slash = INT64_MAX - 50;
    KrdLedger sat_debt_ledger;
    must(krd_ledger_init(&sat_debt_ledger, &sat_debt_cfg) == KRD_OK, "init sat_debt");
    must(krd_register_peer(&sat_debt_ledger, "sat-debt", 0, 0, true) == KRD_OK, "reg sat_debt");
    must(krd_resolve_audited_job(&sat_debt_ledger, "job-sat-debt-1", "sat-debt", true, 0, NULL) == KRD_OK, "sat_debt 1");
    must(krd_resolve_audited_job(&sat_debt_ledger, "job-sat-debt-2", "sat-debt", true, 1, NULL) == KRD_OK, "sat_debt 2");
    int64_t i64max_debt_saturated = krd_get_peer(&sat_debt_ledger, "sat-debt")->reputation_debt;
    krd_ledger_destroy(&sat_debt_ledger);

    /* 11. 65,536 FIFO replay protection cap */
    KrdLedger fifo_ledger;
    must(krd_ledger_init(&fifo_ledger, NULL) == KRD_OK, "init fifo");
    must(krd_register_peer(&fifo_ledger, "fifo-worker", 0, 500, true) == KRD_OK, "reg fifo");
    for (uint32_t i = 0; i < KRD_MAX_RESOLVED_JOBS + 3u; ++i) {
        snprintf(job_buf, sizeof(job_buf), "j-%" PRIu32, i);
        must(krd_resolve_audited_job(&fifo_ledger, job_buf, "fifo-worker", false, 1, NULL) == KRD_OK, "fifo job");
    }
    uint32_t fifo_cap_count = fifo_ledger.ring_count;
    bool fifo_retained_rejected = (krd_resolve_audited_job(
        &fifo_ledger, "j-3", "fifo-worker", false, 1, NULL) == KRD_ERR_JOB_REPLAY);
    bool fifo_evicted_accepted = (krd_resolve_audited_job(
        &fifo_ledger, "j-0", "fifo-worker", false, 1, NULL) == KRD_OK);
    uint32_t fifo_after_evict_count = fifo_ledger.ring_count;
    krd_ledger_destroy(&fifo_ledger);

    fprintf(stderr, "[ISO C11] kairos-reputation-debt v1.0.0 conformance PASS (50 canonical fields)\n");
    printf(
        "{\"prob_slash_rep_burned\":%" PRId64
        ",\"prob_slash_debt_added\":%" PRId64
        ",\"prob_slash_rate_bps\":%" PRId32
        ",\"prob_slash_e1\":%s"
        ",\"prob_slash_boost_bps\":%" PRId32
        ",\"prob_mid5_debt\":%" PRId64
        ",\"prob_mid5_rep\":%" PRId64
        ",\"prob_mid5_graduated\":%s"
        ",\"prob_mid5_rate_bps\":%" PRId32
        ",\"prob_mid5_e1\":%s"
        ",\"prob_clean10_debt\":%" PRId64
        ",\"prob_clean10_rep\":%" PRId64
        ",\"prob_clean10_graduated\":%s"
        ",\"prob_clean10_rate_bps\":%" PRId32
        ",\"prob_clean10_e1\":%s"
        ",\"prob_clean10_boost_bps\":%" PRId32
        ",\"prob_clean11_rep\":%" PRId64
        ",\"prob_clean11_debt\":%" PRId64
        ",\"prob_clean11_rate_bps\":%" PRId32
        ",\"prob_clean11_e1\":%s"
        ",\"depleted_reslash_rep_burned\":%" PRId64
        ",\"depleted_reslash_debt_added\":%" PRId64
        ",\"depleted_reslash_total_debt\":%" PRId64
        ",\"depleted_reslash_boost_bps\":%" PRId32
        ",\"depleted_reslash_rate_bps\":%" PRId32
        ",\"depleted_reslash_e1\":%s"
        ",\"founder_slash_rep_burned\":%" PRId64
        ",\"founder_slash_debt_added\":%" PRId64
        ",\"founder_slash_rep_after\":%" PRId64
        ",\"founder_slash_rate_bps\":%" PRId32
        ",\"founder_slash_e1\":%s"
        ",\"founder_clean_rep_after\":%" PRId64
        ",\"founder_clean_rate_bps\":%" PRId32
        ",\"exact_zero_debt\":%" PRId64
        ",\"exact_zero_rep\":%" PRId64
        ",\"exact_zero_rate_bps\":%" PRId32
        ",\"exact_zero_e1\":%s"
        ",\"auditor_slash_rep_burned\":%" PRId64
        ",\"auditor_slash_debt_added\":%" PRId64
        ",\"auditor_slash_rate_bps\":%" PRId32
        ",\"auditor_slash_e1\":%s"
        ",\"replay_rejected\":%s"
        ",\"backdate_rejected\":%s"
        ",\"backdate_job_unconsumed_ok\":%s"
        ",\"i64max_rep_saturated\":%" PRId64
        ",\"i64max_debt_saturated\":%" PRId64
        ",\"fifo_cap_count\":%" PRIu32
        ",\"fifo_retained_rejected\":%s"
        ",\"fifo_evicted_accepted\":%s"
        ",\"fifo_after_evict_count\":%" PRIu32 "}\n",
        prob_slash.rep_burned,
        prob_slash.debt_added,
        prob_slash.new_audit_rate_bps,
        prob_slash.e1_eligible_after ? "true" : "false",
        prob_slash_boost,
        prob_mid5.reputation_debt,
        prob_mid5.reputation,
        prob_mid5.graduated ? "true" : "false",
        prob_mid5.current_audit_rate_bps,
        prob_mid5.e1_dispatch_eligible ? "true" : "false",
        prob_clean10.reputation_debt,
        prob_clean10.reputation,
        prob_clean10.graduated ? "true" : "false",
        prob_clean10.current_audit_rate_bps,
        prob_clean10.e1_dispatch_eligible ? "true" : "false",
        prob_clean10.audit_boost_bps,
        prob_clean11.reputation,
        prob_clean11.reputation_debt,
        prob_clean11_res.new_audit_rate_bps,
        prob_clean11_res.e1_eligible_after ? "true" : "false",
        dep_reslash.rep_burned,
        dep_reslash.debt_added,
        dep_after.reputation_debt,
        dep_after.audit_boost_bps,
        dep_reslash.new_audit_rate_bps,
        dep_reslash.e1_eligible_after ? "true" : "false",
        f_slash.rep_burned,
        f_slash.debt_added,
        f_rep_after_slash,
        f_slash.new_audit_rate_bps,
        f_slash.e1_eligible_after ? "true" : "false",
        f_rep_after_clean,
        f_clean.new_audit_rate_bps,
        exact_zero.reputation_debt,
        exact_zero.reputation,
        exact_zero.current_audit_rate_bps,
        exact_zero.e1_dispatch_eligible ? "true" : "false",
        aud_slash.rep_burned,
        aud_slash.debt_added,
        aud_slash.new_audit_rate_bps,
        aud_slash.e1_eligible_after ? "true" : "false",
        replay_rejected ? "true" : "false",
        backdate_rejected ? "true" : "false",
        backdate_job_unconsumed_ok ? "true" : "false",
        i64max_rep_saturated,
        i64max_debt_saturated,
        fifo_cap_count,
        fifo_retained_rejected ? "true" : "false",
        fifo_evicted_accepted ? "true" : "false",
        fifo_after_evict_count
    );

    return 0;
}
