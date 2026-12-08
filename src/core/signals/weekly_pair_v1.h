#ifndef TR_WEEKLY_PAIR_V1_H
#define TR_WEEKLY_PAIR_V1_H

/* 위클리 옵션 페어 주문.
 * 양매수 V21: reference/yeslanguage/signals/#우드스탁_위클리_페어시스템_양매수.txt
 *   (2026-12-03). 손익은 신호 다음 1분 봉 시가. 1차 전 공통손절은 -20이 연속 2봉.
 *   1차 목표는 합산 +10. 진입이 압축이었다가 30분 안에 풀리면 +15.
 *   계산되는 15분 격차가 150pp 이상이면 신규 진입을 막는다.
 *   없는 분봉은 건너뛴다. 호가평탄반감30은 없다.
 *   1차 뒤에는 거래전체 +1%, +10%를 본 뒤의 +3%, 파란합산 40% 추적, 주도 종목 규칙을 쓴다.
 *   파란합산이 20%를 넘긴 뒤 3% 이하이면 잔량을 모두 판다.
 * 양매수 V34: 같은 계열의 이전 사슬.
 * 양매도 V3:  reference/yeslanguage/signals/#우드스탁_위클리_페어시스템_양매도.txt 704~1076.
 * V34와 양매도는 청산 사슬이 같고 V12 양매수는 1차 다음 봉부터 요일과 관계없이 2차 추적을 쓴다.
 * 양매도는 손익 부호와 진입 조건만 다르다.
 * 점수는 넣지 않는다. 삼선·이탈 값은 호출자가 tr_ksscore_eval 결과를 넘긴다.
 * 화면 시뮬은 tr_wpair_replay가 보유 1분봉을 다시 돌려 신호만 만든다.
 * 실주문·자동주문은 연결하지 않는다. 백테스트 신호다.
 *
 * 체결: 직전 봉이 낸 주문은 바로 다음 Index 봉의 시가에 체결된 뒤 그 봉의 식을 돈다.
 * 같은 Index 재평가는 체결 직후·식 이전으로 되돌린 뒤 주문을 다시 낸다.
 * 같은 봉 주문은 그 봉에서 포지션을 바꾸지 않는다.
 * Index가 한 칸이 아니면 직전 주문은 체결하지 않고 버린다. 청산 요청은 그 봉이 다시 낸다.
 */

#include <stddef.h>
#include <stdint.h>

#include "core/functions/ks_score_v1.h"

#define TR_WPAIR_LONG 1
#define TR_WPAIR_SHORT (-1)

#define TR_WPAIR_RULES_V34 0
#define TR_WPAIR_RULES_V45 1
#define TR_WPAIR_RULES_V12 2
#define TR_WPAIR_RULES_V13 3
#define TR_WPAIR_RULES_V16 4
#define TR_WPAIR_RULES_V20 5

#define TR_WPAIR_ORDER_NONE 0
#define TR_WPAIR_ORDER_ENTRY 1
#define TR_WPAIR_ORDER_EXIT_PART 2
#define TR_WPAIR_ORDER_EXIT_ALL 3

typedef struct {
    int trade_off; /* 매매종료. 1이면 신규 진입만 막는다 */
    double capital; /* 총투자금 */
    double take_pct; /* 익절률 */
    double stop_pct; /* 손절률 */
    int32_t entry_start_bar; /* 양매수 진입시작봉수 */
    int32_t afternoon_switch_bar; /* 양매수 오후전환봉수 */
    double morning_three_max; /* 오전삼선만남최대비율 */
    double afternoon_three_max; /* 오후삼선만남최대비율 */
    int64_t entry_start_time; /* 양매도 진입시작 HHMMSS */
    int64_t flat_time; /* 전량청산 HHMMSS */
    int meet_mode; /* 만남방식 1 범위, 2 종가 */
    int meet_count_mode; /* 콜풋만남 1 재만남, 2 겹친 분 */
    double tolerance; /* 허용오차 */
    int diag; /* 진단출력사용. 주문에는 영향 없다 */
    int split_exit; /* 분할청산 */
    double expiry_resid_pct; /* V34 만기잔량익절률 */
    int32_t resid_wait_min; /* V34 잔량익절대기분 */
    int32_t low_wait_min; /* 저수익대기분 */
    double low_pct; /* 저수익기준률 */
    double low_cut_pct; /* 저수익청산비율 */
    double low_rewiden; /* 저수익재악화폭 */
    int32_t low_recover_min; /* 저수익회복대기분 */
    int ruleset; /* TR_WPAIR_RULES_*. V12가 현재 양매수 원본 */
    int expiry_override; /* V45 만기당일지정 */
    int32_t early_second_min; /* V45 조기이차기준분 */
    double trail_interval; /* V45 이차추적간격. V20 1차 후 추적 간격 */
    double book_floor; /* V20 일차후최소보호율. 기본 1 */
    int32_t trail_wait_min; /* 입력은 남긴다. V21 파란 40 추적은 이 대기를 쓰지 않는다 */
    double lead_floor; /* V20 주도잔량보호여유율. 기본 1 */
    int32_t state_bars; /* V21 상태관찰봉수. 기본 15 */
    double state_ignore; /* V21 상태무시변화율. 기본 0 */
} tr_wpair_config_t;

