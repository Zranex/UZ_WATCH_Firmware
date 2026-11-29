#include "app_activity.hpp"
extern const lv_image_dsc_t icon_activity;
#include "pedometer_task.h"
#include "esp_log.h"
#include <stdio.h>

#define DAILY_STEP_GOAL 10000U
#define CHART_MAX_BAR_H 116

static const char* kTrShortDay[7] = { "Pz", "Pt", "Sa", "Ca", "Pe", "Cu", "Ct" };

AppActivity::AppActivity() : esp_brookesia::systems::phone::App("Aktivite", &icon_activity, true) {
}

AppActivity::~AppActivity() {
}

void AppActivity::on_back_clicked(lv_event_t* e) {
    AppActivity* app = (AppActivity*)lv_event_get_user_data(e);
    if (app) {
        lv_async_call([](void* data) {
            AppActivity* a = (AppActivity*)data;
            if (a) a->request_close();
        }, app);
    }
}

static void format_compact_steps(uint32_t steps, char* out, size_t max_len) {
    if (steps >= 10000) {
        snprintf(out, max_len, "%.1fK", (float)steps / 1000.0f);
    } else if (steps >= 1000) {
        snprintf(out, max_len, "%.1fK", (float)steps / 1000.0f);
    } else {
        snprintf(out, max_len, "%lu", (unsigned long)steps);
    }
}

