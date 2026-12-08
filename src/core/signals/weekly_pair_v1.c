#include "core/signals/weekly_pair_v1.h"

#include "core/backtest/yl_fill.h"
#include "core/functions/fx_session_profile_v2.h"

#include <stdlib.h>
#include <string.h>

#include "core/model/civil_time.h"

/* 승수. 양매수.txt 779·797·802·1074, 양매도.txt 782·800·805·1068. 비용 제외. */
static const double k_mult = 250000.0;

static int32_t int_portion(double v) {
    return (int32_t)v;
}

static int32_t imax(int32_t a, int32_t b) {
    return a > b ? a : b;
}

static int32_t imin(int32_t a, int32_t b) {
    return a < b ? a : b;
}

static int64_t imax64(int64_t a, int64_t b) {
    return a > b ? a : b;
}

static double dmax(double a, double b) {
    return a > b ? a : b;
}

static double dmin(double a, double b) {
    return a < b ? a : b;
}

/* 예스랭귀지 DayOfWeek: 월 1 … 일 7. */
static int yl_dow(int64_t bdate) {
    int year = (int)(bdate / 10000);
    unsigned month = (unsigned)((bdate / 100) % 100);
    unsigned day = (unsigned)(bdate % 100);
    unsigned wd = tr_weekday_from_days(tr_days_from_civil(year, month, day));
    if (wd == 0) {
        return 7;
    }
    return (int)wd;
}

static int d2_1m(const tr_wpair_bar_t *b) {
    return b->d2_compress == 2 && b->d2_interval == 1;
}

static int d2_sync(const tr_wpair_bar_t *b) {
    return b->d2_date == b->sdate && b->d2_time == b->stime && d2_1m(b);
}

static void clear_order(tr_wpair_rt *r) {
    r->order_kind = TR_WPAIR_ORDER_NONE;
    r->order_qty = 0;
    r->order_reason = 0;
    r->order_leg = 0;
    r->order_name = "";
    r->order2_kind = TR_WPAIR_ORDER_NONE;
    r->order2_qty = 0;
    r->order2_reason = 0;
    r->order2_leg = 0;
    r->order2_name = "";
}

static void mark_order(tr_wpair_rt *r, int kind, int32_t qty, int reason, const char *name) {
    r->order_kind = kind;
    r->order_qty = qty;
    r->order_reason = reason;
    r->order_leg = 0;
    r->order_name = name;
    r->order2_kind = TR_WPAIR_ORDER_NONE;
    r->order2_qty = 0;
    r->order2_reason = 0;
    r->order2_leg = 0;
    r->order2_name = "";
}

static void mark_leg(tr_wpair_rt *r, int leg, int kind, int32_t qty, int reason, const char *name) {
    r->order_kind = kind;
    r->order_qty = qty;
    r->order_reason = reason;
    r->order_leg = leg;
    r->order_name = name;
    r->order2_kind = TR_WPAIR_ORDER_NONE;
    r->order2_qty = 0;
    r->order2_reason = 0;
    r->order2_leg = 0;
    r->order2_name = "";
}

static void mark_two(tr_wpair_rt *r, int kind, int32_t qty, int reason, const char *name,
                     int kind2, int32_t qty2, int reason2, const char *name2) {
    r->order_kind = kind;
    r->order_qty = qty;
    r->order_reason = reason;
    r->order_leg = 1;
    r->order_name = name;
    r->order2_kind = kind2;
    r->order2_qty = qty2;
    r->order2_reason = reason2;
    r->order2_leg = 2;
    r->order2_name = name2;
}

static void take_leg_qty(int32_t *pos, int kind, int32_t qty) {
    if (kind == TR_WPAIR_ORDER_ENTRY) {
        *pos = qty;
    } else if (kind == TR_WPAIR_ORDER_EXIT_ALL) {
        *pos = 0;
    } else if (kind == TR_WPAIR_ORDER_EXIT_PART) {
        *pos -= qty;
    }
    if (*pos < 0) {
        *pos = 0;
    }
}

/* 잔량이 있는 다리를 모두 닫는다. 수량이 같으면 주문 하나다. */
static void flatten_legs(tr_wpair_rt *r, int reason, const char *name) {
    if (r->pos_self > 0 && r->pos_opp > 0 && r->pos_self == r->pos_opp) {
        mark_order(r, TR_WPAIR_ORDER_EXIT_ALL, r->pos_self, reason, name);
        return;
    }
    if (r->pos_self > 0 && r->pos_opp > 0) {
        mark_two(r, TR_WPAIR_ORDER_EXIT_ALL, r->pos_self, reason, name,
                 TR_WPAIR_ORDER_EXIT_ALL, r->pos_opp, reason, name);
        return;
    }
    if (r->pos_self > 0) {
        mark_leg(r, 1, TR_WPAIR_ORDER_EXIT_ALL, r->pos_self, reason, name);
        return;
    }
    if (r->pos_opp > 0) {
        mark_leg(r, 2, TR_WPAIR_ORDER_EXIT_ALL, r->pos_opp, reason, name);
    }
}

static const char *path_exit_name(const tr_wpair_rt *r, const char *three, const char *squeeze,
                                  const char *plain) {
    if (r->entry_path == 1) {
        return three;
    }
    if (r->entry_path == 2) {
        return squeeze;
    }
    return plain;
}

static const char *exit_all_name(int reason, int v12) {
    switch (reason) {
    case 1:
        return "합산익절";
    case 2:
        return "합산손절";
    case 3:
        return "시간청산";
    case 4:
        return "날짜변경청산";
    case 9:
        return "만기익절";
    case 10:
        return "잔량익절보호";
    case 11:
        return v12 ? "만기익절2차최종" : "만기잔량익절";
    case 12:
        return "만기잔량손실청산";
    case 14:
        return v12 ? "2차추적청산" : "만기2차추적청산";
    case 16:
        return "잔량1차절반손절";
    case 18:
        return "익절후압축손실청산";
    case 26:
        return "합산30후10미만전량";
    case 27:
        return "일차후10분수익보호";
    case 28:
        return "일차후전체최소이익보호";
    case 30:
        return "전체10후최소3보호";
    case 31:
        return "주도잔량진입가보호";
    default:
        return "기타청산";
    }
}

static void reset_day(tr_wpair_rt *r) {
    /* 양매수.txt 722~757. 청산사유·신호봉·진입대기는 여기서 지우지 않는다. */
    r->entry_fut_bar = -1;
    r->entry_fut_date = 0;
    r->entry_elapsed = 0;
    r->trail_active = 0;
    r->trail_target = 0;
    r->trail_peak = 0;
    r->trail_protect = 0;
    r->low_done = 0;
    r->low_pending = 0;
    r->low_qty = 0;
    r->low_prev_qty = 0;
    r->book_qty = 0;
    r->book_realized = 0;
    r->book_unreal = 0;
    r->book_total = 0;
    r->book_total_pct = 0;
    r->book_principal = 0;
    r->used_today = 0;
    r->first_done = 0;
    r->first_pending = 0;
    r->first_qty = 0;
    r->first_prev_qty = 0;
    r->first_reason = 0;
    r->first_fut_bar = -1;
    r->first_fut_date = 0;
    r->resid_elapsed = 0;
    r->ratio_dipped = 0;
    r->first_basis_pct = 0;
    r->holding = 0;
    r->exit_req = 0;
    r->model_valid = 0;
    r->self_qty = 0;
    r->opp_qty = 0;
    r->model_notional = 0;
    r->self_first = 0;
    r->opp_first = 0;
    r->self_entry = 0;
    r->opp_entry = 0;
    r->open_target_min = -1;
    r->rec_meet = 0;
    r->rec_bar = -1;
    r->rec_fire_bar = -1;
    r->rec_total = 0;
    r->rec_loss = 0;
    r->rec_cur_loss = 0;
    r->rec_date = 0;
}

static void apply_fill(tr_wpair_rt *r, int side) {
    if (r->order_kind == TR_WPAIR_ORDER_NONE && r->order2_kind == TR_WPAIR_ORDER_NONE) {
        return;
    }
    if (r->order_leg == 0 && r->order2_kind == TR_WPAIR_ORDER_NONE) {
        if (r->order_kind == TR_WPAIR_ORDER_ENTRY) {
            r->market_position = side;
            r->contracts = r->order_qty;
            r->pos_self = r->order_qty;
            r->pos_opp = r->order_qty;
        } else if (r->order_kind == TR_WPAIR_ORDER_EXIT_PART) {
            r->contracts -= r->order_qty;
            if (r->contracts <= 0) {
                r->contracts = 0;
                r->market_position = 0;
                r->entry_path = 0;
            }
            r->pos_self = r->contracts;
            r->pos_opp = r->contracts;
        } else if (r->order_kind == TR_WPAIR_ORDER_EXIT_ALL) {
            r->contracts = 0;
            r->market_position = 0;
            r->entry_path = 0;
            r->pos_self = 0;
            r->pos_opp = 0;
        }
        clear_order(r);
        return;
    }
    if (r->order_kind != TR_WPAIR_ORDER_NONE) {
        if (r->order_leg == 1) {
            take_leg_qty(&r->pos_self, r->order_kind, r->order_qty);
        } else if (r->order_leg == 2) {
            take_leg_qty(&r->pos_opp, r->order_kind, r->order_qty);
        }
    }
    if (r->order2_kind != TR_WPAIR_ORDER_NONE) {
        if (r->order2_leg == 1) {
            take_leg_qty(&r->pos_self, r->order2_kind, r->order2_qty);
        } else if (r->order2_leg == 2) {
            take_leg_qty(&r->pos_opp, r->order2_kind, r->order2_qty);
        }
    }
    if (r->order_kind == TR_WPAIR_ORDER_ENTRY || r->order2_kind == TR_WPAIR_ORDER_ENTRY) {
        r->market_position = side;
    }
    if (r->pos_self <= 0 && r->pos_opp <= 0) {
        r->pos_self = 0;
        r->pos_opp = 0;
        r->contracts = 0;
        r->market_position = 0;
        r->entry_path = 0;
    } else {
        r->contracts = r->pos_self;
    }
    clear_order(r);
}

static int minute_of(int64_t hhmmss) {
    int64_t hour = hhmmss / 10000;
    int64_t minute = (hhmmss / 100) % 100;
    return (int)(hour * 60 + minute);
}

/* V16: 잔량 30% 버림. 2개 이상이면 최소 1, 마지막 1개는 남긴다. 7→2, 3→1, 2→1. */
static int32_t floor_pct30(int32_t qty) {
    int32_t cut;
    if (qty < 2) {
        return 0;
    }
    cut = (int32_t)((double)qty * 0.3);
    if (cut < 1) {
        cut = 1;
    }
    if (cut > qty - 1) {
        cut = qty - 1;
    }
    return cut;
}

static void v9_reset(tr_wpair_rt *r, int32_t qty, int minute, int64_t date) {
    memset(r->v9_p, 0, sizeof(r->v9_p));
    memset(r->v9_m, 0, sizeof(r->v9_m));
    r->v9_saw10 = 0;
    r->v9_early_done = 0;
    r->v9_book_done = 0;
    r->v9_time_done = 0;
    r->v9_saw_m10 = 0;
    r->v9_follow_done = 0;
    r->v9_follow_min = -1;
    r->v9_follow_date = 0;
    r->v9_prev_qty = qty;
    r->v9_lead = 0;
    r->v9_book_with = 0;
    r->v9_book_flip = 0;
    r->v9_book_min = -1;
    r->v9_book_date = 0;
    r->v9_full_cut = 0;
    r->v9_recovering = 0;
    r->v9_full_qty = qty;
    r->v9_entry_min = minute;
    r->v9_entry_date = date;
    r->v9_peak = 0.0;
    r->v9_peak_min = -1;
    r->v9_trough = 0.0;
    r->v9_recover_high = 0.0;
    r->v9_obs = 0;
    r->v9_loss = 0;
    r->v9_hist_n = 0;
    r->v9_last_bar = -1;
    r->v9_hist_date = 0;
    r->v16_stop_run = 0;
    r->v16_stop_prev = 0;
    r->v16_saw30 = 0;
    r->pre10 = 0;
    r->v16_single = 0;
    r->v16_single_bar = -1;
    r->v16_half = 0.0;
    r->v16_guard_min = -1;
    r->v16_guard_date = 0;
    r->v16_guard_peak = 0.0;
    r->v16_guard_line = 0.0;
    r->v16_guard_line_prev = 0.0;
    r->v16_guard_run = 0;
    r->v16_guard_run_prev = 0;
    r->v16_guard_seen = -1;
    r->v16_guard_allow = 0;
    r->v16_sig_bar = -1;
}

/* 이전 유효봉을 [1]..[5]에 둔 뒤 이번 합산수익률을 기록한다. */
static void v9_observe(tr_wpair_rt *r, const tr_wpair_bar_t *b, double pct) {
    int minute = minute_of(b->stime);
    int i;
    if (r->v9_last_bar >= 0 && b->sdate == r->v9_hist_date && b->d2_day_index == r->v9_last_bar + 1) {
        for (i = 5; i >= 1; i--) {
            r->v9_p[i] = r->v9_p[i - 1];
            r->v9_m[i] = r->v9_m[i - 1];
        }
        if (r->v9_hist_n < 5) {
            r->v9_hist_n++;
        }
    } else if (r->v9_last_bar >= 0 && b->d2_day_index != r->v9_last_bar) {
        r->v9_hist_n = 0;
    }
    r->v9_p[0] = pct;
    r->v9_m[0] = minute;
    r->v9_last_bar = b->d2_day_index;
    r->v9_hist_date = b->sdate;
    if (pct > r->v9_peak) {
        r->v9_peak = pct;
        r->v9_peak_min = minute;
    }
    if (!r->first_done && pct >= 10.0) {
        r->v9_saw10 = 1;
    }
    if (pct <= -10.0) {
        r->v9_saw_m10 = 1;
    }
    r->v9_obs++;
    if (pct < 0.0) {
        r->v9_loss++;
    }
    if (pct < r->v9_trough) {
        r->v9_trough = pct;
        r->v9_recover_high = pct;
        r->v9_recovering = 0;
    } else if (r->v9_trough < 0.0) {
        if (!r->v9_recovering && pct - r->v9_trough >= 5.0) {
            r->v9_recovering = 1;
            r->v9_recover_high = pct;
        }
        if (r->v9_recovering) {
            r->v9_recover_high = dmax(r->v9_recover_high, pct);
        }
    }
    if (r->v9_book_min < 0 && pct > 10.0) {
        r->v9_book_min = minute;
        r->v9_book_date = b->sdate;
        if (b->close > r->rec_meet && b->close > b->d3_close) {
            r->v9_lead = 1;
        } else if (b->d3_close > r->rec_meet && b->d3_close > b->close) {
            r->v9_lead = -1;
        }
    }
    if (r->v9_book_min >= 0 && r->v9_book_date == b->sdate && b->book_valid) {
        if ((r->v9_lead == 1 && b->book_score > 0.0) || (r->v9_lead == -1 && b->book_score < 0.0)) {
            r->v9_book_with = 1;
            r->v9_book_flip = 0;
        }
        if (r->v9_book_with &&
            ((r->v9_lead == 1 && b->book_score < 0.0) || (r->v9_lead == -1 && b->book_score > 0.0))) {
            r->v9_book_flip = 1;
        }
    }
}