/* 이 차트(Data1)와 상대(Data3), 선물 1분(Data2), 점수에서 읽은 값. */
typedef struct {
    int32_t index; /* Index */
    int64_t bdate; /* BDate YYYYMMDD */
    int64_t sdate; /* sDate */
    int64_t stime; /* sTime HHMMSS */
    int64_t next_sdate;
    int64_t next_stime;
    int compress; /* DataCompress. 1분은 2 */
    int interval; /* BarInterval. 1분은 1 */
    double open, high, low, close;
    int64_t d3_date, d3_time;
    int64_t d3_bdate; /* 반대 다리 영업일. 0이면 차트 영업일만 본다 */
    int d3_compress, d3_interval;
    double d3_open, d3_high, d3_low, d3_close;
    int64_t d2_date, d2_time;
    int d2_compress, d2_interval;
    int32_t d2_day_index;
    int calc_ready; /* 함수계산가능 */
    int three_ready; /* 삼선_목표준비 */
    double three_peak; /* 삼선_지속목표차_최고 */
    double three_ratio; /* 삼선_지속목표차_비율 */
    int break_ready; /* 이탈_삼선준비 */
    double two_max; /* 이탈_두구간최대가격범위 */
    double price_ratio; /* 이탈_두구간가격비율 */
    int d2_has_gap; /* 1이면 전일 종가와 당일 시가가 있다 */
    double d2_prev_close;
    double d2_day_open;
    int d2_range_valid; /* 1이면 오늘·어제 고가-저가가 있다 */
    double d2_today_range;
    double d2_yday_range;
    int sq_ready; /* 압준비. 1이면 개장 30분 이후 매물대 폭이 있다 */
    double sq_ratio; /* 압비율. 최근 90봉 최대폭 대비 백분율 */
    int sq_release; /* 예전 해제 30분 창. V22 진입은 이 값을 쓰지 않는다 */
    int sq_bars; /* 폭비율 50 미만이 이어진 봉수 */
    int sq_near; /* 15봉 이상, 비율 45 이상 50 미만, 폭이 직전 봉보다 큼 */
    int flat_valid; /* 평탄 카운트 유효. 0이면 호가 반감 청산 불가 */
    int flat_pos; /* 보호_위치Cnt */
    int flat_slope; /* 보호_기울기Cnt */
    int book_valid; /* 호가유효. 호가 잔량이 없는 봉은 0 */
    double book_score; /* 호가방향점수 */
} tr_wpair_bar_t;

typedef struct {
    int market_position; /* 양매수 1, 양매도 -1, 없음 0 */
    int32_t contracts;
    int order_kind;
    int32_t order_qty;
    int order_reason; /* 0 진입, 1·2·3·4·9·10·11·12·14 청산, 13 저수익 부분 */
    int order_leg; /* 0 양쪽, 1 콜(자측), 2 풋(상대) */
    const char *order_name;
    int order2_kind;
    int32_t order2_qty;
    int order2_reason;
    int order2_leg;
    const char *order2_name;
    double v20_book; /* 거래전체. 실현+잔량, 최초 원금 대비 */
    double v20_realized_pct;
    double v20_mtm_pct;
    double protect_line;
    int protect_on;
    double v21_guard;
    int v21_guard_on;
    double v21_trail;
    int v21_trail_on;
    int v21_flat_show; /* 양쪽이 다 청산된 뒤 지표를 0으로 둔다 */
    int entry_pending;
    int exit_req;
    int exit_reason;
    int used_today;
    int model_valid;
    int holding;
    int first_done;
    int first_pending;
    int32_t first_qty;
    int first_reason;
    int low_done;
    int low_pending;
    int32_t low_qty;
    double pair_pnl;
    double pair_pct;
    double self_resid_pct;
    double book_realized;
    double book_unreal;
    double book_total;
    double book_total_pct;
    int32_t book_qty;
    int32_t self_qty;
    int32_t opp_qty;
    double self_first;
    double opp_first;
    double self_entry;
    int32_t entry_elapsed;
    int32_t resid_elapsed;
    int32_t signal_bar;
    int trail_active; /* V45 만기 2차 추적 상태 */
    double trail_target;
    double trail_peak;
    double trail_protect;
    int meet_day; /* 콜풋 당일 만남 누적. 0이면 숨김 */
    int meet_sq; /* 현재 압축구간 만남. 압축이 아니면 0 */
    int meet_add; /* 이 봉의 새 만남 */
    int meet_hot; /* 종가 차이가 평균의 20% 초과 */
    int meet_show_day;
    int meet_show_sq;
    int buy_ready; /* 매수가능 준비. 주문 가능과 다름 */
    int gap_left;
    int sq_bars;
    int sq_near;
    int three_show;
    double three_ratio;
    int break_show;
    double break_ratio;
} tr_wpair_out_t;

