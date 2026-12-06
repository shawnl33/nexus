#include "core/functions/orderbook_dir_v2.h"

#include <math.h>
#include <string.h>

static double clamp_abs(double v, double limit) {
    if (v > limit) {
        return limit;
    }
    if (v < -limit) {
        return -limit;
    }
    return v;
}

static double series_at(const yl_var *v, size_t n) {
    double x = 0.0;
    ylv_at(v, n, &x);
    return x;
}

/* 무효 봉: 핵심점수·계산호가방향을 대입하지 않는다. 그 봉 칸은 직전 값이다. */
static void carry_series(tr_obd2_t *s) {
    ylv_push(&s->core_hist, series_at(&s->core_hist, 0));
    ylv_push(&s->dir_hist, series_at(&s->dir_hist, 0));
}

static void reset_counters(tr_obd2_t *s) {
    s->started = false;
    s->quote_no = 0;
    s->cum_total = 0.0;
    s->score = 0.0;
    s->slope3 = 0.0;
    s->state = 0;
    s->validity = TR_VALIDITY_MISSING;
}

static void push_zero_bar(tr_obd2_t *s) {
    ylv_push(&s->core_hist, 0.0);
    ylv_push(&s->dir_hist, 0.0);
}

bool tr_obd2_init(tr_obd2_t *s, double interest_level, double strong_level,
                  bool sign_reverse, bool is_futures) {
    if (s == 0) {
        return false;
    }
    memset(s, 0, sizeof(*s));
    s->interest_level = fmax(fabs(interest_level), 1.0);
    s->strong_level = fmax(fabs(strong_level), s->interest_level);
    s->sign_reverse = sign_reverse;
    s->is_futures = is_futures;
    /* memset 다음에 시계열 저장소를 연결한다 (순서 고정) */
    ylv_init(&s->core_hist, s->core_hist_buf, 5);
    ylv_init(&s->dir_hist, s->dir_hist_buf, 4);
    ylv_clear(&s->core_hist);
    ylv_clear(&s->dir_hist);
    reset_counters(s);
    s->last_day = -1;
    return true;
}

void tr_obd2_eval(tr_obd2_t *s, double bids, double asks, int64_t trading_day) {
    if (s == 0) {
        return;
    }
    bool new_day = trading_day != s->last_day;
    if (new_day) {
        /* 원본 48~62줄: 현재 봉 값만 0. 이전 봉 [n]은 남긴다. */
        reset_counters(s);
        s->last_day = trading_day;
    }

    double total = bids + asks;
    if (total <= 0.0) {
        /* 출력만 0. 같은 날은 직전 값을 이월하고, 날짜가 바뀐 봉은 대입된 0을 넣는다. */
        s->score = 0.0;
        s->slope3 = 0.0;
        s->state = 0;
        s->validity = TR_VALIDITY_MISSING;
        if (new_day) {
            push_zero_bar(s);
        } else {
            carry_series(s);
        }
        return;
    }

    double avg_total;
    if (!s->started) {
        s->started = true;
        s->quote_no = 0;
        s->cum_total = total;
        avg_total = total;
    } else {
        s->quote_no++;
        s->cum_total += total;
        avg_total = s->cum_total / (double)(s->quote_no + 1);
    }

    double diff = s->is_futures ? (bids - asks) : (asks - bids);
    double diff_score = clamp_abs(diff / avg_total * 100.0, 100.0);
    double ratio_score = clamp_abs(diff / total * 100.0, 100.0); /* 원본 클랩프 유지(도달 불가) */
    if (s->sign_reverse) {
        diff_score = -diff_score;
        ratio_score = -ratio_score;
    }
    double core = (diff_score * 60.0 + ratio_score * 40.0) / 100.0;
    ylv_push(&s->core_hist, core);

    /* 방향평균3: 호가번호 2 미만이면 핵심점수 (원본 125~132줄). [n]은 봉 칸 */
    double ma3 = core;
    if (s->quote_no >= 2) {
        ma3 = (series_at(&s->core_hist, 0) + series_at(&s->core_hist, 1) +
               series_at(&s->core_hist, 2)) /
              3.0;
    }
    /* 방향평균5: 호가번호 4 미만이면 방향평균3 (원본 134~141줄) */
    double ma5 = ma3;
    if (s->quote_no >= 4) {
        ma5 = (series_at(&s->core_hist, 0) + series_at(&s->core_hist, 1) +
               series_at(&s->core_hist, 2) + series_at(&s->core_hist, 3) +
               series_at(&s->core_hist, 4)) /
              5.0;
    }

    double dir;
    if (s->quote_no == 0) {
        dir = core; /* 첫 유효 평가 (원본 96줄) */
    } else {
        dir = (core * 60.0 + ma3 * 25.0 + ma5 * 15.0) / 100.0;
    }
    ylv_push(&s->dir_hist, dir);

    double slope3 = 0.0;
    if (s->quote_no >= 3) {
        slope3 = clamp_abs(dir - series_at(&s->dir_hist, 3), 100.0);
    }

    int state = 0;
    if (dir >= s->strong_level) {
        state = 2;
    } else if (dir >= s->interest_level) {
        state = 1;
    } else if (dir <= -s->strong_level) {
        state = -2;
    } else if (dir <= -s->interest_level) {
        state = -1;
    }

    s->score = dir;
    s->slope3 = slope3;
    s->state = state;
    s->validity = TR_VALIDITY_VALID;
}

bool tr_obd2_relink(tr_obd2_t *s) {
    if (s == 0) {
        return false;
    }
    bool ok = ylv_relink(&s->core_hist, s->core_hist_buf);
    return ylv_relink(&s->dir_hist, s->dir_hist_buf) && ok;
}