static double meet_px(const tr_wpair_config_t *cfg, const tr_wpair_bar_t *b) {
    if (cfg->meet_mode == 1) {
        return (dmax(b->low, b->d3_low) + dmin(b->high, b->d3_high)) / 2.0;
    }
    return (b->close + b->d3_close) / 2.0;
}

/* V14 양매수 첫 진입. 30봉 미만 종가간격 15%, 만남가격 2.1 이상,
 * 45봉까지 4.0 이상은 종가간격이 15% 미만일 때만.
 * 전 구간은 만남가격 3 미만이면 간격 25% 미만, 3 이상이면 20% 미만. */
static int long_entry_px_ok(const tr_wpair_config_t *cfg, const tr_wpair_bar_t *b) {
    double sum;
    double gap;
    double px;
    if (!(b->close > 0.0) || !(b->d3_close > 0.0)) {
        return 0;
    }
    sum = b->close + b->d3_close;
    gap = b->close - b->d3_close;
    if (gap < 0.0) {
        gap = -gap;
    }
    if (b->d2_day_index < 30 && gap > sum * 0.075) {
        return 0;
    }
    px = (b->close + b->d3_close) / 2.0;
    if (cfg->meet_mode == 1) {
        px = (dmax(b->low, b->d3_low) + dmin(b->high, b->d3_high)) / 2.0;
    }
    if (!(px >= 2.1) || !(px < 5.0)) {
        return 0;
    }
    if (b->d2_day_index <= 45 && !(px < 4.0) && !(gap < sum * 0.075)) {
        return 0;
    }
    /* 90봉 전: 전일 종가가 없으면 막고, 갭 1% 이상이면서 만남가격 2.3 미만도 막는다. */
    if (b->d2_day_index < 90) {
        double rate;
        if (!b->d2_has_gap || !(b->d2_prev_close > 0.0) || !(b->d2_day_open > 0.0)) {
            return 0;
        }
        rate = b->d2_day_open - b->d2_prev_close;
        if (rate < 0.0) {
            rate = -rate;
        }
        rate = rate / b->d2_prev_close * 100.0;
        if (rate >= 1.0 && px < 2.3) {
            return 0;
        }
    }
    /* V11: 절대갭 2% 이상이면 공통만남가격은 [2.15, 4.2). 자료가 없으면 4.2 이상도 보류. */
    {
        double rate = 0.0;
        int have = 0;
        if (b->d2_has_gap && b->d2_prev_close > 0.0 && b->d2_day_open > 0.0) {
            rate = b->d2_day_open - b->d2_prev_close;
            if (rate < 0.0) {
                rate = -rate;
            }
            rate = rate / b->d2_prev_close * 100.0;
            have = 1;
        }
        if (have && rate >= 2.0 && px < 2.15) {
            return 0;
        }
        if (!(px < 4.2) && (!have || rate >= 2.0)) {
            return 0;
        }
    }
    if (px < 3.0) {
        if (!(gap < sum * 0.125)) {
            return 0;
        }
    } else if (!(gap < sum * 0.10)) {
        return 0;
    }
    return 1;
}

/* 양매수 V12 2391~2423. 오전 60 이하는 삼선 상한만, 60 초과는 가격비율 100 미만이 더 필요하다.
 * 오후는 오전 고가가 20을 넘은 적이 있으면 70 이하, 없으면 오후 상한 이하. */
static int v12_three_ok(const tr_wpair_config_t *cfg, const tr_wpair_bar_t *b, int morn_high) {
    double applied;
    if (!(b->d2_date == b->sdate && d2_1m(b) && b->three_ready == 1 && b->three_peak > 0.0)) {
        return 0;
    }
    if (b->d2_day_index < imax(0, cfg->afternoon_switch_bar)) {
        int under;
        applied = dmin(70.0, cfg->morning_three_max);
        under = b->three_ratio < applied;
        if (b->three_ratio <= 60.0) {
            return under;
        }
        return under && b->d2_time == b->stime && b->calc_ready == 1 && b->break_ready == 1 &&
               b->two_max > 0.0 && b->price_ratio < 100.0;
    }
    applied = morn_high ? 70.0 : dmin(50.0, cfg->afternoon_three_max);
    return b->three_ratio <= applied;
}

static int ranges_meet(const tr_wpair_config_t *cfg, const tr_wpair_bar_t *b);

/* 폭비율 50 미만이 이어진 구간에서, 45분 뒤 6회째 이후의 새 만남이고 직전 만남에서 15분이 지났으면 1.
 * 같은 봉을 다시 계산해도 직전 봉의 횟수에서 시작한다. */
static int v22_compress_entry(tr_wpair_rt *r, const tr_wpair_config_t *cfg, const tr_wpair_bar_t *b,
                              int *long_entry) {
    int minute = minute_of(b->d2_time);
    int ok = b->sq_ready && d2_1m(b) && b->d2_date == b->sdate && b->d2_time == b->stime &&
             b->sq_ratio >= 0.0 && b->sq_ratio < 50.0;
    int prev_ok = r->v22_ok;
    int64_t prev_date = r->v22_date;
    int prev_minute = r->v22_minute;
    int32_t prev_day = r->v22_day;
    int session_reset = b->d2_date != prev_date || b->d2_day_index < prev_day ||
                        (b->d2_day_index == 0 && prev_day != 0);
    int cont = prev_ok && ok && !session_reset && minute == prev_minute + 1 &&
               b->d2_day_index == prev_day + 1;
    int start = -1;
    int count = 0;
    int prev_meet = 0;
    int last = -1;
    int gap = -1;
    int cur_meet = 0;
    int new_meet = 0;
    int prices = b->compress == 2 && b->interval == 1 && b->d3_compress == 2 && b->d3_interval == 1 &&
                 b->sdate == b->d3_date && b->stime == b->d3_time &&
                 (b->d3_bdate == 0 || b->d3_bdate == b->bdate) && b->close > 0.0 && b->d3_close > 0.0;
    int long_open = -1;
    int long_sq = -1;
    int long_ok = 0;
    if (ok) {
        start = minute;
        if (cont) {
            start = r->v22_start;
            count = r->v22_count;
            prev_meet = r->v22_prev_meet;
            last = r->v22_last;
        }
        if (last >= 0) {
            gap = minute - last;
        }
        if (prices) {
            cur_meet = ranges_meet(cfg, b);
            new_meet = cur_meet && !prev_meet;
            if (new_meet) {
                count += 1;
                last = minute;
            }
            prev_meet = cur_meet;
        }
    }
    if (session_reset) {
        if (b->d2_day_index == 0) {
            long_open = minute;
        }
    } else {
        long_open = r->v22_long_open;
    }
    if (b->sq_ready && b->sq_ratio >= 0.0 && b->sq_ratio < 50.0) {
        long_sq = minute;
        if (!session_reset && b->d2_date == prev_date && minute == prev_minute + 1 &&
            b->d2_day_index == prev_day + 1 && r->v22_long_sq >= 0) {
            long_sq = r->v22_long_sq;
        }
    }
    long_ok = long_open >= 0 && minute - long_open >= 120 && long_sq >= 0 && minute - long_sq >= 30 &&
              b->sq_ready && d2_1m(b) && b->d2_date == b->sdate && b->d2_time == b->stime &&
              b->sq_ratio >= 0.0 && b->sq_ratio < 50.0 && b->three_ready == 1 && b->three_peak > 0.0 &&
              b->three_ratio >= 0.0 && b->three_ratio < 15.0 && b->break_ready == 1 && b->two_max > 0.0 &&
              b->price_ratio >= 0.0 && b->price_ratio < 50.0;
    r->v22_ok = ok;
    r->v22_date = b->d2_date;
    r->v22_minute = minute;
    r->v22_day = b->d2_day_index;
    r->v22_start = start;
    r->v22_count = count;
    r->v22_prev_meet = prev_meet;
    r->v22_last = last;
    r->v22_long_open = long_open;
    r->v22_long_sq = long_sq;
    r->v22_gap = ok ? gap : -1;
    if (long_entry != 0) {
        *long_entry = long_ok;
    }
    return b->d2_day_index >= 60 && ok && start >= 0 && minute - start >= 45 && count >= 6 && new_meet &&
           gap >= 15 && b->three_ready == 1 && b->three_peak > 0.0 && b->three_ratio < 100.0;
}

/* 콜풋만남횟수. 허용오차 없는 고저 겹침. 집계방식 1은 재만남, 2는 겹친 분마다. */
static void meet_display_step(tr_wpair_rt *r, const tr_wpair_config_t *cfg, const tr_wpair_bar_t *b) {
    int new_day = r->meet_inited == 0 || b->bdate != r->meet_bdate;
    int data_ok = b->compress == 2 && b->interval == 1 && b->d3_compress == 2 && b->d3_interval == 1 &&
                  b->sdate == b->d3_date && b->stime == b->d3_time &&
                  (b->d3_bdate == 0 || b->d3_bdate == b->bdate) && b->close > 0.0 && b->d3_close > 0.0 &&
                  b->high >= b->low && b->d3_high >= b->d3_low && b->low > 0.0 && b->d3_low > 0.0;
    int sq_data = b->sq_ready && d2_1m(b) && b->d2_date == b->sdate && b->d2_time == b->stime;
    int squeezed = sq_data && b->sq_ratio >= 0.0 && b->sq_ratio < 50.0;
    int mode = cfg->meet_count_mode == 2 ? 2 : 1;
    int meet = 0;
    int add = 0;
    int hot = 0;
    if (new_day) {
        r->meet_day = 0;
        r->meet_sq = 0;
        r->meet_prev = 0;
        r->meet_prev_sq = 0;
        r->meet_bdate = b->bdate;
        r->meet_inited = 1;
    }
    if (data_ok) {
        double diff = b->close - b->d3_close;
        meet = dmax(b->low, b->d3_low) <= dmin(b->high, b->d3_high);
        add = meet && (mode == 2 || !r->meet_prev);
        if (add) {
            r->meet_day += 1;
        }
        if (diff < 0.0) {
            diff = -diff;
        }
        hot = diff > (b->close + b->d3_close) * 0.10;
    }
    if (sq_data) {
        if (squeezed) {
            if (!r->meet_prev_sq) {
                r->meet_sq = 0;
            }
            if (data_ok && meet && (mode == 2 || !r->meet_prev || !r->meet_prev_sq)) {
                r->meet_sq += 1;
            }
        } else {
            r->meet_sq = 0;
        }
        r->meet_prev_sq = squeezed;
    }
    if (data_ok) {
        r->meet_prev = meet;
    }
    r->meet_add = add;
    r->meet_hot = data_ok && hot;
    r->meet_show_day = data_ok && r->meet_day > 0;
    r->meet_show_sq = data_ok && sq_data && squeezed && r->meet_sq > 0;
    r->disp_three = b->three_ready == 1 && b->three_peak > 0.0;
    r->disp_three_ratio = b->three_ratio;
    r->disp_break = b->break_ready == 1 && b->two_max > 0.0 && b->price_ratio < 90.0;
    r->disp_break_ratio = b->price_ratio;
    r->disp_sq_bars = b->sq_bars;
    r->disp_sq_near = b->sq_near;
}

static int ranges_meet(const tr_wpair_config_t *cfg, const tr_wpair_bar_t *b) {
    double tol = dmax(0.0, cfg->tolerance);
    if (cfg->meet_mode == 1) {
        return dmax(b->low, b->d3_low) <= dmin(b->high, b->d3_high) + tol;
    }
    if (cfg->meet_mode == 2) {
        return b->close - tol <= b->d3_close && b->close + tol >= b->d3_close;
    }
    return 0;
}

/* 월·목 또는 만기당일지정은 5%, 수·금은 3.5%. 그 요일은 신호 수익률의 절반. */
static double half_stop_width(double basis_pct, int64_t bdate, int expiry_override) {
    double width = basis_pct * 0.5;
    int dow = yl_dow(bdate);
    if (expiry_override || dow == 1 || dow == 4) {
        return dmin(width, 5.0);
    }
    if (dow == 3 || dow == 5) {
        return dmin(width, 3.5);
    }
    return width;
}

static void v16_arm_guard(tr_wpair_rt *r, const tr_wpair_bar_t *b, double pct, double width) {
    r->v16_half = width;
    r->v16_guard_min = minute_of(b->stime);
    r->v16_guard_date = b->sdate;
    r->v16_guard_peak = pct;
    r->v16_guard_line = 0.0;
    r->v16_guard_line_prev = 0.0;
    r->v16_guard_run = 0;
    r->v16_guard_run_prev = 0;
    r->v16_guard_seen = -1;
    r->v16_guard_allow = 0;
}

/* 직전 완료봉만 센다. 최고 10/15/20 → 보호 3/7/10. 같은 보호선으로 2봉. */
static void v16_guard_see(tr_wpair_rt *r, const tr_wpair_bar_t *b) {
    int minute = minute_of(b->stime);
    r->v16_guard_allow = 0;
    if (r->v16_guard_min < 0 || r->v16_guard_date != b->sdate) {
        return;
    }
    if (!r->first_done && !r->v16_single) {
        return;
    }
    r->v16_guard_run = 0;
    if (r->v9_hist_n >= 1 && minute - r->v9_m[1] == 1) {
        double prev = r->v9_p[1];
        double line = 0.0;
        r->v16_guard_peak = dmax(r->v16_guard_peak, prev);
        if (r->v16_guard_peak >= 20.0) {
            line = 10.0;
        } else if (r->v16_guard_peak >= 15.0) {
            line = 7.0;
        } else if (r->v16_guard_peak >= 10.0) {
            line = 3.0;
        }
        r->v16_guard_line = line;
        if (r->v9_m[1] - r->v16_guard_min >= 10 && line > 0.0 && prev <= line) {
            r->v16_guard_run = 1;
            if (r->v16_guard_seen == r->v9_m[1] - 1 && r->v16_guard_line_prev == line) {
                r->v16_guard_run = r->v16_guard_run_prev + 1;
            }
        }
        r->v16_guard_seen = r->v9_m[1];
        r->v16_guard_allow = r->v16_guard_run >= 2;
    } else {
        r->v16_guard_seen = -1;
    }
    r->v16_guard_run_prev = r->v16_guard_run;
    r->v16_guard_line_prev = r->v16_guard_line;
}