/* 식의 Var. 봉 시작 복사용이며 포인터가 없다. */
typedef struct {
    int64_t saved_date;
    int32_t entry_fut_bar;
    int64_t entry_fut_date;
    int32_t entry_elapsed;
    int low_done;
    int low_pending;
    int32_t low_qty;
    int32_t low_prev_qty;
    int32_t book_qty;
    double book_realized;
    double book_unreal;
    double book_total;
    double book_total_pct;
    double book_principal;
    int used_today;
    int first_done;
    int first_pending;
    int32_t first_qty;
    int32_t first_prev_qty;
    int first_reason;
    double first_basis_pct;
    int32_t first_fut_bar;
    int64_t first_fut_date;
    int32_t resid_elapsed;
    int ratio_dipped;
    int holding;
    int exit_req;
    int model_valid;
    int32_t self_qty;
    int32_t opp_qty;
    double model_notional;
    double self_entry;
    double opp_entry;
    double self_first;
    double opp_first;
    int32_t signal_bar;
    int64_t signal_date;
    int64_t signal_time;
    int32_t open_target_min; /* 신호 시각의 다음 1분. 그 봉 시가만 손익 기준 */
    int64_t open_date;
    int64_t open_time;
    double rec_meet; /* 진입 신호의 공통 만남가격 */
    int64_t rec_date;
    int32_t rec_bar;
    int32_t rec_total;
    int32_t rec_loss;
    int rec_cur_loss;
    int32_t rec_fire_bar; /* 손실봉 부분청산을 낸 선물 봉. 그 봉의 1차 익절은 보류 */
    int entry_pending;
    int exit_reason;
    double pair_pnl;
    double pair_pct;
    double self_resid_pct;
    int market_position;
    int32_t contracts;
    int order_kind;
    int32_t order_qty;
    int order_reason;
    int order_leg; /* 0 양쪽, 1 콜, 2 풋 */
    const char *order_name;
    int order2_kind;
    int32_t order2_qty;
    int order2_reason;
    int order2_leg;
    const char *order2_name;
    int32_t pos_self;
    int32_t pos_opp;
    int32_t prev_pos_self;
    int32_t prev_pos_opp;
    double v20_realized_self;
    double v20_realized_opp;
    double v20_book;
    double v20_realized_pct;
    double v20_mtm_pct;
    int v20_book_ok;
    int v20_profit;
    int v20_solo_on;
    double v20_solo_high;
    double v20_floor;
    int v20_flat;
    int v20_opp_wait;
    int v20_pre_exit;
    int v20_lead; /* 0 없음, 1 콜, 2 풋 */
    int v20_lead_part;
    double v20_lead_peak;
    int v20_trail_fire;
    double v18_trail_high;
    double v18_trail_line;
    int v21_goal15;
    int v21_entry_sq;
    int v21_entry_tight;
    int v21_broke20;
    int v21_arm20;
    int v21_arm15;
    int v21_cross_done;
    int v21_candidate;
    int v21_blue_ok;
    double v21_blue;
    int v21_had;
    int v21_guard_on;
    double v21_guard;
    int v21_trail_on;
    double v21_trail;
    int v21_ring_n;
    int64_t v21_ring_date;
    int32_t v21_ring_min[64];
    double v21_ring_c[64];
    double v21_ring_p[64];
    int v20_asym;
    int v20_self_loser;
    int v20_opp_loser;
    int32_t v20_opp_cut;
    double protect_line;
    int protect_on;
    int trail_active;
    double trail_target;
    double trail_peak;
    double trail_protect;
    int three40_watch; /* 진입 후 삼선 비율을 한 번이라도 봤으면 1 */
    int three40_hit; /* 그 비율이 40 이상인 적이 있으면 1 */
    int64_t low_obs_date;
    int32_t low_obs_bar;
    int low_hist_n;
    double low_cur, low_p1, low_p2, low_p3, low_p4, low_p5;
    int low_drop_ok;
    int low_extra_done;
    int32_t low_extra_bar;
    double low_extra_peak;
    int32_t low_extra_wait;
    int low_extra_ok;
    int64_t high_date;
    int32_t morn_hi_self;
    int32_t morn_hi_opp;
    int high_block; /* 오전 고가 20 초과가 한쪽이라도 3봉이면 그날 진입 금지 */
    int morn_hi_any; /* 오전 고가 20 초과가 한 봉이라도 있으면 오전 진입 금지, 오후 삼선 상한 70 */
    int entry_path; /* V12 양매수 1 삼선, 2 압축. 0이면 이전 주문명 */
    /* V16. 사유 19 호가평탄반감30은 주문하지 않는다. */
    int v9_saw10;
    int v9_early_done;
    int v9_book_done;
    int v9_time_done; /* 시간계열 30% 거래당 1회 */
    int v9_saw_m10; /* 진입 후 합산 <= -10 */
    int v9_follow_done;
    int32_t v9_follow_min;
    int64_t v9_follow_date;
    int32_t v9_prev_qty;
    int range_block;
    int range_bar_block;
    int64_t range_date;
    int v9_lead;
    int v9_book_with;
    int v9_book_flip;
    int32_t v9_book_min;
    int64_t v9_book_date;
    int v9_full_cut;
    int v9_recovering;
    int32_t v9_full_qty;
    int32_t v9_entry_min;
    int64_t v9_entry_date;
    double v9_peak;
    int32_t v9_peak_min;
    double v9_trough;
    double v9_recover_high;
    int32_t v9_obs;
    int32_t v9_loss;
    int v9_hist_n;
    int32_t v9_last_bar;
    int64_t v9_hist_date;
    double v9_p[6];
    int32_t v9_m[6];
    /* V16. 격차 창은 포지션과 별개로 당일 1분봉을 쌓는다. */
    int v16_stop_run;
    int v16_stop_prev;
    int v16_saw30;
    int pre10; /* V13: 1차 전 합산 +10 도달 */
    int v16_single;
    int32_t v16_single_bar;
    double v16_half;
    int32_t v16_guard_min;
    int64_t v16_guard_date;
    double v16_guard_peak;
    double v16_guard_line;
    double v16_guard_line_prev;
    int v16_guard_run;
    int v16_guard_run_prev;
    int32_t v16_guard_seen;
    int v16_guard_allow;
    int32_t v16_sig_bar;
    /* V20. 각 다리 최근 60개 시각. 없는 분은 남기고 계산되는 격차만 본다. */
    double gap_c[60];
    double gap_p[60];
    int32_t gap_c_min[60];
    int32_t gap_p_min[60];
    int64_t gap_sdate;
    int64_t gap_bdate;
    int gap_nc;
    int gap_np;
    int gap_entry;
    int gap_left; /* 격차 150이 남은 분. 0이면 강조 없음 */
    /* V22 압축 진입. 직전 봉 말의 값이며 같은 봉을 다시 계산하면 복원된다. */
    int v22_ok;
    int64_t v22_date;
    int v22_minute;
    int32_t v22_day;
    int v22_start;
    int v22_count;
    int v22_prev_meet;
    int v22_last;
    int v22_long_open; /* 장기장시작분. 당일 0번 봉의 분. 없으면 -1 */
    int v22_long_sq;   /* 장기압축시작분. 폭비율 50 미만이 이어진 시작. 없으면 -1 */
    int v22_gap; /* 이번 봉의 만남간격. 직전 만남이 없으면 -1 */
    int buy_ready;
    int meet_day;
    int meet_sq;
    int meet_prev;
    int meet_prev_sq;
    int meet_add;
    int meet_hot;
    int meet_show_day;
    int meet_show_sq;
    int disp_three;
    double disp_three_ratio;
    int disp_break;
    double disp_break_ratio;
    int disp_sq_bars;
    int disp_sq_near;
    int meet_inited;
    int64_t meet_bdate;
} tr_wpair_rt;