bool AppActivity::run() {
    if (_bg_obj != nullptr) {
        return true;
    }

    lv_obj_t* parent = lv_scr_act();

    _bg_obj = lv_obj_create(parent);
    lv_obj_set_size(_bg_obj, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(_bg_obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(_bg_obj, lv_color_hex(0x000000), 0);
    lv_obj_set_style_border_width(_bg_obj, 0, 0);
    lv_obj_set_style_radius(_bg_obj, 0, 0);
    lv_obj_set_style_pad_all(_bg_obj, 0, 0);
    lv_obj_clear_flag(_bg_obj, LV_OBJ_FLAG_SCROLLABLE);

    // 1. Top Header: Back (<) | Title | Goal % Badge
    lv_obj_t* btn_back = lv_obj_create(_bg_obj);
    lv_obj_add_flag(btn_back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(btn_back, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(btn_back, 0, 0);
    lv_obj_set_size(btn_back, 40, 40);
    lv_obj_align(btn_back, LV_ALIGN_TOP_LEFT, 18, 12);
    lv_obj_set_style_radius(btn_back, 10, 0);
    lv_obj_set_style_bg_color(btn_back, lv_color_hex(0x111827), 0);
    lv_obj_set_style_border_color(btn_back, lv_color_hex(0x334155), 0);
    lv_obj_set_style_border_width(btn_back, 1, 0);
    lv_obj_set_style_shadow_width(btn_back, 0, 0);
    lv_obj_add_event_cb(btn_back, on_back_clicked, LV_EVENT_CLICKED, this);

    lv_obj_t* lbl_back = lv_label_create(btn_back);
    lv_obj_set_style_text_font(lbl_back, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(lbl_back, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(lbl_back, LV_SYMBOL_LEFT);
    lv_obj_center(lbl_back);

    lv_obj_t* title = lv_label_create(_bg_obj);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xF8FAFC), 0);
    lv_label_set_text(title, "AKTIVITE // 7 GUN");
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 68, 20);

    _label_goal_badge = lv_label_create(_bg_obj);
    lv_obj_set_style_text_font(_label_goal_badge, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(_label_goal_badge, lv_color_hex(0x00E676), 0);
    lv_label_set_text(_label_goal_badge, "%0");
    lv_obj_align(_label_goal_badge, LV_ALIGN_TOP_RIGHT, -20, 22);

    // 2. Hero Left: Neon-Green Daily Goal Arc (168x168)
    _arc_steps = lv_arc_create(_bg_obj);
    lv_obj_set_size(_arc_steps, 168, 168);
    lv_arc_set_rotation(_arc_steps, 270);
    lv_arc_set_bg_angles(_arc_steps, 0, 360);
    lv_arc_set_range(_arc_steps, 0, DAILY_STEP_GOAL);
    lv_obj_remove_style(_arc_steps, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(_arc_steps, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(_arc_steps, 22, 62);

    lv_obj_set_style_arc_color(_arc_steps, lv_color_hex(0x0F291A), LV_PART_MAIN);
    lv_obj_set_style_arc_width(_arc_steps, 16, LV_PART_MAIN);
    lv_obj_set_style_arc_color(_arc_steps, lv_color_hex(0x00E676), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(_arc_steps, 16, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(_arc_steps, true, LV_PART_INDICATOR);

    _label_steps = lv_label_create(_arc_steps);
    lv_obj_set_style_text_font(_label_steps, &lv_font_montserrat_30, 0);
    lv_obj_set_style_text_color(_label_steps, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(_label_steps, "0");
    lv_obj_align(_label_steps, LV_ALIGN_CENTER, 0, -10);

    _label_pct = lv_label_create(_arc_steps);
    lv_obj_set_style_text_font(_label_pct, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(_label_pct, lv_color_hex(0x86EFAC), 0);
    lv_label_set_text(_label_pct, "ADIM / 10K");
    lv_obj_align(_label_pct, LV_ALIGN_CENTER, 0, 20);

    // 3. Hero Right: 3 Compact Live Stat Cards (Distance / Calories / 7-Day Avg)
    auto make_stat_card = [&](int y_pos, const char* hdr, uint32_t accent, lv_obj_t** out_val) {
        lv_obj_t* card = lv_obj_create(_bg_obj);
        lv_obj_set_size(card, 184, 50);
        lv_obj_set_pos(card, 206, y_pos);
        lv_obj_set_style_radius(card, 12, 0);
        lv_obj_set_style_bg_color(card, lv_color_hex(0x0A0F1A), 0);
        lv_obj_set_style_border_color(card, lv_color_hex(0x1E293B), 0);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_shadow_width(card, 0, 0);
        lv_obj_set_style_pad_hor(card, 12, 0);
        lv_obj_set_style_pad_ver(card, 5, 0);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t* lh = lv_label_create(card);
        lv_obj_set_style_text_font(lh, &lv_font_montserrat_10, 0);
        lv_obj_set_style_text_color(lh, lv_color_hex(0x94A3B8), 0);
        lv_label_set_text(lh, hdr);
        lv_obj_align(lh, LV_ALIGN_TOP_LEFT, 0, 0);

        lv_obj_t* lv = lv_label_create(card);
        lv_obj_set_style_text_font(lv, &lv_font_montserrat_18, 0);
        lv_obj_set_style_text_color(lv, lv_color_hex(accent), 0);
        lv_label_set_text(lv, "0");
        lv_obj_align(lv, LV_ALIGN_BOTTOM_LEFT, 0, 0);
        *out_val = lv;
    };

    make_stat_card(64,  "MESAFE",     0x38BDF8, &_label_dist);
    make_stat_card(121, "KALORI",     0xFB923C, &_label_kcal);
    make_stat_card(178, "7 GUN ORT.", 0x34D399, &_label_avg);

    // 4. Lower Section: Framed 7-Day Step Bar Chart Card (374x236)
    lv_obj_t* chart_card = lv_obj_create(_bg_obj);
    lv_obj_set_size(chart_card, 374, 236);
    lv_obj_set_pos(chart_card, 18, 246);
    lv_obj_set_style_radius(chart_card, 16, 0);
    lv_obj_set_style_bg_color(chart_card, lv_color_hex(0x070B12), 0);
    lv_obj_set_style_border_color(chart_card, lv_color_hex(0x1E293B), 0);
    lv_obj_set_style_border_width(chart_card, 2, 0);
    lv_obj_set_style_shadow_width(chart_card, 0, 0);
    lv_obj_set_style_pad_all(chart_card, 0, 0);
    lv_obj_clear_flag(chart_card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* ch_hdr = lv_label_create(chart_card);
    lv_obj_set_style_text_font(ch_hdr, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(ch_hdr, lv_color_hex(0xCBD5E1), 0);
    lv_label_set_text(ch_hdr, "SON 7 GUN ADIM GRAFIGI");
    lv_obj_set_pos(ch_hdr, 14, 12);

    _label_chart_scale = lv_label_create(chart_card);
    lv_obj_set_style_text_font(_label_chart_scale, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(_label_chart_scale, lv_color_hex(0x64748B), 0);
    lv_label_set_text(_label_chart_scale, "HEDEF: 10K");
    lv_obj_align(_label_chart_scale, LV_ALIGN_TOP_RIGHT, -14, 12);

    // Subtle baseline divider above day labels
    lv_obj_t* base_line = lv_obj_create(chart_card);
    lv_obj_set_size(base_line, 346, 2);
    lv_obj_set_pos(base_line, 12, 196);
    lv_obj_set_style_bg_color(base_line, lv_color_hex(0x1E293B), 0);
    lv_obj_set_style_border_width(base_line, 0, 0);
    lv_obj_set_style_radius(base_line, 1, 0);

    // 7 Vertical Columns (evenly distributed across 370px inner width)
    for (int i = 0; i < 7; i++) {
        int col_x = 14 + i * 50; // 7 * 50 = 350px (cols 14..364)

        // Bar track background
        lv_obj_t* track = lv_obj_create(chart_card);
        lv_obj_set_size(track, 32, CHART_MAX_BAR_H);
        lv_obj_set_pos(track, col_x + 6, 74);
        lv_obj_set_style_radius(track, 8, 0);
        lv_obj_set_style_bg_color(track, lv_color_hex(0x0F172A), 0);
        lv_obj_set_style_border_width(track, 0, 0);
        lv_obj_set_style_pad_all(track, 0, 0);
        lv_obj_clear_flag(track, LV_OBJ_FLAG_SCROLLABLE);

        // Dynamic bar fill (anchored to bottom of track)
        _bar_fill[i] = lv_obj_create(track);
        lv_obj_set_size(_bar_fill[i], 32, 6);
        lv_obj_align(_bar_fill[i], LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_radius(_bar_fill[i], 7, 0);
        lv_obj_set_style_bg_color(_bar_fill[i], lv_color_hex(i == 6 ? 0x00E676 : 0x38BDF8), 0);
        lv_obj_set_style_border_width(_bar_fill[i], 0, 0);

        // Numeric value label above bar
        _bar_val[i] = lv_label_create(chart_card);
        lv_obj_set_width(_bar_val[i], 46);
        lv_obj_set_pos(_bar_val[i], col_x - 1, 52);
        lv_obj_set_style_text_align(_bar_val[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(_bar_val[i], &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(_bar_val[i], lv_color_hex(i == 6 ? 0x00E676 : 0x94A3B8), 0);
        lv_label_set_text(_bar_val[i], "0");

        // Weekday label below baseline
        _bar_day[i] = lv_label_create(chart_card);
        lv_obj_set_width(_bar_day[i], 46);
        lv_obj_set_pos(_bar_day[i], col_x - 1, 204);
        lv_obj_set_style_text_align(_bar_day[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(_bar_day[i], &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(_bar_day[i], lv_color_hex(i == 6 ? 0x00E676 : 0xCBD5E1), 0);
        lv_label_set_text(_bar_day[i], i == 6 ? "BUG" : "--");
    }

    refresh_ui();
    _timer = lv_timer_create(timer_cb, 1000, this);
    return true;
}

void AppActivity::refresh_ui() {
    if (!_bg_obj) return;

    pedometer_day_record_t days[7];
    pedometer_get_7day_history(days);

    uint32_t today_steps = days[6].steps;
    uint32_t max_steps = 0;
    uint32_t sum_steps = 0;
    int active_days = 0;
    for (int i = 0; i < 7; i++) {
        if (days[i].steps > max_steps) max_steps = days[i].steps;
        sum_steps += days[i].steps;
        if (days[i].steps > 0 || i == 6) active_days++;
    }
    uint32_t avg_steps = (active_days > 0) ? (sum_steps / (uint32_t)active_days) : 0;

    // Update Hero Ring & Goal %
    uint32_t goal_pct = (today_steps * 100U) / DAILY_STEP_GOAL;
    if (_arc_steps) {
        lv_arc_set_value(_arc_steps, (today_steps > DAILY_STEP_GOAL) ? DAILY_STEP_GOAL : today_steps);
    }
    if (_label_steps) {
        lv_label_set_text_fmt(_label_steps, "%lu", (unsigned long)today_steps);
    }
    if (_label_goal_badge) {
        lv_label_set_text_fmt(_label_goal_badge, "%%%lu HEDEF", (unsigned long)goal_pct);
    }

    // Distance (~0.75m/step) & Calories (~0.04 kcal/step) & 7d Avg
    if (_label_dist) {
        float km = (float)today_steps * 0.00075f;
        lv_label_set_text_fmt(_label_dist, "%.2f km", km);
    }
    if (_label_kcal) {
        uint32_t kcal = (uint32_t)((float)today_steps * 0.04f + 0.5f);
        lv_label_set_text_fmt(_label_kcal, "%lu kcal", (unsigned long)kcal);
    }
    if (_label_avg) {
        lv_label_set_text_fmt(_label_avg, "%lu adim", (unsigned long)avg_steps);
    }

    // Dynamic smart Y-scale so even low step counts remain clearly visible while scaling cleanly up to 10K+
    uint32_t scale_max = DAILY_STEP_GOAL;
    if (max_steps < 500) scale_max = (max_steps > 50) ? (max_steps + max_steps / 4) : 100;
    else if (max_steps < 2500) scale_max = 2500;
    else if (max_steps < 5000) scale_max = 5000;
    else if (max_steps > DAILY_STEP_GOAL) scale_max = max_steps;

    if (_label_chart_scale) {
        char sb[24];
        format_compact_steps(scale_max, sb, sizeof(sb));
        lv_label_set_text_fmt(_label_chart_scale, "OLCEK: %s", sb);
    }

    for (int i = 0; i < 7; i++) {
        uint32_t s = days[i].steps;
        int h = (s == 0) ? 4 : (int)((s * (uint32_t)CHART_MAX_BAR_H) / scale_max);
        if (s > 0 && h < 8) h = 8;
        if (h > CHART_MAX_BAR_H) h = CHART_MAX_BAR_H;

        if (_bar_fill[i]) {
            lv_obj_set_height(_bar_fill[i], h);
            lv_obj_align(_bar_fill[i], LV_ALIGN_BOTTOM_MID, 0, 0);
            uint32_t col = 0x1E293B;
            if (i == 6) col = 0x00E676;                         // Today: bright neon green
            else if (s >= DAILY_STEP_GOAL) col = 0x22C55E;      // Past goal met: emerald
            else if (s > 0) col = 0x38BDF8;                     // Past active day: sky cyan
            lv_obj_set_style_bg_color(_bar_fill[i], lv_color_hex(col), 0);
        }
        if (_bar_val[i]) {
            char vb[16];
            format_compact_steps(s, vb, sizeof(vb));
            lv_label_set_text(_bar_val[i], vb);
        }
        if (_bar_day[i]) {
            if (i == 6) {
                lv_label_set_text(_bar_day[i], "BUG");
            } else {
                lv_label_set_text(_bar_day[i], kTrShortDay[days[i].wday % 7]);
            }
        }
    }
}

bool AppActivity::back() {
    return notifyCoreClosed();
}

bool AppActivity::close() {
    if (_timer) {
        lv_timer_delete(_timer);
        _timer = nullptr;
    }
    if (_bg_obj) {
        lv_obj_delete_async(_bg_obj);
        _bg_obj = nullptr;
    }
    _arc_steps = nullptr;
    _label_steps = nullptr;
    _label_pct = nullptr;
    _label_goal_badge = nullptr;
    _label_dist = nullptr;
    _label_kcal = nullptr;
    _label_avg = nullptr;
    _label_chart_scale = nullptr;
    for (int i = 0; i < 7; i++) {
        _bar_fill[i] = nullptr;
        _bar_val[i] = nullptr;
        _bar_day[i] = nullptr;
    }
    return true;
}

void AppActivity::timer_cb(lv_timer_t* t) {
    AppActivity* app = (AppActivity*)t->user_data;
    if (app) {
        app->refresh_ui();
    }
}