static void gap_store(double *px, int32_t *mins, int *n, int minute, double price) {
    int i;
    if (!(price > 0.0)) {
        return;
    }
    if (*n > 0 && mins[0] == minute) {
        px[0] = price;
        return;
    }
    for (i = 59; i >= 1; i--) {
        px[i] = px[i - 1];
        mins[i] = mins[i - 1];
    }
    px[0] = price;
    mins[0] = minute;
    if (*n < 60) {
        (*n)++;
    }
}

static int gap_find(const double *px, const int32_t *mins, int n, int minute, double *out) {
    int i;
    for (i = 0; i < n; i++) {
        if (mins[i] == minute && px[i] > 0.0) {
            *out = px[i];
            return 1;
        }
    }
    return 0;
}

/* 현재 봉이 양쪽 1분으로 맞을 때만 허용을 판단한다.
 * t~t-14의 15분 수익률 차이 중 계산되는 값의 최대가 150 미만이면 진입한다.
 * 가격이 없는 분은 건너뛰고, 표본이 없어도 그것만으로 막지 않는다. */
static void gap_push(tr_wpair_rt *r, const tr_wpair_bar_t *b) {
    int minute = minute_of(b->stime);
    int aligned = b->compress == 2 && b->interval == 1 && b->d3_compress == 2 && b->d3_interval == 1 &&
                  b->d3_date == b->sdate && b->d3_time == b->stime && b->close > 0.0 && b->d3_close > 0.0;
    int k;
    double worst = 0.0;
    if (r->gap_nc > 0 && (b->sdate != r->gap_sdate || b->bdate != r->gap_bdate)) {
        r->gap_nc = 0;
        r->gap_np = 0;
    }
    r->gap_sdate = b->sdate;
    r->gap_bdate = b->bdate;
    if (b->compress == 2 && b->interval == 1) {
        gap_store(r->gap_c, r->gap_c_min, &r->gap_nc, minute, b->close);
    }
    if (b->d3_compress == 2 && b->d3_interval == 1 && b->d3_date == b->sdate && b->d3_close > 0.0) {
        gap_store(r->gap_p, r->gap_p_min, &r->gap_np, minute_of(b->d3_time), b->d3_close);
    }
    r->gap_entry = 0;
    r->gap_left = 0;
    if (!aligned) {
        return;
    }
    for (k = 0; k < 15; k++) {
        double self_now = 0.0;
        double self_base = 0.0;
        double opp_now = 0.0;
        double opp_base = 0.0;
        int target = minute - k;
        int base = target - 15;
        double self_ret;
        double opp_ret;
        double diff;
        if (!gap_find(r->gap_c, r->gap_c_min, r->gap_nc, target, &self_now) ||
            !gap_find(r->gap_c, r->gap_c_min, r->gap_nc, base, &self_base) ||
            !gap_find(r->gap_p, r->gap_p_min, r->gap_np, target, &opp_now) ||
            !gap_find(r->gap_p, r->gap_p_min, r->gap_np, base, &opp_base) ||
            !(self_base > 0.0) || !(opp_base > 0.0)) {
            continue;
        }
        self_ret = (self_now / self_base - 1.0) * 100.0;
        opp_ret = (opp_now / opp_base - 1.0) * 100.0;
        diff = self_ret - opp_ret;
        if (diff < 0.0) {
            diff = -diff;
        }
        if (diff >= 150.0) {
            int remain = 15 - k;
            if (remain > r->gap_left) {
                r->gap_left = remain;
            }
        }
        if (diff > worst) {
            worst = diff;
        }
    }
    r->gap_entry = worst < 150.0;
}

void tr_wpair_note_px(tr_wpair_t *st, int64_t sdate, int64_t bdate, int64_t hhmmss,
                      double self_px, double opp_px) {
    tr_wpair_rt *r;
    int minute;
    if (st == 0) {
        return;
    }
    r = &st->now;
    minute = minute_of(hhmmss);
    if ((r->gap_nc > 0 || r->gap_np > 0) && (sdate != r->gap_sdate || bdate != r->gap_bdate)) {
        r->gap_nc = 0;
        r->gap_np = 0;
    }
    r->gap_sdate = sdate;
    r->gap_bdate = bdate;
    if (self_px > 0.0) {
        gap_store(r->gap_c, r->gap_c_min, &r->gap_nc, minute, self_px);
    }
    if (opp_px > 0.0) {
        gap_store(r->gap_p, r->gap_p_min, &r->gap_np, minute, opp_px);
    }
}

static void v20_reset(tr_wpair_rt *r) {
    r->v20_realized_self = 0.0;
    r->v20_realized_opp = 0.0;
    r->v20_book = 0.0;
    r->v20_realized_pct = 0.0;
    r->v20_mtm_pct = 0.0;
    r->v20_book_ok = 0;
    r->v20_profit = 0;
    r->v20_solo_on = 0;
    r->v20_solo_high = 0.0;
    r->v20_floor = 0.0;
    r->v20_flat = 0;
    r->v20_opp_wait = 0;
    r->v20_pre_exit = 0;
    r->v20_lead = 0;
    r->v20_lead_part = 0;
    r->v20_lead_peak = 0.0;
    r->v20_trail_fire = 0;
    r->v21_goal15 = 0;
    r->v21_entry_sq = 0;
    r->v21_entry_tight = 0;
    r->v21_broke20 = 0;
    r->v21_arm20 = 0;
    r->v21_arm15 = 0;
    r->v21_cross_done = 0;
    r->v21_candidate = 0;
    r->v21_blue_ok = 0;
    r->v21_blue = 0.0;
    r->v21_had = 0;
    r->v21_guard_on = 0;
    r->v21_guard = 0.0;
    r->v21_trail_on = 0;
    r->v21_trail = 0.0;
    r->v21_ring_n = 0;
    r->v20_asym = 0;
    r->v20_self_loser = 0;
    r->v20_opp_loser = 0;
    r->v20_opp_cut = 0;
    r->protect_line = 0.0;
    r->protect_on = 0;
}

static double v20_min_floor(const tr_wpair_config_t *cfg) {
    return dmax(0.1, cfg->book_floor);
}

static double v20_lead_floor(const tr_wpair_config_t *cfg) {
    return dmax(0.0, cfg->lead_floor);
}

static int v21_dow_expiry(int64_t ymd) {
    int dow;
    if (ymd <= 0) {
        return 0;
    }
    dow = yl_dow(ymd);
    return dow == 1 || dow == 4;
}

/* 월·목은 차트 영업일 또는 반대 다리 영업일. 만기당일지정은 그 자체로 만기다. */
static int v21_expiry_day(const tr_wpair_config_t *cfg, const tr_wpair_bar_t *b) {
    return cfg->expiry_override == 1 || v21_dow_expiry(b->bdate) || v21_dow_expiry(b->d3_bdate);
}

static int32_t v21_half(int32_t qty, int loser) {
    if (qty <= 0) {
        return 0;
    }
    if (loser) {
        return int_portion(((double)qty + 1.0) * 0.5);
    }
    return int_portion((double)qty * 0.5);
}

static void v21_weights(tr_wpair_rt *r, const tr_wpair_config_t *cfg, const tr_wpair_bar_t *b,
                        int *ok, double *call_w, double *put_w) {
    int period = cfg->state_bars > 1 ? cfg->state_bars : 15;
    double ignore = cfg->state_ignore < 0.0 ? -cfg->state_ignore : cfg->state_ignore;
    int minute = minute_of(b->stime);
    int synced = b->compress == 2 && b->interval == 1 && b->d3_compress == 2 && b->d3_interval == 1 &&
                 b->d3_date == b->sdate && b->d3_time == b->stime && b->close > 0.0 && b->d3_close > 0.0;
    int up = 0;
    int down = 0;
    int call_n = 0;
    int put_n = 0;
    int valid;
    int i;
    *ok = 0;
    *call_w = 0.0;
    *put_w = 0.0;
    if (period > 63) {
        period = 63;
    }
    if (!synced || b->sdate != r->v21_ring_date) {
        r->v21_ring_n = 0;
        r->v21_ring_date = b->sdate;
    }
    if (!synced) {
        return;
    }
    if (r->v21_ring_n > 0 && minute != r->v21_ring_min[r->v21_ring_n - 1] + 1) {
        r->v21_ring_n = 0;
    }
    if (r->v21_ring_n == 64) {
        memmove(r->v21_ring_min, r->v21_ring_min + 1, 63 * sizeof(r->v21_ring_min[0]));
        memmove(r->v21_ring_c, r->v21_ring_c + 1, 63 * sizeof(r->v21_ring_c[0]));
        memmove(r->v21_ring_p, r->v21_ring_p + 1, 63 * sizeof(r->v21_ring_p[0]));
        r->v21_ring_n = 63;
    }
    r->v21_ring_min[r->v21_ring_n] = minute;
    r->v21_ring_c[r->v21_ring_n] = b->close;
    r->v21_ring_p[r->v21_ring_n] = b->d3_close;
    r->v21_ring_n++;
    if (r->v21_ring_n < period + 1) {
        return;
    }
    for (i = 0; i < period; i++) {
        int newer = r->v21_ring_n - 1 - i;
        double call_chg = (r->v21_ring_c[newer] / r->v21_ring_c[newer - 1] - 1.0) * 100.0;
        double put_chg = (r->v21_ring_p[newer] / r->v21_ring_p[newer - 1] - 1.0) * 100.0;
        if (call_chg > ignore && put_chg > ignore) {
            up++;
        } else if (call_chg < -ignore && put_chg < -ignore) {
            down++;
        } else if (call_chg > ignore && put_chg < -ignore) {
            call_n++;
        } else if (call_chg < -ignore && put_chg > ignore) {
            put_n++;
        }
    }
    valid = up + down + call_n + put_n;
    if (valid <= 0) {
        return;
    }
    *ok = 1;
    *call_w = (double)call_n / (double)valid * 100.0;
    *put_w = (double)put_n / (double)valid * 100.0;
}

static void v21_watch_compress(tr_wpair_rt *r, const tr_wpair_bar_t *b, int since_entry) {
    if (r->v21_goal15 || r->first_done || r->first_pending || r->v16_single) {
        return;
    }
    if (!d2_sync(b) || b->sq_ready != 1) {
        return;
    }
    if (!r->v21_entry_sq && since_entry == 0) {
        r->v21_entry_sq = 1;
        r->v21_entry_tight = b->sq_ratio >= 0.0 && b->sq_ratio < 50.0;
    }
    if (r->v21_entry_tight && since_entry >= 0 && since_entry < 30 && b->sq_ratio >= 50.0) {
        r->v21_goal15 = 1;
    }
}

static int v21_first_hit(const tr_wpair_rt *r, const tr_wpair_config_t *cfg, const tr_wpair_bar_t *b,
                         int second_time_valid, int since_entry) {
    const double goal = r->v21_goal15 ? (cfg->ruleset == TR_WPAIR_RULES_V20 ? 20.0 : 15.0) : 10.0;
    const int slow7 = !r->v21_goal15 && cfg->split_exit == 1 && since_entry >= 30 && b->sq_ready == 1 &&
                      b->sq_ratio < 50.0 && r->pair_pct >= 7.0;
    return second_time_valid && (r->pair_pct >= goal || slow7);
}

