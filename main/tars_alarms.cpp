#include "tars_alarms.hpp"
#include "app_tars.hpp"
#include "app_local_music.hpp"
#include "bsp/esp-bsp.h"
#include "bsp_board_extra.h"
#include "display_manager.h"
#include "esp_codec_dev.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "lvgl.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>

extern "C" {
#include "rtc_lib.h"
}

extern esp_codec_dev_handle_t spk_codec_dev;

static const char* TAG = "TarsAlarms";

#define TARS_ALARM_MAX       8
#define TARS_ALARM_NVS_NS    "tars_alm"
#define TARS_ALARM_NVS_KEY   "slots_v1"

struct TarsAlarmSlot {
    uint8_t active;
    uint8_t is_clock;       // 0 = countdown timer, 1 = wall-clock RTC alarm
    uint8_t hour;           // Display HH (for clock) or original duration display
    uint8_t minute;         // Display MM
    int64_t target_epoch;   // Unix epoch seconds when RTC is valid (persists across reboots!)
    int64_t target_mono_us; // Fallback monotonic target if RTC wasn't valid (countdown only)
    char    label[48];
};

static TarsAlarmSlot s_slots[TARS_ALARM_MAX];
static portMUX_TYPE s_alm_mux = portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t s_alm_timer = nullptr;
static bool s_alm_inited = false;

static TaskHandle_t s_ring_task = nullptr;
static volatile bool s_ringing = false;
static lv_obj_t* s_ring_modal = nullptr;
static char s_ring_label[64] = {0};
static bool s_ring_is_clock = false;