typedef struct {
    int side;
    tr_wpair_config_t cfg; /* 봉 사이에 바꿔도 된다 */
    tr_wpair_rt now;
    tr_wpair_rt checkpoint;
    int32_t bar_index;
    int has_bar;
} tr_wpair_t;

void tr_wpair_default_config(tr_wpair_config_t *cfg);

/* side는 TR_WPAIR_LONG 또는 TR_WPAIR_SHORT. 실패 시 -1. */
int tr_wpair_init(tr_wpair_t *st, int side, const tr_wpair_config_t *cfg);

/* 실패 시 -1. out은 NULL이면 상태만 갱신한다. */
int tr_wpair_eval(tr_wpair_t *st, const tr_wpair_bar_t *bar, tr_wpair_out_t *out);

/* 체결 없는 분도 격차 시계에 넣는다. 가격 0은 그 다리를 건너뛴다. */
void tr_wpair_note_px(tr_wpair_t *st, int64_t sdate, int64_t bdate, int64_t hhmmss,
                      double self_px, double opp_px);

/* 오래된 봉이 앞이다. 시각·가격은 호출자가 맞춘다. day_index는 선물 봉의 당일 순번(0부터). */
typedef struct {
    int64_t open_us;
    int64_t ymd;
    int64_t hhmmss;
    int32_t day_index;
    double open, high, low, close, volume;
    int book_on; /* 1이면 이 분봉의 매수·매도 잔량 합이 있다 */
    double bid_qty;
    double ask_qty;
} tr_wpair_pxbar_t;