/* 1차 이후 장부, 주도 종목, +3% 보호선, 파란합산 40% 추적을 갱신한다. 주문은 내지 않는다. */
static void v20_prepare(tr_wpair_rt *r, const tr_wpair_config_t *cfg, const tr_wpair_bar_t *b, int post_first) {
    const int minute = minute_of(b->stime);
    const int since_entry = r->v9_entry_date == b->sdate && r->v9_entry_min >= 0 ? minute - r->v9_entry_min : -1;
    double principal;
    double mtm;
    double realized;
    double self_ret = 0.0;
    double opp_ret = 0.0;
    int self_ok;
    int opp_ok;
    r->v20_book_ok = 0;
    r->v20_flat = 0;
    r->v20_trail_fire = 0;
    r->v20_asym = 0;
    r->v20_self_loser = 0;
    r->v20_opp_loser = 0;
    r->protect_on = 0;
    self_ok = r->self_entry > 0.0 && b->close > 0.0;
    opp_ok = r->opp_entry > 0.0 && b->d3_close > 0.0 && b->d3_date == b->sdate && b->d3_time == b->stime;
    if (self_ok) {
        self_ret = (b->close / r->self_entry - 1.0) * 100.0;
    }
    if (opp_ok) {
        opp_ret = (b->d3_close / r->opp_entry - 1.0) * 100.0;
    }
    principal = r->self_entry * (double)r->self_qty + r->opp_entry * (double)r->opp_qty;
    if (r->model_valid && principal > 0.0 && self_ok && opp_ok && (r->pos_self + r->pos_opp) > 0) {
        mtm = (b->close - r->self_entry) * (double)r->pos_self +
              (b->d3_close - r->opp_entry) * (double)r->pos_opp;
        realized = r->v20_realized_self + r->v20_realized_opp;
        r->v20_book = (realized + mtm) / principal * 100.0;
        r->v20_realized_pct = realized / principal * 100.0;
        r->v20_mtm_pct = mtm / principal * 100.0;
        r->v20_book_ok = 1;
    }
    if (r->v20_book_ok && r->v20_book >= 10.0) {
        r->v20_profit = 1;
    }
    if (post_first && !r->v20_pre_exit && r->v20_lead == 0 && self_ok && opp_ok && r->v20_book_ok) {
        const double equal = (self_ret + opp_ret) / 2.0;
        if (equal >= 20.0) {
            if (self_ret > opp_ret && self_ret > 0.0 && r->pos_self > 0) {
                r->v20_lead = 1;
                r->v20_lead_peak = self_ret;
            } else if (opp_ret > self_ret && opp_ret > 0.0 && r->pos_opp > 0) {
                r->v20_lead = 2;
                r->v20_lead_peak = opp_ret;
            }
        }
    }
    if (r->v20_lead == 1 && self_ok) {
        r->v20_lead_peak = dmax(r->v20_lead_peak, self_ret);
    }
    if (r->v20_lead == 2 && opp_ok) {
        r->v20_lead_peak = dmax(r->v20_lead_peak, opp_ret);
    }
    r->v20_opp_wait = post_first &&
                      ((r->v20_lead == 1 && r->pos_self == 0 && r->pos_opp > 0) ||
                       (r->v20_lead == 2 && r->pos_opp == 0 && r->pos_self > 0));
    if (r->v20_book_ok && (r->pos_self + r->pos_opp) > 0) {
        if (r->v20_opp_wait) {
            r->v20_floor = v20_min_floor(cfg);
            r->v20_flat = r->v20_book <= r->v20_floor;
        } else if (r->v20_profit) {
            r->v20_floor = dmax(r->v20_floor, 3.0);
            if ((r->pos_self > 0 && r->pos_opp == 0) || (r->pos_opp > 0 && r->pos_self == 0)) {
                if (!r->v20_solo_on) {
                    r->v20_solo_high = r->v20_book;
                    r->v20_solo_on = 1;
                } else {
                    r->v20_solo_high = dmax(r->v20_solo_high, r->v20_book);
                }
                r->v20_floor = dmax(r->v20_floor, r->v20_solo_high - 3.0);
            }
            r->v20_flat = r->v20_book <= r->v20_floor;
        }
        r->protect_line = r->v20_floor;
        r->protect_on = r->v20_profit || r->v20_opp_wait;
    }
    if (!post_first) {
        r->v18_trail_high = 0.0;
        r->v18_trail_line = 0.0;
    } else if (cfg->ruleset == TR_WPAIR_RULES_V20 && r->v20_book_ok && !r->v20_opp_wait) {
        const double interval = dmax(0.01, cfg->trail_interval);
        const int since_first = r->v9_follow_date == b->sdate && r->v9_follow_min >= 0 ? minute - r->v9_follow_min : -1;
        r->v18_trail_high = dmax(r->v18_trail_high, r->v20_book);
        if (r->v18_trail_high >= 30.0) {
            r->v18_trail_line = dmax(r->v18_trail_line,
                                     30.0 + int_portion(dmax(0.0, r->v18_trail_high - 30.0) / interval) * interval -
                                         interval);
            r->v20_trail_fire = since_entry >= 60 && since_first >= imax(0, cfg->trail_wait_min) &&
                                r->v20_book <= r->v18_trail_line;
        }
    } else if (self_ok && opp_ok && (r->pos_self + r->pos_opp) > 0) {
        const double interval = dmax(0.01, cfg->trail_interval);
        const double blue = (self_ret + opp_ret) / 2.0;
        r->v18_trail_high = dmax(r->v18_trail_high, blue);
        if (r->v18_trail_high >= 40.0) {
            r->v18_trail_line = dmax(r->v18_trail_line,
                                     40.0 + int_portion(dmax(0.0, r->v18_trail_high - 40.0) / interval) * interval -
                                         interval);
            r->v20_trail_fire = blue <= r->v18_trail_line;
            r->v21_trail_on = 1;
            r->v21_trail = r->v18_trail_line;
        }
    }
    if (cfg->ruleset == TR_WPAIR_RULES_V12) {
        const int prev_ok = r->v21_blue_ok;
        const double prev_blue = r->v21_blue;
        int weight_ok = 0;
        double call_w = 0.0;
        double put_w = 0.0;
        double line = 0.0;
        r->v21_candidate = 0;
        r->v21_guard_on = 0;
        v21_weights(r, cfg, b, &weight_ok, &call_w, &put_w);
        if (self_ok && opp_ok && (r->pos_self + r->pos_opp) > 0) {
            r->v21_had = 1;
            r->v21_blue = (self_ret + opp_ret) / 2.0;
            r->v21_blue_ok = 1;
            if (!r->v21_broke20 && r->v21_blue > 20.0) {
                r->v21_broke20 = 1;
                r->v21_arm20 = since_entry >= 60;
            }
            if (r->v21_broke20) {
                r->v21_arm15 = 0;
            } else if (since_entry >= 90 && r->v21_blue > 15.0) {
                r->v21_arm15 = 1;
            }
            if (r->v21_arm20) {
                line = 20.0;
            } else if (r->v21_arm15) {
                line = 15.0;
            }
            if (r->v21_broke20) {
                r->v21_guard_on = 1;
                r->v21_guard = 3.0;
            }
            if (!r->v21_cross_done && line > 0.0 && prev_ok && prev_blue >= line && r->v21_blue < line &&
                weight_ok && call_w <= 50.0 && put_w <= 50.0) {
                r->v21_candidate = 1;
            }
        } else {
            r->v21_blue_ok = 0;
        }
    } else {
        r->v21_candidate = 0;
    }
    if (!post_first && !r->first_done && !r->first_pending && r->v20_book_ok && since_entry >= 0 && since_entry < 30 &&
        r->pos_self >= 2 && r->pos_opp >= 2 && r->pos_self == r->self_qty && r->pos_opp == r->opp_qty &&
        !r->v9_full_cut && r->v20_book >= 20.0 && self_ok && opp_ok &&
        ((b->close > r->self_entry && b->d3_close < r->opp_entry) ||
         (b->close < r->self_entry && b->d3_close > r->opp_entry))) {
        r->v20_asym = 1;
        r->v20_self_loser = b->close < r->self_entry;
        r->v20_opp_loser = b->d3_close < r->opp_entry;
    }
}

static void v20_lead_order(tr_wpair_rt *r, const tr_wpair_config_t *cfg, int leg, double ret, int32_t qty) {
    const double line = r->v20_lead_peak * 0.5;
    const char *part = path_exit_name(r, "주도상승반납30_삼선", "주도상승반납30_압축", "주도상승반납30");
    if (ret <= v20_lead_floor(cfg)) {
        mark_leg(r, leg, TR_WPAIR_ORDER_EXIT_ALL, qty, 31, "주도잔량진입가보호");
        return;
    }
    if (!r->v21_candidate && !r->v20_lead_part && ret <= line && qty >= 2) {
        const int32_t cut = floor_pct30(qty);
        if (cut > 0) {
            mark_leg(r, leg, TR_WPAIR_ORDER_EXIT_PART, cut, 32, part);
            r->v20_lead_part = 1;
        }
    }
}

static void v20_finish(tr_wpair_rt *r, const tr_wpair_config_t *cfg, const tr_wpair_bar_t *b) {
    const int full_both = r->order_kind == TR_WPAIR_ORDER_EXIT_ALL && r->order_leg == 0 &&
                          r->order2_kind == TR_WPAIR_ORDER_NONE;
    if (r->v20_flat && r->order_kind != TR_WPAIR_ORDER_ENTRY && !full_both &&
        (r->pos_self + r->pos_opp) > 0) {
        flatten_legs(r, 30, "전체10후최소3보호");
    }
    if (cfg->ruleset == TR_WPAIR_RULES_V12 && r->v21_broke20 && r->v21_blue_ok && r->v21_blue <= 3.0 &&
        r->order_kind != TR_WPAIR_ORDER_ENTRY && (r->pos_self + r->pos_opp) > 0) {
        flatten_legs(r, 34, "합산20후3전량보호");
    }
    if (cfg->ruleset == TR_WPAIR_RULES_V12 && r->v21_candidate) {
        const int expiry = v21_expiry_day(cfg, b);
        int32_t call_cut = expiry ? v21_half(r->pos_self, 0) : r->pos_self;
        int32_t put_cut = expiry ? v21_half(r->pos_opp, 0) : r->pos_opp;
        if (expiry && r->entry_path != 1 && r->entry_path != 2) {
            call_cut = 0;
            put_cut = 0;
        }
        /* 팔 수량이 0이면 후보를 지운다. 주도 30%는 남고, 완료도 기록하지 않는다. */
        if (call_cut + put_cut <= 0) {
            r->v21_candidate = 0;
        }
    }
    if (r->order_kind == TR_WPAIR_ORDER_NONE && r->order2_kind == TR_WPAIR_ORDER_NONE) {
        if (r->v20_lead == 1 && r->self_entry > 0.0 && b->close > 0.0 && r->pos_self > 0) {
            v20_lead_order(r, cfg, 1, (b->close / r->self_entry - 1.0) * 100.0, r->pos_self);
        } else if (r->v20_lead == 2 && r->opp_entry > 0.0 && b->d3_close > 0.0 &&
                   b->d3_date == b->sdate && b->d3_time == b->stime && r->pos_opp > 0) {
            v20_lead_order(r, cfg, 2, (b->d3_close / r->opp_entry - 1.0) * 100.0, r->pos_opp);
        }
    }
    if (r->v21_candidate && !r->v21_cross_done && r->order_kind != TR_WPAIR_ORDER_ENTRY) {
        const int expiry = v21_expiry_day(cfg, b);
        if (!expiry) {
            const int both = r->order_leg == 0 && r->pos_self == r->pos_opp && r->order_qty >= r->pos_self;
            const int call_only = r->order_leg == 1 && r->pos_opp == 0 && r->order_qty >= r->pos_self;
            const int put_only = r->order_leg == 2 && r->pos_self == 0 && r->order_qty >= r->pos_opp;
            const int split = r->order_leg == 1 && r->order2_kind == TR_WPAIR_ORDER_EXIT_ALL &&
                              r->order_qty >= r->pos_self && r->order2_qty >= r->pos_opp;
            if (!(r->order_kind == TR_WPAIR_ORDER_EXIT_ALL && (both || call_only || put_only || split))) {
                flatten_legs(r, 33, "비만기합산전량");
            }
            r->v21_cross_done = 1;
        } else if (r->order_kind == TR_WPAIR_ORDER_NONE && r->order2_kind == TR_WPAIR_ORDER_NONE &&
                   (r->entry_path == 1 || r->entry_path == 2)) {
            const int32_t call_cut = v21_half(r->pos_self, 0);
            const int32_t put_cut = v21_half(r->pos_opp, 0);
            const char *name = path_exit_name(r, "만기합산절반_삼선", "만기합산절반_압축", "만기합산절반");
            if (call_cut > 0 && put_cut > 0) {
                mark_two(r, TR_WPAIR_ORDER_EXIT_PART, call_cut, 35, name,
                         TR_WPAIR_ORDER_EXIT_PART, put_cut, 35, name);
            } else if (call_cut > 0) {
                mark_leg(r, 1, TR_WPAIR_ORDER_EXIT_PART, call_cut, 35, name);
            } else if (put_cut > 0) {
                mark_leg(r, 2, TR_WPAIR_ORDER_EXIT_PART, put_cut, 35, name);
            }
            r->v21_cross_done = 1;
        }
    }
    if (r->order_kind != TR_WPAIR_ORDER_NONE && r->order_kind != TR_WPAIR_ORDER_ENTRY && !r->first_done) {
        r->v20_pre_exit = 1;
    }
}