static void alm_ascii_clean(char* dst, const char* src, size_t max_len) {
    if (!dst || max_len == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0, o = 0;
    while (src[i] && o + 1 < max_len) {
        unsigned char c = (unsigned char)src[i];
        if (c == 0xC3 && src[i + 1]) {
            unsigned char c2 = (unsigned char)src[i + 1];
            if (c2 == 0xA7) { dst[o++] = 'c'; i += 2; continue; }
            if (c2 == 0x87) { dst[o++] = 'C'; i += 2; continue; }
            if (c2 == 0xB6) { dst[o++] = 'o'; i += 2; continue; }
            if (c2 == 0x96) { dst[o++] = 'O'; i += 2; continue; }
            if (c2 == 0xBC) { dst[o++] = 'u'; i += 2; continue; }
            if (c2 == 0x9C) { dst[o++] = 'U'; i += 2; continue; }
            i += 2; continue;
        } else if (c == 0xC4 && src[i + 1]) {
            unsigned char c2 = (unsigned char)src[i + 1];
            if (c2 == 0x9F) { dst[o++] = 'g'; i += 2; continue; }
            if (c2 == 0x9E) { dst[o++] = 'G'; i += 2; continue; }
            if (c2 == 0xB1) { dst[o++] = 'i'; i += 2; continue; }
            if (c2 == 0xB0) { dst[o++] = 'I'; i += 2; continue; }
            i += 2; continue;
        } else if (c == 0xC5 && src[i + 1]) {
            unsigned char c2 = (unsigned char)src[i + 1];
            if (c2 == 0x9F) { dst[o++] = 's'; i += 2; continue; }
            if (c2 == 0x9E) { dst[o++] = 'S'; i += 2; continue; }
            i += 2; continue;
        } else if (c >= 0x80) {
            i++; continue;
        }
        if (c == '\r' || c == '\n') c = ' ';
        dst[o++] = (char)c;
        i++;
    }
    while (o > 0 && dst[o - 1] == ' ') o--;
    dst[o] = '\0';
}

static int64_t alm_now_epoch(void) {
    struct tm ti = {};
    if (rtc_get_time(&ti) == ESP_OK && ti.tm_year >= 124) {
        ti.tm_isdst = -1;
        time_t t = mktime(&ti);
        if (t > 1700000000) return (int64_t)t;
    }
    return 0;
}

static void alm_save_nvs(void) {
    TarsAlarmSlot snap[TARS_ALARM_MAX];
    portENTER_CRITICAL(&s_alm_mux);
    memcpy(snap, s_slots, sizeof(snap));
    portEXIT_CRITICAL(&s_alm_mux);

    nvs_handle_t h;
    if (nvs_open(TARS_ALARM_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, TARS_ALARM_NVS_KEY, snap, sizeof(snap));
        nvs_commit(h);
        nvs_close(h);
    }
}

static void alm_load_nvs(void) {
    nvs_handle_t h;
    if (nvs_open(TARS_ALARM_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        TarsAlarmSlot loaded[TARS_ALARM_MAX] = {};
        size_t sz = sizeof(loaded);
        if (nvs_get_blob(h, TARS_ALARM_NVS_KEY, loaded, &sz) == ESP_OK && sz == sizeof(loaded)) {
            int64_t now_ep = alm_now_epoch();
            portENTER_CRITICAL(&s_alm_mux);
            for (int i = 0; i < TARS_ALARM_MAX; i++) {
                if (loaded[i].active) {
                    // Drop already-expired items (>60s old) or mono-only timers after reboot
                    if (loaded[i].target_epoch <= 0 || (now_ep > 0 && loaded[i].target_epoch < now_ep - 60)) {
                        loaded[i].active = 0;
                    } else {
                        loaded[i].target_mono_us = 0;
                    }
                }
            }
            memcpy(s_slots, loaded, sizeof(s_slots));
            portEXIT_CRITICAL(&s_alm_mux);
        }
        nvs_close(h);
    }
}

static void create_alarm_modal_ui(const char* title, const char* body) {
    if (!bsp_display_lock(600)) return;

    if (s_ring_modal) {
        lv_obj_del(s_ring_modal);
        s_ring_modal = nullptr;
    }

    s_ring_modal = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_ring_modal, 368, 344);
    lv_obj_center(s_ring_modal);
    lv_obj_set_style_radius(s_ring_modal, 22, 0);
    lv_obj_set_style_bg_color(s_ring_modal, lv_color_hex(0x090D16), 0);
    lv_obj_set_style_border_color(s_ring_modal, lv_color_hex(0xFB923C), 0);
    lv_obj_set_style_border_width(s_ring_modal, 3, 0);
    lv_obj_set_style_shadow_width(s_ring_modal, 0, 0);
    lv_obj_clear_flag(s_ring_modal, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* icon = lv_label_create(s_ring_modal);
    lv_obj_set_style_text_font(icon, &lv_font_montserrat_36, 0);
    lv_obj_set_style_text_color(icon, lv_color_hex(0xFB923C), 0);
    lv_label_set_text(icon, LV_SYMBOL_BELL);
    lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 14);

    lv_obj_t* t_lbl = lv_label_create(s_ring_modal);
    lv_obj_set_style_text_font(t_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(t_lbl, lv_color_hex(0xF8FAFC), 0);
    lv_label_set_text(t_lbl, title ? title : "TARS HATIRLATICI");
    lv_obj_align(t_lbl, LV_ALIGN_TOP_MID, 0, 62);

    lv_obj_t* b_lbl = lv_label_create(s_ring_modal);
    lv_obj_set_width(b_lbl, 316);
    lv_label_set_long_mode(b_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(b_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(b_lbl, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(b_lbl, lv_color_hex(0x38BDF8), 0);
    lv_label_set_text(b_lbl, (body && body[0]) ? body : "Sure doldu Eymen!");
    lv_obj_align(b_lbl, LV_ALIGN_CENTER, 0, -14);

    // Snooze +5 dk button
    lv_obj_t* btn_snz = lv_btn_create(s_ring_modal);
    lv_obj_set_size(btn_snz, 270, 50);
    lv_obj_align(btn_snz, LV_ALIGN_BOTTOM_MID, 0, -80);
    lv_obj_set_style_radius(btn_snz, 14, 0);
    lv_obj_set_style_bg_color(btn_snz, lv_color_hex(0x1E293B), 0);
    lv_obj_set_style_border_color(btn_snz, lv_color_hex(0x38BDF8), 0);
    lv_obj_set_style_border_width(btn_snz, 2, 0);
    lv_obj_set_style_shadow_width(btn_snz, 0, 0);
    lv_obj_add_event_cb(btn_snz, [](lv_event_t* e) {
        (void)e;
        char lbl_copy[48];
        strncpy(lbl_copy, s_ring_label, sizeof(lbl_copy) - 1);
        lbl_copy[sizeof(lbl_copy) - 1] = '\0';
        tars_alarms_stop_ringing();
        tars_alarms_add_timer(300, lbl_copy[0] ? lbl_copy : "Erteleme", nullptr, 0);
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* snz_lbl = lv_label_create(btn_snz);
    lv_obj_set_style_text_font(snz_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(snz_lbl, lv_color_hex(0xE0F2FE), 0);
    lv_label_set_text(snz_lbl, LV_SYMBOL_REFRESH "  +5 DK ERTELE");
    lv_obj_center(snz_lbl);

    // Stop / Dismiss button
    lv_obj_t* btn_stop = lv_btn_create(s_ring_modal);
    lv_obj_set_size(btn_stop, 270, 56);
    lv_obj_align(btn_stop, LV_ALIGN_BOTTOM_MID, 0, -14);
    lv_obj_set_style_radius(btn_stop, 16, 0);
    lv_obj_set_style_bg_color(btn_stop, lv_color_hex(0x00E676), 0);
    lv_obj_set_style_shadow_width(btn_stop, 0, 0);
    lv_obj_add_event_cb(btn_stop, [](lv_event_t* e) {
        (void)e;
        tars_alarms_stop_ringing();
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* stop_lbl = lv_label_create(btn_stop);
    lv_obj_set_style_text_font(stop_lbl, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(stop_lbl, lv_color_hex(0x000000), 0);
    lv_label_set_text(stop_lbl, LV_SYMBOL_OK "  TAMAM / SUSTUR");
    lv_obj_center(stop_lbl);

    bsp_display_unlock();
}

static void tars_alarm_ring_task(void* pv) {
    (void)pv;
    ESP_LOGI(TAG, "TARS Alarm Ringing: '%s' (clock=%d)", s_ring_label, (int)s_ring_is_clock);

    display_manager_turn_on();
    create_alarm_modal_ui(s_ring_is_clock ? "TARS ALARM!" : "TARS ZAMANLAYICI!", s_ring_label);

    // Cleanly yield shared audio codec before playing alarm melody
    app_tars_stop_all_audio();
    app_local_music_release_audio_for_alarm();
    vTaskDelay(pdMS_TO_TICKS(80));

    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel = 1,
        .channel_mask = 0,
        .sample_rate = 16000,
        .mclk_multiple = 256,
    };

    bool audio_locked = bsp_audio_lock(1000);
    bool codec_ok = false;
    if (audio_locked && spk_codec_dev) {
        bsp_audio_power_amp_enable(true);
        if (esp_codec_dev_open(spk_codec_dev, &fs) == ESP_OK) {
            codec_ok = true;
            esp_codec_dev_set_out_vol(spk_codec_dev, 82);
        }
    }

    const int N = 1440; // 90ms per note @ 16kHz
    int16_t* notes[3] = { nullptr, nullptr, nullptr };
    const float freqs[3] = { 880.0f, 1174.66f, 1396.91f }; // A5 -> D6 -> F6 crisp futuristic triad
    for (int k = 0; k < 3; k++) {
        notes[k] = (int16_t*)malloc(N * sizeof(int16_t));
        if (notes[k]) {
            for (int i = 0; i < N; i++) {
                float t = (float)i / 16000.0f;
                float env = 1.0f;
                if (i < 120) env = (float)i / 120.0f;
                else if (i > N - 240) env = (float)(N - i) / 240.0f;
                float s = sinf(2.0f * (float)M_PI * freqs[k] * t) * env;
                notes[k][i] = (int16_t)(s * 24000.0f);
            }
        }
    }

    int cycles = 0;
    while (s_ringing && cycles < 35) {
        display_manager_reset_timer();

        // Stagger motor vibration BEFORE speaker writes -> zero brownout risk!
        bsp_vibrate_pulse(120);
        vTaskDelay(pdMS_TO_TICKS(140));
        if (!s_ringing) break;

        for (int k = 0; k < 3 && s_ringing; k++) {
            if (codec_ok && notes[k]) {
                esp_codec_dev_write(spk_codec_dev, notes[k], N * sizeof(int16_t));
            }
            vTaskDelay(pdMS_TO_TICKS(25));
        }

        for (int w = 0; w < 8 && s_ringing; w++) {
            vTaskDelay(pdMS_TO_TICKS(60));
        }
        cycles++;
    }

    for (int k = 0; k < 3; k++) {
        if (notes[k]) free(notes[k]);
    }

    if (audio_locked) {
        if (codec_ok && spk_codec_dev) {
            esp_codec_dev_close(spk_codec_dev);
        }
        bsp_audio_power_amp_enable(false);
        bsp_audio_standby();
        bsp_audio_unlock();
    }

    s_ringing = false;
    if (bsp_display_lock(400)) {
        if (s_ring_modal) {
            lv_obj_delete_async(s_ring_modal);
            s_ring_modal = nullptr;
        }
        bsp_display_unlock();
    }

    s_ring_task = nullptr;
    vTaskDelete(nullptr);
}

static void tars_alarm_trigger_slot(const TarsAlarmSlot& fired) {
    if (s_ringing || s_ring_task != nullptr) {
        // Update label if already ringing
        strncpy(s_ring_label, fired.label, sizeof(s_ring_label) - 1);
        s_ring_label[sizeof(s_ring_label) - 1] = '\0';
        return;
    }
    s_ring_is_clock = (fired.is_clock != 0);
    if (fired.is_clock) {
        snprintf(s_ring_label, sizeof(s_ring_label), "%02u:%02u - %s",
                 (unsigned)fired.hour, (unsigned)fired.minute, fired.label[0] ? fired.label : "Alarm");
    } else {
        strncpy(s_ring_label, fired.label[0] ? fired.label : "Zamanlayici doldu!", sizeof(s_ring_label) - 1);
        s_ring_label[sizeof(s_ring_label) - 1] = '\0';
    }
    s_ringing = true;
    xTaskCreatePinnedToCore(tars_alarm_ring_task, "tars_alm_ring", 6144, nullptr, 5, &s_ring_task, 1);
}

static void tars_alarm_tick_cb(void* arg) {
    (void)arg;
    int64_t now_ep = alm_now_epoch();
    int64_t now_mono = esp_timer_get_time();
    bool changed = false;
    bool has_fired = false;
    TarsAlarmSlot fired_copy = {};

    portENTER_CRITICAL(&s_alm_mux);
    for (int i = 0; i < TARS_ALARM_MAX; i++) {
        if (!s_slots[i].active) continue;
        bool due = false;
        if (s_slots[i].target_epoch > 0 && now_ep > 0) {
            if (now_ep >= s_slots[i].target_epoch) due = true;
        } else if (s_slots[i].target_mono_us > 0) {
            if (now_mono >= s_slots[i].target_mono_us) due = true;
        }
        if (due) {
            fired_copy = s_slots[i];
            s_slots[i].active = 0;
            changed = true;
            has_fired = true;
            break; // Fire one at a time cleanly
        }
    }
    portEXIT_CRITICAL(&s_alm_mux);

    if (changed) {
        alm_save_nvs();
    }
    if (has_fired) {
        tars_alarm_trigger_slot(fired_copy);
    }
}

extern "C" void tars_alarms_init(void) {
    if (s_alm_inited) return;
    s_alm_inited = true;
    memset(s_slots, 0, sizeof(s_slots));
    alm_load_nvs();

    esp_timer_create_args_t ta = {
        .callback = tars_alarm_tick_cb,
        .arg = nullptr,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "tars_alm_chk",
        .skip_unhandled_events = true
    };
    if (esp_timer_create(&ta, &s_alm_timer) == ESP_OK) {
        esp_timer_start_periodic(s_alm_timer, 1000000ULL); // 1 Hz lightweight RTC check
        ESP_LOGI(TAG, "TARS Alarms & Timers engine initialized (NVS persisted)");
    }
}

extern "C" void tars_alarms_stop_ringing(void) {
    s_ringing = false;
    bsp_vibrate_pulse(45);
}

extern "C" bool tars_alarms_add_timer(int duration_sec, const char* label, char* out_summary, size_t max_len) {
    tars_alarms_init();
    if (duration_sec < 5) duration_sec = 5;
    if (duration_sec > 86400) duration_sec = 86400;

    char clean_lbl[48] = {0};
    alm_ascii_clean(clean_lbl, (label && label[0]) ? label : "Zamanlayici", sizeof(clean_lbl));
    if (!clean_lbl[0]) strncpy(clean_lbl, "Zamanlayici", sizeof(clean_lbl) - 1);

    int64_t now_ep = alm_now_epoch();
    int64_t now_mono = esp_timer_get_time();

    int slot = -1;
    portENTER_CRITICAL(&s_alm_mux);
    for (int i = 0; i < TARS_ALARM_MAX; i++) {
        if (!s_slots[i].active) { slot = i; break; }
    }
    if (slot < 0) slot = 0; // Replace oldest slot if full

    memset(&s_slots[slot], 0, sizeof(TarsAlarmSlot));
    s_slots[slot].active = 1;
    s_slots[slot].is_clock = 0;
    s_slots[slot].target_epoch = (now_ep > 0) ? (now_ep + duration_sec) : 0;
    s_slots[slot].target_mono_us = now_mono + (int64_t)duration_sec * 1000000LL;
    strncpy(s_slots[slot].label, clean_lbl, sizeof(s_slots[slot].label) - 1);
    portEXIT_CRITICAL(&s_alm_mux);

    alm_save_nvs();
    ESP_LOGI(TAG, "Scheduled TIMER slot %d: +%ds '%s'", slot, duration_sec, clean_lbl);

    if (out_summary && max_len > 0) {
        if (duration_sec >= 3600) {
            snprintf(out_summary, max_len, "%d saat %d dk zamanlayici (%s) kuruldu",
                     duration_sec / 3600, (duration_sec % 3600) / 60, clean_lbl);
        } else if (duration_sec >= 60) {
            int m = duration_sec / 60;
            int s = duration_sec % 60;
            if (s > 0) snprintf(out_summary, max_len, "%d dk %d sn zamanlayici (%s) kuruldu", m, s, clean_lbl);
            else snprintf(out_summary, max_len, "%d dk zamanlayici (%s) kuruldu", m, clean_lbl);
        } else {
            snprintf(out_summary, max_len, "%d sn zamanlayici (%s) kuruldu", duration_sec, clean_lbl);
        }
    }
    return true;
}

extern "C" bool tars_alarms_add_clock(int hour, int minute, const char* label, char* out_summary, size_t max_len) {
    tars_alarms_init();
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        if (out_summary && max_len > 0) snprintf(out_summary, max_len, "Gecersiz saat formati");
        return false;
    }

    struct tm ti = {};
    if (rtc_get_time(&ti) != ESP_OK || ti.tm_year < 124) {
        if (out_summary && max_len > 0) snprintf(out_summary, max_len, "Saat RTC hazir degil");
        return false;
    }
    ti.tm_isdst = -1;
    time_t now_t = mktime(&ti);

    struct tm target_tm = ti;
    target_tm.tm_hour = hour;
    target_tm.tm_min = minute;
    target_tm.tm_sec = 0;
    target_tm.tm_isdst = -1;
    time_t target_t = mktime(&target_tm);
    bool is_tomorrow = false;
    if (target_t <= now_t + 5) {
        target_t += 86400; // Next day!
        is_tomorrow = true;
    }

    char clean_lbl[48] = {0};
    alm_ascii_clean(clean_lbl, (label && label[0]) ? label : "Alarm", sizeof(clean_lbl));
    if (!clean_lbl[0]) strncpy(clean_lbl, "Alarm", sizeof(clean_lbl) - 1);

    int slot = -1;
    portENTER_CRITICAL(&s_alm_mux);
    for (int i = 0; i < TARS_ALARM_MAX; i++) {
        if (!s_slots[i].active) { slot = i; break; }
    }
    if (slot < 0) slot = 0;

    memset(&s_slots[slot], 0, sizeof(TarsAlarmSlot));
    s_slots[slot].active = 1;
    s_slots[slot].is_clock = 1;
    s_slots[slot].hour = (uint8_t)hour;
    s_slots[slot].minute = (uint8_t)minute;
    s_slots[slot].target_epoch = (int64_t)target_t;
    s_slots[slot].target_mono_us = 0;
    strncpy(s_slots[slot].label, clean_lbl, sizeof(s_slots[slot].label) - 1);
    portEXIT_CRITICAL(&s_alm_mux);

    alm_save_nvs();
    ESP_LOGI(TAG, "Scheduled ALARM slot %d: %02d:%02d (%s) '%s'",
             slot, hour, minute, is_tomorrow ? "yarin" : "bugun", clean_lbl);

    if (out_summary && max_len > 0) {
        snprintf(out_summary, max_len, "%s %02d:%02d alarm (%s) kuruldu",
                 is_tomorrow ? "Yarin" : "Bugun", hour, minute, clean_lbl);
    }
    return true;
}

extern "C" int tars_alarms_cancel(const char* query, char* out_summary, size_t max_len) {
    tars_alarms_init();
    char kw[48] = {0};
    alm_ascii_clean(kw, query ? query : "HEPSI", sizeof(kw));
    for (size_t i = 0; kw[i]; i++) kw[i] = (char)tolower((unsigned char)kw[i]);
    bool clear_all = (!kw[0] || strstr(kw, "hepsi") || strstr(kw, "tumu") || strstr(kw, "all") || strcmp(kw, "*") == 0);

    int removed = 0;
    portENTER_CRITICAL(&s_alm_mux);
    for (int i = 0; i < TARS_ALARM_MAX; i++) {
        if (!s_slots[i].active) continue;
        char low_l[64] = {0};
        snprintf(low_l, sizeof(low_l), "%02u:%02u %s", (unsigned)s_slots[i].hour, (unsigned)s_slots[i].minute, s_slots[i].label);
        for (size_t k = 0; low_l[k]; k++) low_l[k] = (char)tolower((unsigned char)low_l[k]);
        if (clear_all || strstr(low_l, kw) != nullptr) {
            s_slots[i].active = 0;
            removed++;
        }
    }
    portEXIT_CRITICAL(&s_alm_mux);

    if (removed > 0) alm_save_nvs();
    if (out_summary && max_len > 0) {
        if (removed > 0) snprintf(out_summary, max_len, "%d alarm/zamanlayici iptal edildi", removed);
        else snprintf(out_summary, max_len, "Eslesen aktif alarm/zamanlayici bulunamadi");
    }
    return removed;
}

static void alm_format_internal(char* out, size_t max_len, const char* prefix, const char* empty_msg) {
    if (!out || max_len == 0) return;
    out[0] = '\0';
    tars_alarms_init();

    TarsAlarmSlot snap[TARS_ALARM_MAX];
    portENTER_CRITICAL(&s_alm_mux);
    memcpy(snap, s_slots, sizeof(snap));
    portEXIT_CRITICAL(&s_alm_mux);

    int64_t now_ep = alm_now_epoch();
    int64_t now_mono = esp_timer_get_time();

    size_t pos = 0;
    int cnt = 0;
    for (int i = 0; i < TARS_ALARM_MAX && pos + 24 < max_len; i++) {
        if (!snap[i].active) continue;
        int rem_sec = 0;
        if (snap[i].target_epoch > 0 && now_ep > 0) {
            rem_sec = (int)(snap[i].target_epoch - now_ep);
        } else if (snap[i].target_mono_us > 0) {
            rem_sec = (int)((snap[i].target_mono_us - now_mono) / 1000000LL);
        }
        if (rem_sec < 0) rem_sec = 0;

        int w = 0;
        if (snap[i].is_clock) {
            w = snprintf(out + pos, max_len - pos, "%sAlarm %02u:%02u (%s)",
                         (cnt == 0) ? prefix : ", ",
                         (unsigned)snap[i].hour, (unsigned)snap[i].minute, snap[i].label);
        } else {
            int rm = rem_sec / 60;
            int rs = rem_sec % 60;
            if (rm > 0) {
                w = snprintf(out + pos, max_len - pos, "%sZamanlayici %s (%d dk %d sn kaldi)",
                             (cnt == 0) ? prefix : ", ", snap[i].label, rm, rs);
            } else {
                w = snprintf(out + pos, max_len - pos, "%sZamanlayici %s (%d sn kaldi)",
                             (cnt == 0) ? prefix : ", ", snap[i].label, rs);
            }
        }
        if (w > 0) pos += (size_t)w;
        cnt++;
    }
    if (cnt == 0 && empty_msg) {
        snprintf(out, max_len, "%s", empty_msg);
    }
}

extern "C" void tars_alarms_format_list(char* out, size_t max_len) {
    alm_format_internal(out, max_len, "Aktif kayitlar: ", "Aktif alarm veya zamanlayici yok");
}

extern "C" void tars_alarms_format_prompt(char* out, size_t max_len) {
    alm_format_internal(out, max_len, ", KuruluAlarmlar(", "");
    if (out && out[0] != '\0') {
        size_t l = strlen(out);
        if (l + 2 < max_len) {
            out[l] = ')';
            out[l + 1] = '\0';
        }
    }
}