/* 신호봉에서 새로 낸 주문. name은 리터럴이라 반환 뒤에도 유효하다. */
typedef struct {
    int64_t time_sec; /* 체결봉 시작, unix 초. 다음 봉이 없으면 신호봉 */
    int kind;
    int reason;
    int32_t qty;
    int pending; /* 1이면 다음 봉이 없어 아직 체결되지 않음 */
    int32_t contracts; /* 이 봉의 식 이후 잔량. 이 주문은 아직 미체결 */
    const char *name;
} tr_wpair_event_t;

/* st는 init된 상태다. 호출할 때마다 그 설정으로 처음부터 다시 계산한다.
 * 자기 봉이 Index다. 자기 봉 이전에 열린 선물 봉은 점수에 먼저 넣는다.
 * 상대·선물 시각이 자기 봉과 같지 않으면 그 다리는 없는 것으로 둔다.
 * 마지막 봉이 낸 주문은 체결하지 않고 pending으로 남긴다.
 * 성공 시 신호 개수(cap보다 클 수 있다). ev에는 시간순으로 최근 cap개.
 * score_cfg가 NULL이면 틱 0.05 기본값. 실패 시 -1. */
/* 선물 1분봉의 매물대 압축. out은 n개. 실패 시 -1. */
typedef struct {
    int ready;
    double ratio;
    int release;
    int near;
    int n30, n40, n50, n60;
} tr_wsq_point_t;

/* 압축비교 입력. 페어 원본은 이 기본값을 식 안에 고정한다.
 * price_scale은 Data2 코스피200 선물 PriceScale 0.05. */
typedef struct {
    double value_mult;
    int32_t min_bars;
    int32_t width_bars;
    int32_t ratio_bars;
    int32_t start_bar;
    double price_scale;
} tr_wsq_config_t;

void tr_wsq_default_config(tr_wsq_config_t *cfg);
int tr_wsq_eval(const tr_wpair_pxbar_t *fut, size_t n, const tr_wsq_config_t *cfg, tr_wsq_point_t *out);

int tr_wpair_replay(tr_wpair_t *st, const tr_wpair_pxbar_t *self, size_t nself,
                    const tr_wpair_pxbar_t *opp, size_t nopp, const tr_wpair_pxbar_t *fut,
                    size_t nfut, const tr_ksscore_config_t *score_cfg, tr_wpair_event_t *ev,
                    size_t cap);

/* eval이 낸 AtMarket을 장부에 넣는다. 체결 시각, 이름, 수량은 replay 이벤트와 같다. */
struct tr_yl_book;
int tr_wpair_fill(tr_wpair_t *st, const tr_wpair_pxbar_t *self, size_t nself,
                  const tr_wpair_pxbar_t *opp, size_t nopp, const tr_wpair_pxbar_t *fut,
                  size_t nfut, const tr_ksscore_config_t *score_cfg, struct tr_yl_book *book);

#endif