static void run_bar(tr_wpair_t *st, const tr_wpair_bar_t *b) {
    tr_wpair_rt *r = &st->now;
    const tr_wpair_config_t *cfg = &st->cfg;
    const int side = st->side;
    const int held = r->market_position == side;
    const double sgn = (double)side;
    const int weekly = side == TR_WPAIR_LONG &&
                       (cfg->ruleset == TR_WPAIR_RULES_V12 || cfg->ruleset == TR_WPAIR_RULES_V13 ||
                        cfg->ruleset == TR_WPAIR_RULES_V16 || cfg->ruleset == TR_WPAIR_RULES_V20);
    const int modern = cfg->ruleset == TR_WPAIR_RULES_V12;
    const int v20on = modern || cfg->ruleset == TR_WPAIR_RULES_V20;
    const int v16ex = v20on || cfg->ruleset == TR_WPAIR_RULES_V16;
    const int v12 = weekly;
    if (v12) {
        double rate = 0.0;
        int have = b->d2_has_gap && b->d2_prev_close > 0.0 && b->d2_day_open > 0.0;
        if (r->range_date != b->sdate) {
            r->range_block = 0;
            r->range_date = b->sdate;
        }
        r->range_bar_block = 0;
        if (have) {
            rate = b->d2_day_open - b->d2_prev_close;
            if (rate < 0.0) {
                rate = -rate;
            }
            rate = rate / b->d2_prev_close * 100.0;
            if (rate >= 2.0 && !b->d2_range_valid) {
                r->range_bar_block = 1;
            } else if (rate >= 2.0 && b->d2_today_range > b->d2_yday_range) {
                r->range_block = 1;
            }
        }
    }
    const int expiry = yl_dow(b->bdate) == 1 || yl_dow(b->bdate) == 4 ||
                       (v12 && cfg->expiry_override == 1);
    const int period_ok = b->compress == 2 && b->interval == 1 && b->d3_compress == 2 &&
                          b->d3_interval == 1;
    const int synced = b->d3_date == b->sdate && b->d3_time == b->stime && b->close > 0.0 &&
                       b->d3_close > 0.0;

    clear_order(r);
    if (v12) {
        gap_push(r, b);
    }

    if (side > 0 && r->high_date != b->bdate) {
        r->high_date = b->bdate;
        r->morn_hi_self = 0;
        r->morn_hi_opp = 0;
        r->high_block = 0;
        r->morn_hi_any = 0;
    }
    if (side > 0 && b->d2_date == b->sdate &&
        b->d2_day_index < imax(0, cfg->afternoon_switch_bar)) {
        if (b->high > 20.0) {
            r->morn_hi_self++;
            r->morn_hi_any = 1;
        }
        if (b->d3_date == b->sdate && b->d3_high > 20.0) {
            r->morn_hi_opp++;
            r->morn_hi_any = 1;
        }
        if (r->morn_hi_self >= 3 || r->morn_hi_opp >= 3) {
            r->high_block = 1;
        }
    }

    /* 양매수.txt 718~765. 남은 포지션과 진입대기는 날짜가 바뀌어도 유지하고 청산이 우선. */
    if (r->saved_date != b->bdate) {
        r->saved_date = b->bdate;
        if (r->market_position == 0 && !r->entry_pending) {
            reset_day(r);
        } else {
            r->used_today = 1;
            r->exit_req = 1;
            r->exit_reason = 4;
        }
    }

    /* 모델은 신호 다음 봉에서 잠근다. V14 양매수는 그 봉이 신호 시각+1분일 때만 시가를 쓴다. */
    if (held && !r->holding) {
        r->holding = 1;
        r->three40_watch = 0;
        r->three40_hit = 0;
        if (v12) {
            v9_reset(r, r->contracts, minute_of(b->stime), b->sdate);
            v20_reset(r);
            r->prev_pos_self = r->pos_self;
            r->prev_pos_opp = r->pos_opp;
        }
        r->entry_pending = 0;
        r->rec_bar = -1;
        r->rec_fire_bar = -1;
        r->rec_total = 0;
        r->rec_loss = 0;
        r->rec_cur_loss = 0;
        r->rec_date = 0;
        if (!v12 && r->signal_date == b->bdate && b->index == r->signal_bar + 1 && synced) {
            r->self_entry = r->self_first;
            r->opp_entry = r->opp_first;
            r->model_notional =
                (r->self_first * (double)r->self_qty + r->opp_first * (double)r->opp_qty) * k_mult;
            r->model_valid = r->model_notional > 0.0;
        } else if (!v12) {
            r->model_valid = 0;
        }
    }
    if (v12 && held && r->holding && !r->model_valid && r->signal_date == b->bdate) {
        if (!(r->self_entry > 0.0) && b->index == r->signal_bar + 1 &&
            minute_of(b->stime) == r->open_target_min && b->open > 0.0) {
            r->open_date = b->sdate;
            r->open_time = b->stime;
            r->self_entry = b->open;
        }
        if (r->self_entry > 0.0 && !(r->opp_entry > 0.0) && b->d3_date == r->open_date &&
            b->d3_time == r->open_time && b->d3_open > 0.0) {
            r->opp_entry = b->d3_open;
        }
        if (r->self_entry > 0.0 && r->opp_entry > 0.0 && r->self_qty > 0 && r->opp_qty > 0) {
            r->model_notional =
                (r->self_entry * (double)r->self_qty + r->opp_entry * (double)r->opp_qty) * k_mult;
            r->model_valid = r->model_notional > 0.0;
        }
    }

    /* 양매수.txt 791~804, 양매도.txt 800·805. 장부는 이 차트만, 수량 감소 봉 시가. */
    if ((r->self_entry > 0.0 || r->self_first > 0.0) && r->self_qty > 0 &&
        (r->holding || r->book_qty > 0)) {
        const double basis = r->self_entry > 0.0 ? r->self_entry : r->self_first;
        int32_t dropped = imax(0, r->book_qty - r->contracts);
        r->book_principal = basis * (double)r->self_qty * k_mult;
        if (dropped > 0) {
            r->book_realized += sgn * (b->open - basis) * (double)dropped * k_mult;
        }
        r->book_qty = r->contracts;
        r->book_unreal = sgn * (b->close - basis) * (double)r->book_qty * k_mult;
        r->book_total = r->book_realized + r->book_unreal;
        r->book_total_pct = r->book_total / r->book_principal * 100.0;
    }
    if (v12 && r->model_valid && r->self_entry > 0.0 && r->opp_entry > 0.0) {
        const int32_t dropped_self = r->prev_pos_self - r->pos_self;
        const int32_t dropped_opp = r->prev_pos_opp - r->pos_opp;
        if (dropped_self > 0 && b->open > 0.0) {
            r->v20_realized_self += (b->open - r->self_entry) * (double)dropped_self;
        }
        if (dropped_opp > 0 && b->d3_open > 0.0) {
            r->v20_realized_opp += (b->d3_open - r->opp_entry) * (double)dropped_opp;
        }
    }

    /* 양매수.txt 813~822. 당일사용은 청산 뒤에도 남는다. */
    if (r->holding && r->market_position == 0) {
        r->holding = 0;
        r->low_pending = 0;
        r->first_pending = 0;
        r->exit_req = 0;
        r->model_valid = 0;
    }
    if (r->entry_pending && r->market_position == 0 && b->index > r->signal_bar + 1) {
        r->entry_pending = 0;
    }

    if (held && r->holding && d2_sync(b)) {
        if (r->entry_fut_bar < 0) {
            r->entry_fut_bar = b->d2_day_index;
            r->entry_fut_date = b->sdate;
        }
        if (r->entry_fut_date == b->sdate) {
            r->entry_elapsed = imax(0, b->d2_day_index - r->entry_fut_bar);
        }
    }
    if (held && r->low_pending && r->contracts <= r->low_prev_qty - r->low_qty) {
        r->low_pending = 0;
    }
    if (held && r->first_pending && r->contracts <= r->first_prev_qty - r->first_qty) {
        r->first_pending = 0;
    }
    if (held && v12 && r->contracts > 0) {
        r->v9_prev_qty = r->contracts;
    }
    if (held && r->first_done && !r->first_pending && d2_sync(b)) {
        if (r->first_fut_bar < 0) {
            r->first_fut_bar = b->d2_day_index;
            r->first_fut_date = b->sdate;
        }
        if (r->first_fut_date == b->sdate) {
            r->resid_elapsed = imax(0, b->d2_day_index - r->first_fut_bar);
        }
        if (b->calc_ready == 1 && b->break_ready == 1 && b->two_max > 0.0 && b->price_ratio < 100.0) {
            r->ratio_dipped = 1;
        }
    }

    if (held) {
        int rec_ok = 0;
        int v16_pre = 1;
        /* 양매수.txt 864~871. 시간 청산은 모델이 없어도 실행되고 사유 4를 덮어쓴다. */
        if (v12) {
            r->v20_flat = 0;
            r->v20_trail_fire = 0;
            r->v21_candidate = 0;
        }
        if (b->stime >= cfg->flat_time ||
            (b->next_sdate == b->sdate && b->next_stime >= cfg->flat_time) ||
            b->next_sdate != b->sdate) {
            r->exit_req = 1;
            r->exit_reason = 3;
        }
        if (r->model_valid && synced && !r->exit_req) {
            const double self_basis = v12 ? r->self_entry : r->self_first;
            const double opp_basis = v12 ? r->opp_entry : r->opp_first;
            const double self_px = b->close;
            const double opp_px = b->d3_close;
            const int ratio_ok = d2_sync(b) && b->calc_ready == 1 && b->break_ready == 1 &&
                                 b->two_max > 0.0;
            const int three_ok = d2_sync(b) && b->calc_ready == 1 && b->three_ready == 1 &&
                                 b->three_peak > 0.0 && b->three_ratio >= 70.0;
            const int second_time_valid = r->entry_fut_bar >= 0 && r->entry_fut_date == b->sdate &&
                                          d2_sync(b);
            r->pair_pnl = (sgn * (self_px - self_basis) * (double)r->self_qty +
                           sgn * (opp_px - opp_basis) * (double)r->opp_qty) *
                          k_mult;
            r->pair_pct = (sgn * (self_px / self_basis - 1.0) +
                           sgn * (opp_px / opp_basis - 1.0)) *
                          50.0;
            if (v12 && d2_sync(b)) {
                double goal;
                if (r->rec_date != b->sdate) {
                    r->rec_total = 0;
                    r->rec_loss = 0;
                    r->rec_bar = -1;
                    r->rec_cur_loss = 0;
                    r->rec_date = b->sdate;
                }
                if (r->rec_bar < 0 || b->d2_day_index > r->rec_bar) {
                    r->rec_total++;
                    r->rec_cur_loss = r->pair_pct < 0.0 ? 1 : 0;
                    r->rec_loss += r->rec_cur_loss;
                    r->rec_bar = b->d2_day_index;
                } else if (b->d2_day_index == r->rec_bar) {
                    r->rec_loss -= r->rec_cur_loss;
                    r->rec_cur_loss = r->pair_pct < 0.0 ? 1 : 0;
                    r->rec_loss += r->rec_cur_loss;
                }
                goal = v12 ? 5.0 : (r->rec_meet >= 3.0 ? 5.0 : 10.0);
                rec_ok = r->rec_meet > 0.0 && (!v12 || r->rec_meet >= 3.0) &&
                         r->rec_bar == b->d2_day_index && r->rec_total > 0 &&
                         r->rec_loss * 100 >= r->rec_total * 70 && r->entry_fut_bar >= 0 &&
                         r->entry_fut_date == b->sdate && r->entry_elapsed >= 30 &&
                         r->pair_pct >= goal && !r->low_done && !r->first_done && !r->first_pending &&
                         !r->v16_single && !r->v9_time_done &&
                         r->contracts >= 2 && cfg->low_cut_pct > 0.0;
            }
            r->self_resid_pct = sgn * (self_px - r->self_entry) / r->self_entry * 100.0;
            if (v12) {
                const int minute_now = minute_of(b->stime);
                const int since_entry = r->v9_entry_date == b->sdate && r->v9_entry_min >= 0
                                             ? minute_now - r->v9_entry_min
                                             : -1;
                if (v20on) {
                    v21_watch_compress(r, b, since_entry);
                }
            }
            if (v16ex && cfg->split_exit == 1 && r->contracts == 1 && !r->first_done &&
                !r->first_pending && !r->v16_single && second_time_valid) {
                const int minute_now = minute_of(b->stime);
                const int since_entry = r->v9_entry_date == b->sdate && r->v9_entry_min >= 0
                                             ? minute_now - r->v9_entry_min
                                             : -1;
                const int one_target = v21_first_hit(r, cfg, b, second_time_valid, since_entry);
                if (one_target) {
                    r->v16_single = 1;
                    r->v16_single_bar = b->d2_day_index;
                    r->first_basis_pct = r->pair_pct;
                    v16_arm_guard(r, b, r->pair_pct,
                                  half_stop_width(r->pair_pct, b->bdate, cfg->expiry_override == 1));
                    r->low_pending = 0;
                }
            }
            if (v12 && cfg->split_exit == 1 && r->v16_single) {
                const double interval = dmax(0.01, cfg->trail_interval);
                if (!r->trail_active && second_time_valid &&
                    r->pair_pct >= cfg->take_pct * 4.0) {
                    r->trail_active = 1;
                    r->trail_target = cfg->take_pct * 4.0;
                    r->trail_peak = r->pair_pct;
                    r->trail_protect = r->trail_target - interval;
                }
                if (r->trail_active) {
                    r->trail_peak = dmax(r->trail_peak, r->pair_pct);
                    r->trail_protect = dmax(r->trail_protect,
                                            r->trail_target +
                                                int_portion(dmax(0.0, r->trail_peak - r->trail_target) /
                                                            interval) *
                                                    interval -
                                                interval);
                }
            }
            if (side > 0 && d2_sync(b) && b->three_ready == 1 && b->three_peak > 0.0) {
                r->three40_watch = 1;
                if (b->three_ratio >= 40.0) {
                    r->three40_hit = 1;
                }
            }
            if (v12 && d2_sync(b)) {
                const int minute_now = minute_of(b->stime);
                v9_observe(r, b, r->pair_pct);
                if (r->pair_pct >= 30.0) {
                    r->v16_saw30 = 1;
                }
                if (!r->first_done && r->pair_pct >= 10.0) {
                    r->pre10 = 1;
                }
                if (r->pair_pct <= -20.0) {
                    r->v16_stop_run = 1;
                    if (r->v9_hist_n >= 1 && minute_now - r->v9_m[1] == 1) {
                        r->v16_stop_run = r->v16_stop_prev + 1;
                    }
                } else {
                    r->v16_stop_run = 0;
                }
                r->v16_stop_prev = r->v16_stop_run;
                if (v16ex) {
                    v16_guard_see(r, b);
                }
            } else if (v12) {
                r->v16_stop_run = 0;
                r->v16_stop_prev = 0;
            }
            if (v12) {
                const int minute_now = minute_of(b->stime);
                const int since_entry = r->v9_entry_date == b->sdate && r->v9_entry_min >= 0
                                             ? minute_now - r->v9_entry_min
                                             : -1;
                const int v16_target = v21_first_hit(r, cfg, b, second_time_valid, since_entry);
                v16_pre = !r->first_done && !r->first_pending && !r->v16_single && !v16_target;
            }
            const int post_first = v12 && r->first_done && !r->first_pending;
            if (v20on) {
                v20_prepare(r, cfg, b, post_first);
            } else if (v12) {
                r->v20_book_ok = 0;
                r->v20_flat = 0;
                r->v20_trail_fire = 0;
                r->v21_candidate = 0;
            }
            if (v12 && !post_first && r->v16_saw30 && r->pair_pct < 10.0 && r->contracts > 0) {
                r->exit_req = 1;
                r->exit_reason = 26;
            } else if (v12 && !post_first && r->v16_stop_run >= 2) {
                r->exit_req = 1;
                r->exit_reason = 2;
            } else if (!v12 && cfg->stop_pct > 0.0 && r->pair_pct <= -cfg->stop_pct) {
                r->exit_req = 1;
                r->exit_reason = 2;
            }
            if (!r->exit_req && post_first && r->v20_book_ok && (r->pos_self + r->pos_opp) > 0 &&
                r->v20_book <= v20_min_floor(cfg)) {
                r->exit_req = 1;
                r->exit_reason = 28;
            } else if (!r->exit_req && post_first && r->v20_trail_fire) {
                r->exit_req = 1;
                r->exit_reason = 14;
            }
            if (r->exit_req) {
                /* 시간·날짜·1차 후 +1%·30% 추적이 먼저다. 아래 사슬은 1차 전에만 탄다. */
            } else if (v12 && !post_first) {
                const int minute = minute_of(b->stime);
                const int sq60 = b->sq_ready == 1 && b->sq_ratio < 60.0;
                const int since_entry = r->v9_entry_date == b->sdate && r->v9_entry_min >= 0
                                             ? minute - r->v9_entry_min
                                             : -1;
                const int elapsed30 = since_entry >= 30;
                const int hist5 = r->v9_hist_n >= 5 && minute - r->v9_m[5] == 5;
                const int v16_target = v21_first_hit(r, cfg, b, second_time_valid, since_entry);
                const int decline = r->v9_hist_n >= 3 && minute - r->v9_m[1] == 1 &&
                                    r->v9_m[1] - r->v9_m[2] == 1 && r->v9_m[2] - r->v9_m[3] == 1 &&
                                    r->v9_p[3] > r->v9_p[2] && r->v9_p[2] > r->v9_p[1] &&
                                    r->v9_p[1] >= 8.0 && r->pair_pct <= r->v9_p[1];
                int full_ok;
                int v9_reason = 0;
                if (r->v9_full_qty > 0 && r->contracts < r->v9_full_qty) {
                    r->v9_full_cut = 1;
                }
                if (r->first_done || r->low_done || r->low_extra_done || r->v9_early_done) {
                    r->v9_full_cut = 1;
                }
                full_ok = r->v9_full_qty > 0 && r->contracts == r->v9_full_qty &&
                          !r->v9_full_cut && !r->first_pending && !r->low_pending;
                if (v16ex && r->contracts > 0 && b->sq_ready == 1 && b->sq_ratio < 40.0 && r->pair_pct < 0.0 &&
                    ((r->first_done && r->v16_sig_bar >= 0 && b->d2_day_index > r->v16_sig_bar) ||
                     (r->v16_single && r->v16_single_bar >= 0 && b->d2_day_index > r->v16_single_bar))) {
                    r->exit_req = 1;
                    r->exit_reason = 18;
                } else if (!v16ex && r->pre10 && r->first_done && !r->first_pending && r->contracts > 0 &&
                           r->contracts < r->first_prev_qty && b->sq_ready == 1 && b->sq_ratio < 40.0 &&
                           r->pair_pct < 0.0) {
                    r->exit_req = 1;
                    r->exit_reason = 18;
                } else if (cfg->split_exit == 1 && r->v16_half > 0.0 && r->pair_pct <= -r->v16_half &&
                           ((r->first_done && !r->first_pending) || r->v16_single)) {
                    r->exit_req = 1;
                    r->exit_reason = 16;
                } else if (cfg->split_exit == 1 &&
                           ((r->first_done && !r->first_pending) || r->v16_single) &&
                           r->trail_active && r->pair_pct <= r->trail_protect) {
                    r->exit_req = 1;
                    r->exit_reason = 14;
                } else if (v16ex && r->v16_guard_allow && r->contracts > 0) {
                    r->exit_req = 1;
                    r->exit_reason = 27;
                } else if (!r->first_done && !r->first_pending && !r->v16_single && r->contracts >= 2 &&
                           v16_target) {
                    r->exit_req = 1;
                    r->exit_reason = expiry ? 9 : 1;
                } else if (!r->v9_follow_done && r->v9_follow_min >= 0 && r->v9_follow_date == b->sdate &&
                           r->v9_entry_date == b->sdate && since_entry >= 120 &&
                           minute - r->v9_follow_min >= 60 && !r->first_pending && r->contracts >= 2 &&
                           b->sq_ready == 1 && b->sq_ratio < 40.0 && r->pair_pct >= 8.0 &&
                           (!v16ex || decline)) {
                    v9_reason = 24;
                } else if (v16_pre && r->contracts >= 2 && !r->v9_time_done && since_entry >= 15 &&
                           b->sq_ready == 1 && b->sq_ratio < 50.0 && r->pair_pct >= 5.0 &&
                           r->v9_hist_n >= 1 && minute - r->v9_m[1] == 1 && r->v9_p[1] >= 5.0 &&
                           (!v16ex || r->pair_pct < r->v9_p[1])) {
                    v9_reason = 25;
                } else if (v16_pre && r->contracts >= 2 && !r->v9_time_done && !r->v9_early_done &&
                           elapsed30 && sq60 && full_ok && r->v9_trough < -9.0 && r->v9_obs > 0 &&
                           r->v9_loss * 100 >= r->v9_obs * 70 && r->v9_recovering && r->pair_pct < 0.0 &&
                           r->v9_recover_high - r->pair_pct >= 2.0) {
                    v9_reason = 22;
                } else if (v16_pre && r->contracts >= 2 && !r->v9_time_done && !r->v9_early_done &&
                           elapsed30 && sq60 && full_ok && r->v9_peak >= 5.0 && r->v9_peak <= 10.0 &&
                           r->v9_peak_min >= 0 && minute - r->v9_peak_min >= 10 && r->pair_pct < 0.0 &&
                           r->v9_hist_n >= 2 && r->v9_p[1] < 0.0 && r->v9_p[2] < 0.0 &&
                           minute - r->v9_m[1] == 1 && minute - r->v9_m[2] == 2) {
                    v9_reason = 23;
                } else if (v16_pre && r->contracts >= 2 && !r->v9_time_done && !r->v9_early_done && sq60 &&
                           r->v9_entry_date == b->sdate && !r->first_pending && elapsed30 && r->v9_saw_m10 &&
                           r->v9_peak < 5.0 && r->pair_pct < 0.0 && hist5 && r->pair_pct < r->v9_p[5]) {
                    v9_reason = 20;
                } else if (v16_pre && r->contracts >= 2 && !r->v9_time_done && !r->v9_early_done && sq60 &&
                           r->v9_entry_date == b->sdate && !r->first_pending && full_ok && r->v9_peak >= 5.0 &&
                           r->v9_peak <= 10.0 && r->v9_peak_min >= 0 && minute - r->v9_peak_min >= 10 &&
                           r->pair_pct > 0.0 && r->pair_pct < r->v9_peak * 0.5) {
                    v9_reason = 21;
                }
                if (v9_reason != 0) {
                    const int32_t qty = floor_pct30(r->contracts);
                    if (qty > 0) {
                        const char *name = v9_reason == 24 ? path_exit_name(r, "익절후장기압축30_삼선", "익절후장기압축30_압축", "익절후장기압축30")
                            : v9_reason == 25 ? path_exit_name(r, "시간저수익15분30_삼선", "시간저수익15분30_압축", "시간저수익15분30")
                            : v9_reason == 22 ? path_exit_name(r, "손실회복재악화30_삼선", "손실회복재악화30_압축", "손실회복재악화30")
                            : v9_reason == 23 ? path_exit_name(r, "소폭수익손실전환30_삼선", "소폭수익손실전환30_압축", "소폭수익손실전환30")
                            : v9_reason == 20 ? path_exit_name(r, "무수익시간부분청산_삼선", "무수익시간부분청산_압축", "무수익시간부분청산")
                            : path_exit_name(r, "소폭수익보호부분청산_삼선", "소폭수익보호부분청산_압축", "소폭수익보호부분청산");
                        if (v9_reason == 24) {
                            r->v9_follow_done = 1;
                        } else {
                            r->v9_early_done = 1;
                            r->v9_time_done = 1;
                            r->v9_full_cut = 1;
                        }
                        mark_order(r, TR_WPAIR_ORDER_EXIT_PART, qty, v9_reason, name);
                    }
                }
            } else if (!v12 && cfg->split_exit == 1 && r->first_done && !r->first_pending && expiry &&
                       r->self_resid_pct < 0.0) {
                r->exit_req = 1;
                r->exit_reason = 12;
            } else if (!v12 && cfg->split_exit == 1 && r->first_done && !r->first_pending && expiry &&
                       r->first_fut_bar >= 0 && r->first_fut_date == b->sdate &&
                       r->resid_elapsed >= imax(0, cfg->resid_wait_min) && r->ratio_dipped &&
                       ratio_ok && b->price_ratio == 100.0 && cfg->expiry_resid_pct > 0.0 &&
                       r->self_resid_pct >= cfg->expiry_resid_pct) {
                r->exit_req = 1;
                r->exit_reason = 11;
            } else if (!v12 && cfg->split_exit == 1 && r->first_done && !r->first_pending &&
                       ((!expiry && r->pair_pct < cfg->take_pct) ||
                        (expiry && r->self_resid_pct < cfg->take_pct && three_ok && ratio_ok &&
                         b->price_ratio >= 100.0))) {
                r->exit_req = 1;
                r->exit_reason = 10;
            } else if (!v12 && !r->low_pending && !r->first_done && expiry &&
                       r->pair_pct > cfg->take_pct * 1.5 && ratio_ok && b->price_ratio == 100.0) {
                r->exit_req = 1;
                r->exit_reason = 9;
            } else if (!v12 && !r->low_pending && !r->first_done && !expiry &&
                       r->pair_pct >= cfg->take_pct) {
                r->exit_req = 1;
                r->exit_reason = 1;
            }
        }

        /* 5봉 연속 관측에서 현재가 직전·5봉 전보다 낮고 기준률 이하일 때만 저수익. */
        if (r->model_valid && synced && d2_sync(b)) {
            r->low_drop_ok = 0;
            r->low_extra_ok = 0;
            if (r->low_obs_date != b->sdate || r->low_obs_bar < 0 ||
                b->d2_day_index < r->low_obs_bar || b->d2_day_index > r->low_obs_bar + 1) {
                r->low_extra_peak = r->pair_pct;
                r->low_extra_wait = -1;
                r->low_hist_n = 0;
                r->low_p1 = r->low_p2 = r->low_p3 = r->low_p4 = r->low_p5 = 0.0;
            } else if (b->d2_day_index == r->low_obs_bar + 1) {
                r->low_p5 = r->low_p4;
                r->low_p4 = r->low_p3;
                r->low_p3 = r->low_p2;
                r->low_p2 = r->low_p1;
                r->low_p1 = r->low_cur;
                if (r->low_hist_n < 5) {
                    r->low_hist_n++;
                }
            }
            r->low_obs_date = b->sdate;
            r->low_obs_bar = b->d2_day_index;
            r->low_cur = r->pair_pct;
            r->low_drop_ok = r->low_hist_n >= 5 && r->pair_pct <= cfg->low_pct &&
                             r->pair_pct < r->low_p1 && r->pair_pct < r->low_p5;
            if (r->low_done && !r->low_extra_done && !r->first_done && !r->first_pending &&
                r->low_extra_bar >= 0 && b->d2_day_index > r->low_extra_bar) {
                const double width = dmax(0.01, cfg->low_rewiden);
                r->low_extra_peak = dmax(r->low_extra_peak, r->pair_pct);
                if (r->pair_pct > cfg->low_pct || r->low_extra_peak - r->pair_pct < width) {
                    r->low_extra_wait = -1;
                } else if (r->low_extra_wait < 0) {
                    r->low_extra_wait = b->d2_day_index;
                }
                r->low_extra_ok = r->low_hist_n >= 1 && r->low_extra_wait >= 0 &&
                                  b->d2_day_index - r->low_extra_wait >= imax(0, cfg->low_recover_min) &&
                                  r->pair_pct < r->low_p1 && r->pair_pct <= cfg->low_pct;
            }
        } else {
            r->low_drop_ok = 0;
            r->low_extra_ok = 0;
        }
        if (r->low_pending && !r->low_drop_ok && !rec_ok) {
            r->low_pending = 0;
        }
        /* 60분 하락 저수익 또는 30분 이후 손실봉 70%의 즉시 부분청산. 이름은 같다. */
        if (!r->exit_req && r->order_kind == TR_WPAIR_ORDER_NONE && !r->v9_time_done && !r->first_pending && !r->low_done && r->model_valid && synced &&
            r->entry_fut_bar >= 0 && r->entry_fut_date == b->sdate && d2_sync(b) && (!v12 || v16_pre) &&
            ((r->entry_elapsed >= imax(0, cfg->low_wait_min) && r->low_drop_ok &&
              r->pair_pct <= cfg->low_pct && (!v12 || r->v9_saw_m10)) ||
             rec_ok)) {
            const double cut = dmin(100.0, dmax(0.0, cfg->low_cut_pct));
            r->low_done = 1;
            r->low_prev_qty = r->contracts;
            r->low_qty = int_portion((double)r->low_prev_qty * cut / 100.0);
            if (r->low_prev_qty >= 2 && cfg->low_cut_pct > 0.0) {
                r->low_qty = imin(r->low_prev_qty - 1, imax(1, r->low_qty));
            } else {
                r->low_qty = 0;
            }
            r->low_pending = r->low_qty > 0;
            if (r->low_pending) {
                r->low_extra_bar = b->d2_day_index;
                r->low_extra_peak = r->pair_pct;
                r->low_extra_wait = -1;
                if (rec_ok) {
                    r->rec_fire_bar = b->d2_day_index;
                }
            }
        }
        if (r->exit_req) {
            r->low_pending = 0;
        }
        if (r->low_pending && !r->exit_req) {
            mark_order(r, TR_WPAIR_ORDER_EXIT_PART, r->low_qty, 13,
                       path_exit_name(r, "시간저수익부분청산_삼선", "시간저수익부분청산_압축", "시간저수익부분청산"));
            if (v12) {
                r->v9_time_done = 1;
            }
        }
        if (!v12 && !r->exit_req && !r->first_done && !r->first_pending && r->low_extra_ok &&
            !r->low_extra_done && r->order_kind == TR_WPAIR_ORDER_NONE &&
            b->d2_day_index > r->low_extra_bar && r->pair_pct <= cfg->low_pct) {
            int32_t extra = int_portion((double)r->contracts * 0.3);
            if (r->contracts >= 2) {
                extra = imin(r->contracts - 1, imax(1, extra));
            } else {
                extra = 0;
            }
            if (extra > 0) {
                r->low_extra_done = 1;
                r->low_extra_wait = -1;
                mark_order(r, TR_WPAIR_ORDER_EXIT_PART, extra, 15,
                           path_exit_name(r, "저수익재악화추가청산_삼선", "저수익재악화추가청산_압축", "저수익재악화추가청산"));
            }
        }

        /* 양매수.txt 976~989. 익절 1·9만 나누고 손절·시간·날짜는 잔량을 모두 낸다. */
        if (r->exit_req && cfg->split_exit == 1 && (r->exit_reason == 1 || r->exit_reason == 9) &&
            (!v12 || r->contracts >= 2)) {
            r->first_done = 1;
            r->first_basis_pct = r->pair_pct;
            r->first_prev_qty = r->contracts;
            if (modern) {
                const int self_loser = r->self_entry > 0.0 && b->close < r->self_entry;
                const int opp_loser = r->opp_entry > 0.0 && b->d3_close < r->opp_entry;
                r->first_qty = r->pos_self >= 2 ? v21_half(r->pos_self, self_loser) : 0;
                r->v20_opp_cut = r->pos_opp >= 2 ? v21_half(r->pos_opp, opp_loser) : 0;
                if (r->v20_opp_cut == r->first_qty) {
                    r->v20_opp_cut = 0;
                }
            } else if (cfg->ruleset == TR_WPAIR_RULES_V20 && r->v20_asym) {
                int32_t call_cut = int_portion((double)r->pos_self * 0.5);
                int32_t put_cut = int_portion((double)r->pos_opp * 0.5);
                if (r->v20_self_loser && r->pos_self >= 2) {
                    call_cut = imin(r->pos_self - 1, int_portion((double)r->pos_self * 0.75));
                }
                if (r->v20_opp_loser && r->pos_opp >= 2) {
                    put_cut = imin(r->pos_opp - 1, int_portion((double)r->pos_opp * 0.75));
                }
                r->first_qty = call_cut;
                r->v20_opp_cut = put_cut > 0 && put_cut != call_cut ? put_cut : 0;
            } else if (v16ex || r->first_prev_qty == int_portion((double)r->first_prev_qty / 2.0) * 2) {
                r->v20_opp_cut = 0;
                r->first_qty = int_portion((double)r->first_prev_qty * 0.5);
            } else {
                r->v20_opp_cut = 0;
                r->first_qty = int_portion((double)r->first_prev_qty * 0.75);
            }
            r->first_reason = r->exit_reason;
            if (v12) {
                r->v16_sig_bar = b->d2_day_index;
                v16_arm_guard(r, b, r->pair_pct,
                              v16ex ? half_stop_width(r->pair_pct, b->bdate, cfg->expiry_override == 1)
                                    : r->pair_pct * 0.5);
                if (r->v9_follow_min < 0) {
                    r->v9_follow_min = minute_of(b->stime);
                    r->v9_follow_date = b->sdate;
                }
            }
            r->first_pending = r->first_qty > 0 || r->v20_opp_cut > 0;
            r->exit_req = 0;
            r->exit_reason = 0;
        }
        if (r->exit_req) {
            r->first_pending = 0;
        }
        if (r->first_pending && !r->exit_req) {
            const char *name = r->first_reason == 9
                                   ? path_exit_name(r, "만기익절1차_삼선", "만기익절1차_압축", "만기익절1차")
                                   : path_exit_name(r, "합산익절1차_삼선", "합산익절1차_압축", "합산익절1차");
            if (v12 && r->first_qty > 0 && r->v20_opp_cut > 0) {
                mark_two(r, TR_WPAIR_ORDER_EXIT_PART, r->first_qty, r->first_reason, name,
                         TR_WPAIR_ORDER_EXIT_PART, r->v20_opp_cut, r->first_reason, name);
            } else if (v12 && r->first_qty == 0 && r->v20_opp_cut > 0) {
                mark_leg(r, 2, TR_WPAIR_ORDER_EXIT_PART, r->v20_opp_cut, r->first_reason, name);
            } else {
                mark_order(r, TR_WPAIR_ORDER_EXIT_PART, r->first_qty, r->first_reason, name);
            }
        }
        if (r->exit_req) {
            if (v12) {
                flatten_legs(r, r->exit_reason, exit_all_name(r->exit_reason, v12));
            } else {
                mark_order(r, TR_WPAIR_ORDER_EXIT_ALL, r->contracts, r->exit_reason,
                           exit_all_name(r->exit_reason, v12));
            }
        }
        if (v20on) {
            v20_finish(r, cfg, b);
        }
    }

    /* 양매수.txt 1038~1082, 양매도.txt 1037~1076. */
    {
        int meet = 0;
        int entry_path = 0;
        if (side > 0) {
            int minute_now = minute_of(b->d2_time);
            const double applied = b->d2_day_index < imax(0, cfg->afternoon_switch_bar)
                                       ? cfg->morning_three_max
                                       : cfg->afternoon_three_max;
            const int morning = b->d2_day_index < imax(0, cfg->afternoon_switch_bar);
            int three_ok = b->d2_date == b->sdate && d2_1m(b) && b->three_ready == 1 &&
                           b->three_peak > 0.0 && b->three_ratio < applied;
            meet_display_step(r, cfg, b);
            r->buy_ready = 0;
            if (v12 && modern) {
                const int three_line = v12_three_ok(cfg, b, r->morn_hi_any);
                int long_entry = 0;
                const int compress = v22_compress_entry(r, cfg, b, &long_entry);
                const int wide = b->sq_ready && b->sq_ratio >= 50.0;
                const int ready_compress = b->d2_day_index >= 60 && r->v22_ok && r->v22_start >= 0 &&
                                           minute_now - r->v22_start >= 45 && r->v22_count >= 5 &&
                                           r->v22_gap >= 15 && b->three_ready == 1 && b->three_peak > 0.0 &&
                                           b->three_ratio < 100.0;
                if (three_line && wide) {
                    entry_path = 1;
                } else if (compress || long_entry) {
                    entry_path = 2;
                }
                three_ok = entry_path != 0;
                r->buy_ready = period_ok && synced && b->d2_date == b->sdate && b->d2_time == b->stime &&
                               b->d2_day_index >= imax(30, cfg->entry_start_bar) && b->stime < cfg->flat_time &&
                               b->next_sdate == b->sdate && b->next_stime < cfg->flat_time && cfg->trade_off == 0 &&
                               r->gap_entry &&
                               ((three_line && wide) || ready_compress || long_entry);
            } else if (v12) {
                const int three_line = v12_three_ok(cfg, b, r->morn_hi_any);
                const int release = b->sq_release && b->three_ready == 1 && b->three_peak > 0.0 &&
                                    b->three_ratio <= 100.0;
                const int wide = b->sq_ready && b->sq_ratio >= 50.0;
                if (three_line && wide) {
                    entry_path = 1;
                } else if (release && wide) {
                    entry_path = 2;
                }
                three_ok = entry_path != 0;
                r->buy_ready = period_ok && synced && b->d2_date == b->sdate && b->d2_time == b->stime &&
                               b->d2_day_index >= imax(30, cfg->entry_start_bar) && b->stime < cfg->flat_time &&
                               b->next_sdate == b->sdate && b->next_stime < cfg->flat_time && cfg->trade_off == 0 &&
                               r->gap_entry && entry_path != 0;
            } else if (yl_dow(b->bdate) == 5 && morning) {
                three_ok = three_ok && b->d2_time == b->stime && b->calc_ready == 1 &&
                           b->break_ready == 1 && b->two_max > 0.0 && b->price_ratio < 100.0;
            }
            if (v12 && b->d2_day_index < 30) {
                three_ok = 0;
            }
            if (period_ok && synced && three_ok && b->d2_day_index >= imax(0, cfg->entry_start_bar) &&
                b->stime < cfg->flat_time && b->next_sdate == b->sdate &&
                b->next_stime < cfg->flat_time && cfg->capital > 0.0 && cfg->take_pct > 0.0 &&
                (v12 || cfg->stop_pct > 0.0) &&
                (!v12 || (r->gap_entry && long_entry_px_ok(cfg, b) && !r->high_block && !r->range_block &&
                          !r->range_bar_block && !(morning && r->morn_hi_any)))) {
                meet = ranges_meet(cfg, b);
            }
        } else {
            const int dow = yl_dow(b->bdate);
            const int day_ok = (dow == 2 || dow == 3 || dow == 5) && d2_1m(b);
            if (period_ok && synced && day_ok && b->stime >= imax64(INT64_C(90000), cfg->entry_start_time) &&
                b->stime < cfg->flat_time && b->next_sdate == b->sdate &&
                b->next_stime < cfg->flat_time && cfg->capital > 0.0 && cfg->take_pct > 0.0 &&
                cfg->stop_pct > 0.0) {
                meet = ranges_meet(cfg, b);
            }
        }
        if (cfg->trade_off == 0 && r->market_position == 0 && !r->used_today && !r->entry_pending &&
            !r->exit_req && meet && (!v12 || (b->close > 1.5 && b->d3_close > 1.5))) {
            r->used_today = 1;
            r->self_first = b->close;
            r->opp_first = b->d3_close;
            r->signal_time = b->stime;
            r->open_target_min = minute_of(b->stime) + 1;
            r->rec_meet = meet_px(cfg, b);
            r->self_entry = 0.0;
            r->opp_entry = 0.0;
            r->self_qty = int_portion((cfg->capital / 2.0) / (b->close * k_mult));
            r->opp_qty = int_portion((cfg->capital / 2.0) / (b->d3_close * k_mult));
            if (r->self_qty >= 1 && r->opp_qty >= 1) {
                const char *name;
                r->signal_bar = b->index;
                r->signal_date = b->bdate;
                r->entry_pending = 1;
                r->entry_path = side > 0 && v12 ? entry_path : 0;
                name = r->entry_path == 2 ? "압축진입" : r->entry_path == 1 ? "삼선진입" : side > 0 ? "페어진입" : "양매도진입";
                if (v12 && r->self_qty != r->opp_qty) {
                    mark_two(r, TR_WPAIR_ORDER_ENTRY, r->self_qty, 0, name,
                             TR_WPAIR_ORDER_ENTRY, r->opp_qty, 0, name);
                } else {
                    mark_order(r, TR_WPAIR_ORDER_ENTRY, r->self_qty, 0, name);
                }
            }
        }
    }
    r->prev_pos_self = r->pos_self;
    r->prev_pos_opp = r->pos_opp;
}

static void fill_out(const tr_wpair_t *st, tr_wpair_out_t *out) {
    const tr_wpair_rt *r = &st->now;
    out->market_position = r->market_position;
    out->contracts = r->contracts;
    out->order_kind = r->order_kind;
    out->order_qty = r->order_qty;
    out->order_reason = r->order_reason;
    out->order_leg = r->order_leg;
    out->order_name = r->order_name != 0 ? r->order_name : "";
    out->order2_kind = r->order2_kind;
    out->order2_qty = r->order2_qty;
    out->order2_reason = r->order2_reason;
    out->order2_leg = r->order2_leg;
    out->order2_name = r->order2_name != 0 ? r->order2_name : "";
    out->v20_book = r->v20_book;
    out->v20_realized_pct = r->v20_realized_pct;
    out->v20_mtm_pct = r->v20_mtm_pct;
    out->protect_line = r->protect_line;
    out->protect_on = r->protect_on;
    out->v21_guard = r->v21_guard;
    out->v21_guard_on = r->v21_guard_on;
    out->v21_trail = r->v21_trail;
    out->v21_trail_on = r->v21_trail_on;
    out->meet_day = r->meet_day;
    out->meet_sq = r->meet_sq;
    out->meet_add = r->meet_add;
    out->meet_hot = r->meet_hot;
    out->meet_show_day = r->meet_show_day;
    out->meet_show_sq = r->meet_show_sq;
    out->buy_ready = r->buy_ready;
    out->gap_left = r->gap_left;
    out->sq_bars = r->disp_sq_bars;
    out->sq_near = r->disp_sq_near;
    out->three_show = r->disp_three;
    out->three_ratio = r->disp_three_ratio;
    out->break_show = r->disp_break;
    out->break_ratio = r->disp_break_ratio;
    out->v21_flat_show = r->v21_had && r->market_position == 0 && r->pos_self == 0 && r->pos_opp == 0;
    out->entry_pending = r->entry_pending;
    out->exit_req = r->exit_req;
    out->exit_reason = r->exit_reason;
    out->used_today = r->used_today;
    out->model_valid = r->model_valid;
    out->holding = r->holding;
    out->first_done = r->first_done;
    out->first_pending = r->first_pending;
    out->first_qty = r->first_qty;
    out->first_reason = r->first_reason;
    out->low_done = r->low_done;
    out->low_pending = r->low_pending;
    out->low_qty = r->low_qty;
    out->pair_pnl = r->pair_pnl;
    out->pair_pct = r->pair_pct;
    out->self_resid_pct = r->self_resid_pct;
    out->book_realized = r->book_realized;
    out->book_unreal = r->book_unreal;
    out->book_total = r->book_total;
    out->book_total_pct = r->book_total_pct;
    out->book_qty = r->book_qty;
    out->self_qty = r->self_qty;
    out->opp_qty = r->opp_qty;
    out->self_first = r->self_first;
    out->opp_first = r->opp_first;
    out->self_entry = r->self_entry;
    out->entry_elapsed = r->entry_elapsed;
    out->resid_elapsed = r->resid_elapsed;
    out->signal_bar = r->signal_bar;
    out->trail_active = r->trail_active;
    out->trail_target = r->trail_target;
    out->trail_peak = r->trail_peak;
    out->trail_protect = r->trail_protect;
}

void tr_wpair_default_config(tr_wpair_config_t *cfg) {
    if (cfg == 0) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->capital = 10000000.0;
    cfg->take_pct = 10.0;
    cfg->stop_pct = 10.0;
    cfg->entry_start_bar = 15;
    cfg->afternoon_switch_bar = 195;
    cfg->morning_three_max = 70.0;
    cfg->afternoon_three_max = 50.0;
    cfg->entry_start_time = 90000;
    cfg->flat_time = 151500;
    cfg->meet_mode = 1;
    cfg->meet_count_mode = 1;
    cfg->diag = 1;
    cfg->split_exit = 1;
    cfg->expiry_resid_pct = 60.0;
    cfg->resid_wait_min = 15;
    cfg->low_wait_min = 60;
    cfg->low_pct = 5.0;
    cfg->low_cut_pct = 30.0;
    cfg->low_rewiden = 5.0;
    cfg->low_recover_min = 30;
    cfg->ruleset = TR_WPAIR_RULES_V34;
    cfg->expiry_override = 0;
    cfg->early_second_min = 30;
    cfg->trail_interval = 10.0;
    cfg->book_floor = 1.0;
    cfg->trail_wait_min = 15;
    cfg->lead_floor = 1.0;
    cfg->state_bars = 15;
    cfg->state_ignore = 0.0;
}

int tr_wpair_init(tr_wpair_t *st, int side, const tr_wpair_config_t *cfg) {
    if (st == 0 || cfg == 0 || (side != TR_WPAIR_LONG && side != TR_WPAIR_SHORT)) {
        return -1;
    }
    memset(st, 0, sizeof(*st));
    st->side = side;
    st->cfg = *cfg;
    st->now.entry_fut_bar = -1;
    st->now.signal_bar = -1;
    st->now.low_obs_bar = -1;
    st->now.low_extra_bar = -1;
    st->now.low_extra_wait = -1;
    st->now.first_fut_bar = -1;
    st->now.open_target_min = -1;
    st->now.rec_bar = -1;
    st->now.rec_fire_bar = -1;
    st->now.v9_peak_min = -1;
    st->now.v9_entry_min = -1;
    st->now.v9_last_bar = -1;
    st->now.v16_guard_min = -1;
    st->now.v16_guard_seen = -1;
    st->now.v16_single_bar = -1;
    st->now.v16_sig_bar = -1;
    st->now.order_name = "";
    st->now.order2_name = "";
    st->now.v9_follow_min = -1;
    st->now.v22_minute = -1;
    st->now.v22_day = -1;
    st->now.v22_start = -1;
    st->now.v22_last = -1;
    st->now.v22_long_open = -1;
    st->now.v22_long_sq = -1;
    st->now.v22_gap = -1;
    return 0;
}

int tr_wpair_eval(tr_wpair_t *st, const tr_wpair_bar_t *bar, tr_wpair_out_t *out) {
    if (st == 0 || bar == 0) {
        return -1;
    }
    if (!st->has_bar || bar->index != st->bar_index) {
        if (st->has_bar && bar->index == st->bar_index + 1) {
            apply_fill(&st->now, st->side);
        } else if (st->has_bar) {
            clear_order(&st->now);
        }
        st->checkpoint = st->now;
        st->bar_index = bar->index;
        st->has_bar = 1;
    } else {
        st->now = st->checkpoint;
    }
    run_bar(st, bar);
    if (out != 0) {
        fill_out(st, out);
    }
    return 0;
}

/* 재진입하지 않는다. 명령 처리와 테스트가 한 스레드에서 순서대로 부른다. */
static tr_ksscore_t g_wpair_score;

static int64_t px_key(const tr_wpair_pxbar_t *b) {
    return b->ymd * INT64_C(1000000) + b->hhmmss;
}

/* 같은 시각의 첫 봉. 없으면 -1. 배열은 오래된 순이다. */
static int find_stamp(const tr_wpair_pxbar_t *a, size_t n, size_t *cursor, int64_t key) {
    while (*cursor < n) {
        int64_t k = px_key(&a[*cursor]);
        if (k < key) {
            (*cursor)++;
            continue;
        }
        if (k == key) {
            return (int)(*cursor)++;
        }
        return -1;
    }
    return -1;
}

static void push_event(tr_wpair_event_t *ev, size_t cap, size_t *n, size_t *total,
                       const tr_wpair_event_t *e) {
    (*total)++;
    if (ev == 0 || cap == 0) {
        return;
    }
    if (*n < cap) {
        ev[(*n)++] = *e;
        return;
    }
    memmove(ev, ev + 1, (cap - 1) * sizeof(*ev));
    ev[cap - 1] = *e;
}

static void apply_score(tr_wpair_bar_t *b, const tr_ksscore_out_t *o) {
    b->calc_ready = o->calc_ready;
    b->three_ready = o->three_ready;
    b->three_peak = o->three_peak;
    b->three_ratio = o->three_ratio;
    b->break_ready = o->break_ready;
    b->two_max = o->two_max;
    b->price_ratio = o->price_ratio;
}

static int replay_body(tr_wpair_t *st, const tr_wpair_pxbar_t *self, size_t nself,
                       const tr_wpair_pxbar_t *opp, size_t nopp, const tr_wpair_pxbar_t *fut,
                       size_t nfut, const tr_ksscore_config_t *score_cfg, tr_wpair_event_t *ev,
                       size_t cap, tr_yl_book_t *book) {
    tr_wpair_config_t cfg;
    tr_ksscore_config_t fallback;
    const tr_ksscore_config_t *scfg;
    size_t total = 0;
    size_t kept = 0;
    size_t fed = 0;
    size_t opp_at = 0;
    size_t fut_at = 0;
    int64_t gap_ymd = 0;
    double gap_open = 0.0;
    double gap_prev = 0.0;
    double gap_last = 0.0;
    int gap_has_prev = 0;
    int gap_has_today = 0;
    double day_hi = 0.0;
    double day_lo = 0.0;
    double yday_hi = 0.0;
    double yday_lo = 0.0;
    int have_yday_range = 0;
    int have_day_range = 0;
    tr_wsq_point_t *sq = 0;

    if (st == 0 || (nself > 0 && self == 0) || (nopp > 0 && opp == 0) || (nfut > 0 && fut == 0) ||
        (cap > 0 && ev == 0)) {
        return -1;
    }
    cfg = st->cfg;
    if (tr_wpair_init(st, st->side, &cfg) != 0) {
        return -1;
    }
    scfg = score_cfg;
    if (scfg == 0) {
        tr_ksscore_default_config(&fallback, 0.05);
        scfg = &fallback;
    }
    if (!tr_ksscore_init(&g_wpair_score, scfg)) {
        return -1;
    }
    if (nfut > 0) {
        sq = calloc(nfut, sizeof(*sq));
        if (sq == 0 || tr_wsq_eval(fut, nfut, 0, sq) != 0) {
            free(sq);
            return -1;
        }
    }

    for (size_t i = 0; i < nself; i++) {
        const tr_wpair_pxbar_t *s = &self[i];
        tr_wpair_bar_t bar;
        tr_wpair_out_t out;
        int oi;
        int fi;
        int last = i + 1 == nself;

        while (fed < nfut && fut[fed].open_us <= s->open_us) {
            tr_ksscore_input_t in;
            if (fut[fed].ymd != gap_ymd) {
                if (gap_has_today) {
                    gap_prev = gap_last;
                    gap_has_prev = 1;
                }
                if (have_day_range) {
                    yday_hi = day_hi;
                    yday_lo = day_lo;
                    have_yday_range = 1;
                }
                gap_ymd = fut[fed].ymd;
                gap_open = fut[fed].open;
                day_hi = fut[fed].high;
                day_lo = fut[fed].low;
                have_day_range = 1;
                gap_has_today = 1;
            }
            gap_last = fut[fed].close;
            if (fut[fed].high > day_hi) {
                day_hi = fut[fed].high;
            }
            if (fut[fed].low < day_lo) {
                day_lo = fut[fed].low;
            }
            memset(&in, 0, sizeof(in));
            in.bdate = fut[fed].ymd;
            in.day_index = fut[fed].day_index;
            in.current_bar = (int32_t)(fed + 1);
            in.bar_open = fut[fed].open_us;
            in.cur_time = fut[fed].hhmmss;
            in.high = fut[fed].high;
            in.low = fut[fed].low;
            in.close = fut[fed].close;
            in.volume = fut[fed].volume;
            tr_ksscore_eval(&g_wpair_score, &in);
            fed++;
        }

        memset(&bar, 0, sizeof(bar));
        bar.index = (int32_t)(i + 1);
        bar.bdate = s->ymd;
        bar.sdate = s->ymd;
        bar.stime = s->hhmmss;
        bar.compress = 2;
        bar.interval = 1;
        bar.open = s->open;
        bar.high = s->high;
        bar.low = s->low;
        bar.close = s->close;
        if (last) {
            bar.next_sdate = s->ymd;
            bar.next_stime = s->hhmmss;
        } else {
            bar.next_sdate = self[i + 1].ymd;
            bar.next_stime = self[i + 1].hhmmss;
        }

        oi = find_stamp(opp, nopp, &opp_at, px_key(s));
        if (oi >= 0) {
            const tr_wpair_pxbar_t *o = &opp[oi];
            bar.d3_date = o->ymd;
            bar.d3_bdate = o->ymd;
            bar.d3_time = o->hhmmss;
            bar.d3_compress = 2;
            bar.d3_interval = 1;
            bar.d3_open = o->open;
            bar.d3_high = o->high;
            bar.d3_low = o->low;
            bar.d3_close = o->close;
        }
        fi = find_stamp(fut, nfut, &fut_at, px_key(s));
        if (fi >= 0) {
            const tr_wpair_pxbar_t *f = &fut[fi];
            bar.d2_date = f->ymd;
            bar.d2_time = f->hhmmss;
            bar.d2_compress = 2;
            bar.d2_interval = 1;
            bar.d2_day_index = f->day_index;
            if (gap_has_prev && gap_has_today && f->ymd == gap_ymd) {
                bar.d2_has_gap = 1;
                bar.d2_prev_close = gap_prev;
                bar.d2_day_open = gap_open;
            }
            if (have_yday_range && have_day_range && f->ymd == gap_ymd &&
                day_hi > 0.0 && day_lo > 0.0 && yday_hi > 0.0 && yday_lo > 0.0 &&
                day_hi >= day_lo && yday_hi >= yday_lo) {
                bar.d2_range_valid = 1;
                bar.d2_today_range = day_hi - day_lo;
                bar.d2_yday_range = yday_hi - yday_lo;
            }
            if (sq != 0) {
                bar.sq_ready = sq[fi].ready;
                bar.sq_ratio = sq[fi].ratio;
                bar.sq_release = sq[fi].release;
                bar.sq_bars = sq[fi].n50;
                bar.sq_near = sq[fi].near;
            }
        }
        if (fed > 0) {
            apply_score(&bar, &g_wpair_score.out);
        }

        if (book != 0) {
            tr_yl_bar_t yb;
            memset(&yb, 0, sizeof(yb));
            yb.time = s->open_us / INT64_C(1000000);
            yb.open = s->open;
            yb.high = s->high;
            yb.low = s->low;
            yb.close = s->close;
            tr_yl_book_open(book, &yb);
        }
        if (tr_wpair_eval(st, &bar, &out) != 0) {
            free(sq);
            return -1;
        }
        if (book != 0 && out.order_kind != TR_WPAIR_ORDER_NONE &&
            (out.order_leg == 0 || out.order_leg == 1)) {
            tr_yl_order_t yo;
            memset(&yo, 0, sizeof(yo));
            yo.name = out.order_name != 0 ? out.order_name : "";
            yo.qty = out.order_qty;
            yo.price_type = TR_YL_MARKET;
            if (out.order_kind == TR_WPAIR_ORDER_ENTRY) {
                yo.action = st->side == TR_WPAIR_LONG ? TR_YL_BUY : TR_YL_SELL;
            } else {
                yo.action = st->side == TR_WPAIR_LONG ? TR_YL_EXIT_LONG : TR_YL_EXIT_SHORT;
            }
            tr_yl_book_submit(book, &yo);
        }
        if (book != 0) {
            tr_yl_book_close(book);
        }
        if (out.order_kind != TR_WPAIR_ORDER_NONE) {
            tr_wpair_event_t e;
            memset(&e, 0, sizeof(e));
            /* HTS는 시장가 주문을 다음 봉에 표시한다. 신호봉이 마지막이면 아직 체결봉이 없다. */
            e.time_sec = (last ? s->open_us : self[i + 1].open_us) / INT64_C(1000000);
            e.kind = out.order_kind;
            e.reason = out.order_reason;
            e.qty = out.order_qty;
            e.pending = last ? 1 : 0;
            e.contracts = out.contracts;
            e.name = out.order_name != 0 ? out.order_name : "";
            push_event(ev, cap, &kept, &total, &e);
        }
        if (out.order2_kind != TR_WPAIR_ORDER_NONE) {
            tr_wpair_event_t e;
            memset(&e, 0, sizeof(e));
            e.time_sec = (last ? s->open_us : self[i + 1].open_us) / INT64_C(1000000);
            e.kind = out.order2_kind;
            e.reason = out.order2_reason;
            e.qty = out.order2_qty;
            e.pending = last ? 1 : 0;
            e.contracts = out.contracts;
            e.name = out.order2_name != 0 ? out.order2_name : "";
            push_event(ev, cap, &kept, &total, &e);
        }
    }
    (void)kept;
    if (book != 0) {
        tr_yl_book_finish(book);
    }
    free(sq);
    return (int)total;
}

int tr_wpair_replay(tr_wpair_t *st, const tr_wpair_pxbar_t *self, size_t nself,
                    const tr_wpair_pxbar_t *opp, size_t nopp, const tr_wpair_pxbar_t *fut,
                    size_t nfut, const tr_ksscore_config_t *score_cfg, tr_wpair_event_t *ev,
                    size_t cap) {
    return replay_body(st, self, nself, opp, nopp, fut, nfut, score_cfg, ev, cap, 0);
}

int tr_wpair_fill(tr_wpair_t *st, const tr_wpair_pxbar_t *self, size_t nself,
                  const tr_wpair_pxbar_t *opp, size_t nopp, const tr_wpair_pxbar_t *fut,
                  size_t nfut, const tr_ksscore_config_t *score_cfg, tr_yl_book_t *book) {
    if (book == 0) {
        return -1;
    }
    return replay_body(st, self, nself, opp, nopp, fut, nfut, score_cfg, 0, 0, book);
}

static int minute_of_bar(int64_t hhmmss) {
    return (int)((hhmmss / 10000) * 60 + (hhmmss / 100) % 100);
}

static void push_width(double *hist, int *n, double width) {
    if (*n < 256) {
        (*n)++;
    }
    for (int i = *n - 1; i > 0; i--) {
        hist[i] = hist[i - 1];
    }
    hist[0] = width;
}

static double max_width(const double *hist, int n, int window) {
    double max = 0.0;
    int use = window < n ? window : n;
    for (int i = 0; i < use; i++) {
        if (hist[i] > max) {
            max = hist[i];
        }
    }
    return max;
}

void tr_wsq_default_config(tr_wsq_config_t *cfg) {
    if (cfg == 0) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->value_mult = 1.5;
    cfg->min_bars = 5;
    cfg->width_bars = 30;
    cfg->ratio_bars = 90;
    cfg->start_bar = 30;
    cfg->price_scale = 0.05;
}

int tr_wsq_eval(const tr_wpair_pxbar_t *fut, size_t n, const tr_wsq_config_t *cfg, tr_wsq_point_t *out) {
    tr_fxprof_t prof;
    double hist[256];
    int hist_n = 0;
    int session_bars = 0;
    int start_ok = 0;
    int prev_day = -1;
    int64_t prev_date = 0;
    int streak = 0;
    int prev_ready = 0;
    double prev_width = 0.0;
    int rel_min = -1;
    int64_t rel_date = 0;
    int n30 = 0;
    int n40 = 0;
    int n50 = 0;
    int n60 = 0;
    int begun = 0;
    tr_wsq_config_t fallback;

    if ((n > 0 && fut == 0) || (n > 0 && out == 0)) {
        return -1;
    }
    if (cfg == 0) {
        tr_wsq_default_config(&fallback);
        cfg = &fallback;
    }
    tr_fxprof_init(&prof);
    for (size_t i = 0; i < n; i++) {
        const tr_wpair_pxbar_t *b = &fut[i];
        const int day = b->day_index;
        const int reset = !begun || b->ymd != prev_date || day < prev_day || (day == 0 && prev_day != 0);
        tr_fxprof_input_t in;
        double width = 0.0;
        double span = 0.0;
        double ratio = 0.0;
        int valid = 0;
        int ready = 0;
        int prev_streak = streak;
        int minute = minute_of_bar(b->hhmmss);

        begun = 1;
        if (reset) {
            session_bars = 1;
            start_ok = day == 0 ? 1 : 0;
            streak = 0;
            prev_streak = 0;
            prev_ready = 0;
            prev_width = 0.0;
            rel_min = -1;
            rel_date = 0;
            n30 = n40 = n50 = n60 = 0;
            hist_n = 0;
        } else {
            session_bars++;
        }
        memset(&in, 0, sizeof(in));
        in.session_reset = reset;
        in.is_new_bar = true;
        in.bar_open = b->open_us;
        in.high = b->high;
        in.low = b->low;
        in.close = b->close;
        in.volume = b->volume;
        in.price_scale = cfg->price_scale > 0.0 ? cfg->price_scale : 0.05;
        in.value_mult = cfg->value_mult > 0.0 ? cfg->value_mult : 1.5;
        in.min_bars = cfg->min_bars > 0 ? cfg->min_bars : 5;
        in.period = cfg->width_bars > 0 ? cfg->width_bars : 30;
        tr_fxprof_eval(&prof, &in);
        valid = prof.out.valid;
        if (valid) {
            width = prof.out.hi1 - prof.out.lo1;
            if (width < 0.0) {
                width = 0.0;
            }
        }
        push_width(hist, &hist_n, width);
        {
            int ratio_bars = cfg->ratio_bars > 0 ? cfg->ratio_bars : 90;
            int window = session_bars < ratio_bars ? session_bars : ratio_bars;
            span = max_width(hist, hist_n, window);
        }
        if (span > 0.0) {
            ratio = width / span * 100.0;
        }
        {
            int start_bar = cfg->start_bar > 0 ? cfg->start_bar : 30;
            int width_bars = cfg->width_bars > 0 ? cfg->width_bars : 30;
            ready = start_ok && day >= start_bar && session_bars >= width_bars && valid && span > 0.0;
        }
        if (!ready) {
            n30 = n40 = n50 = n60 = 0;
            streak = 0;
            rel_min = -1;
        } else {
            n30 = ratio < 30.0 ? (reset ? 1 : n30 + 1) : 0;
            n40 = ratio < 40.0 ? (reset ? 1 : n40 + 1) : 0;
            n50 = ratio < 50.0 ? (reset ? 1 : n50 + 1) : 0;
            n60 = ratio < 60.0 ? (reset ? 1 : n60 + 1) : 0;
            if (ratio < 50.0) {
                streak = reset ? 1 : prev_streak + 1;
                rel_min = -1;
            } else {
                streak = 0;
                if (!reset && prev_ready && prev_streak >= 15 && width > prev_width) {
                    rel_min = minute;
                    rel_date = b->ymd;
                }
            }
        }
        out[i].ready = ready;
        out[i].ratio = ratio;
        out[i].release = ready && day >= 60 && rel_min >= 0 && b->ymd == rel_date && minute >= rel_min &&
                         minute - rel_min <= 30;
        out[i].n30 = ready && n30 > 0 ? n30 : 0;
        out[i].n40 = ready && n40 > 0 ? n40 : 0;
        out[i].n50 = ready && n50 > 0 ? n50 : 0;
        out[i].n60 = ready && n60 > 0 ? n60 : 0;
        out[i].near = ready && n50 >= 15 && ratio >= 45.0 && ratio < 50.0 && width > prev_width;
        prev_ready = ready;
        prev_width = width;
        prev_day = day;
        prev_date = b->ymd;
    }
    return 0;
}
