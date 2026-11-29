/*
 * UZ WATCH v3 — Temel Firmware + Calculator + Calibration + IMU Wake
 * Touch wake aktif, uygulama manuel installApp ile yükleniyor
 */

#include "bsp/esp-bsp.h"
#include "esp_brookesia.hpp"
#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "UZ-WATCH"
#include "esp_lib_utils.h"
#include "dark/stylesheet.h"

#include "display_manager.h"
#include "bsp_board_extra.h"
extern "C" {
#include "rtc_lib.h"
#include "qmi8658.h"
#include "pedometer_task.h"
}
#include "esp_brookesia_app_calculator.hpp"
#include "esp_brookesia_app_game_2048.hpp"
#include "esp_brookesia_app_settings.hpp"
#include "app_watchface.hpp"
#include "ui_notification_banner.hpp"
#include "app_lockscreen.hpp"
#include "app_calibration.hpp"
#include "app_media_player.hpp"
#include "app_weather.hpp"
#include "app_notifications_custom.hpp"
#include "app_activity.hpp"
#include "app_smart_home.hpp"
#include "app_local_music.hpp"
#include "app_voice_recorder.hpp"
#include "app_find_phone.hpp"
#include "app_flashlight.hpp"
#include "app_agenda.hpp"
#include "app_transit.hpp"
#include "app_airdrop.hpp"
#include "airdrop_manager.hpp"
#include "app_school.hpp"
#include "app_power.hpp"
#include "app_tars.hpp"
#include "tars_alarms.hpp"
#include "app_call_manager.hpp"

extern "C" {
#include "ble_manager.h"
#include "wifi_manager.h"
#include "esp_wifi.h"
#include "bsp/esp32_s3_touch_amoled_2_06.h"
}

using namespace esp_brookesia;
using namespace esp_brookesia::gui;
using namespace esp_brookesia::systems::phone;

// Global audio codec handles
esp_codec_dev_handle_t spk_codec_dev = NULL;
static esp_codec_dev_handle_t s_shared_mic_codec_dev = NULL;

extern "C" esp_codec_dev_handle_t bsp_get_shared_mic_codec(void) {
    if (s_shared_mic_codec_dev == NULL) {
        s_shared_mic_codec_dev = bsp_audio_codec_microphone_init();
    }
    return s_shared_mic_codec_dev;
}

static Phone* g_phone = nullptr;

#define LVGL_PORT_INIT_CONFIG() \
    {                               \
        .task_priority = 5,       \
        .task_stack = 20 * 1024,       \
        .task_affinity = 1,      \
        .task_max_sleep_ms = 500, \
        .timer_period_ms = 2,     \
    }

static bool s_wrist_wake_enabled = true;

extern "C" void system_set_wrist_wake_enabled(bool enabled) {
    s_wrist_wake_enabled = enabled;
}

extern "C" bool system_is_wrist_wake_enabled(void) {
    return s_wrist_wake_enabled;
}

static void on_pedometer_sample(const qmi8658_acc_t *acc) {
    static bool s_was_away = false;
    static int s_away_count = 0;
    static int s_view_count = 0;

    if (!s_wrist_wake_enabled) {
        return;
    }

    if (display_manager_is_on()) {
        s_was_away = false;
        s_away_count = 0;
        s_view_count = 0;
        return;
    }

    float bx, by, bz;
    AppCalibration::get_calibrated_baseline(&bx, &by, &bz);
    
    float dx = acc->x - bx;
    float dy = acc->y - by;
    float dz = acc->z - bz;
    float dist_sq = dx*dx + dy*dy + dz*dz;
    
    // Non-viewing posture: Arm is down (acc->y < -0.4f) or tilted away (acc->z < 0.55f or dist_sq > 0.40f)
    if (dist_sq > 0.40f || acc->y < -0.4f || acc->z < 0.55f) {
        s_away_count++;
        if (s_away_count >= 2) { // Arm has been away for >= 400ms
            s_was_away = true;
            s_away_count = 2;
        }
        s_view_count = 0;
    } 
    // Viewing posture: In calibrated viewing radius
    else if (dist_sq < 0.18f && acc->z > 0.65f) {
        s_away_count = 0;
        // Only wake up if the arm was previously away (true gesture raise, not resting on school desk)
        if (s_was_away) {
            s_view_count++;
            if (s_view_count >= 2) { // Stable for ~400ms
                s_was_away = false;
                s_view_count = 0;
                display_manager_turn_on();
                ESP_UTILS_LOGI("Dynamic wrist raise confirmed! Display ON.");
            }
        }
    } else {
        s_view_count = 0;
    }
}

extern "C" void app_main(void)
{
    ESP_UTILS_LOGI("UZ WATCH v3 — Baslatiliyor");

    /* 1. Ekrani baslat */
    bsp_display_cfg_t cfg = {
        .lvgl_port_cfg = LVGL_PORT_INIT_CONFIG()
    };
    ESP_UTILS_CHECK_NULL_EXIT(bsp_display_start_with_config(&cfg), "Start display failed");

    ESP_LOGW(ESP_UTILS_LOG_TAG, "--- MEMORY AFTER DISPLAY INIT ---");
    ESP_LOGW(ESP_UTILS_LOG_TAG, "INTERNAL Free: %u, Largest: %u", heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    ESP_LOGW(ESP_UTILS_LOG_TAG, "DMA Free: %u", heap_caps_get_free_size(MALLOC_CAP_DMA));
    ESP_LOGW(ESP_UTILS_LOG_TAG, "PSRAM Free: %u, Largest: %u", heap_caps_get_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    ESP_LOGW(ESP_UTILS_LOG_TAG, "---------------------------------");

    // Power Saving: Baslangic parlakligi %50
    bsp_display_brightness_set(50);

    /* 3. Ekstra donanim (RTC vb.) — ekrandan SONRA */
    bsp_extra_init();
    rtc_start();

    struct tm boot_tm;
    rtc_get_time(&boot_tm);
    if (boot_tm.tm_year < 120) {
        boot_tm.tm_year = 126; // 2026
        boot_tm.tm_mon = 8;    // September
        boot_tm.tm_mday = 13;
        boot_tm.tm_hour = 18;
        boot_tm.tm_min = 35;
        boot_tm.tm_sec = 0;
        rtc_set_time(&boot_tm);
    }

    // Start pedometer AFTER RTC + NVS are ready so today's persistent step count restores accurately!
    pedometer_task_init();
    
    /* Initialize SD Card */
    esp_err_t sd_err = bsp_sdcard_mount();
    if(sd_err == ESP_OK) {
        ESP_UTILS_LOGI("SD Card mounted successfully!");
        AppLockscreen::load_custom_from_sd();
    } else {
        ESP_UTILS_LOGE("Failed to mount SD Card: %d", sd_err);
    }

    /* Initialize Audio Speaker */
    esp_err_t audio_err = bsp_audio_init(NULL);
    if(audio_err == ESP_OK) {
        spk_codec_dev = bsp_audio_codec_speaker_init();
        if(spk_codec_dev) {
            ESP_UTILS_LOGI("Speaker initialized successfully!");
            esp_codec_dev_sample_info_t init_fs = {
                .bits_per_sample = 16,
                .channel = 1,
                .channel_mask = 0,
                .sample_rate = 22050,
                .mclk_multiple = 0,
            };
            if (esp_codec_dev_open(spk_codec_dev, &init_fs) == ESP_OK) {
                esp_codec_dev_set_out_vol(spk_codec_dev, 70);
                esp_codec_dev_close(spk_codec_dev); // Actually triggers es8311_suspend() + I2S TX disable!
            }
            bsp_audio_power_amp_enable(false); // Shut off NS4150B PA when silent
            bsp_audio_standby();               // Guarantee both I2S TX & RX clocks/DMA are 100% disabled
        } else {
            ESP_UTILS_LOGE("Failed to initialize speaker codec!");
        }
    } else {
        ESP_UTILS_LOGE("Failed to initialize audio I2S: %d", audio_err);
    }

    /* 4. LVGL kilit */
    LvLock::registerCallbacks([](int timeout_ms) {
        if (timeout_ms < 0) timeout_ms = 0;
        else if (timeout_ms == 0) timeout_ms = 1;
        ESP_UTILS_CHECK_FALSE_RETURN(bsp_display_lock(timeout_ms), false, "Lock failed");
        return true;
    }, []() {
        bsp_display_unlock();
        return true;
    });

    display_manager_init();
    
    display_manager_set_wake_cb([]() {
        pedometer_set_low_power(false);
        wifi_manager_on_screen_wake();
        if (bsp_display_lock(1000)) {
            lv_disp_trig_activity(NULL);
            // If an app is active in Brookesia, remain in that app without disrupting UI!
            // Only show the lockscreen if on the home screen / watchface.
            if (g_phone && g_phone->getManager().getActiveApp() == nullptr) {
                AppLockscreen::show_again();
            } else if (AppTransit::get_instance()) {
                AppTransit::get_instance()->refresh_ui_if_visible();
            }
            bsp_display_unlock();
        }
    });

    display_manager_set_sleep_cb([]() {
        pedometer_set_low_power(true);
        app_tars_stop_all_audio();
        if (wifi_manager_is_ap_active()) {
            ESP_LOGI("Power", "Screen sleeping: cleanly stopping AirDrop Hotspot");
            AppAirDrop::request_stop_async();
        } else {
            wifi_manager_on_screen_sleep();
        }
        if (bsp_display_lock(1000)) {
            AppMediaPlayer::force_close();
            bsp_display_unlock();
        }
    });

    /* 5. Phone nesnesi */
    Phone* phone = new (std::nothrow) Phone();
    ESP_UTILS_CHECK_NULL_EXIT(phone, "Create phone failed");
    g_phone = phone;

    /* 6. Stylesheet */
    Stylesheet* stylesheet = new (std::nothrow) Stylesheet(STYLESHEET_410_502_DARK);
    if (stylesheet != nullptr) {
        ESP_UTILS_LOGI("Using stylesheet (%s)", stylesheet->core.name);
        ESP_UTILS_CHECK_FALSE_EXIT(phone->addStylesheet(stylesheet), "Add stylesheet failed");
        ESP_UTILS_CHECK_FALSE_EXIT(phone->activateStylesheet(stylesheet), "Activate stylesheet failed");
        delete stylesheet;
    }

    {
        LvLockGuard gui_guard;

        ESP_UTILS_CHECK_FALSE_EXIT(phone->begin(), "Begin failed");
        
        /* Kilit Ekrani */
        AppLockscreen::show(phone);

        /* 7. Uygulamalari yukle */
        esp_brookesia::apps::Watchface *watchface = new (std::nothrow) esp_brookesia::apps::Watchface();
        ESP_UTILS_CHECK_NULL_EXIT(watchface, "Create Watchface failed");
        phone->installApp(watchface);
        
        AppCalibration *calibApp = new (std::nothrow) AppCalibration();
        phone->installApp(calibApp);

        AppMediaPlayer *mediaApp = new (std::nothrow) AppMediaPlayer();
        phone->installApp(mediaApp);
        AppWeather *weatherApp = new (std::nothrow) AppWeather();
        phone->installApp(weatherApp);
        
        AppLocalMusic *localMusicApp = new (std::nothrow) AppLocalMusic();
        phone->installApp(localMusicApp);

        AppNotificationsCustom *notifApp = new (std::nothrow) AppNotificationsCustom();
        phone->installApp(notifApp);

        AppActivity *activityApp = new (std::nothrow) AppActivity();
        phone->installApp(activityApp);
        
        AppSmartHome *smartHomeApp = new (std::nothrow) AppSmartHome();
        phone->installApp(smartHomeApp);

        AppVoiceRecorder *voiceRecApp = new (std::nothrow) AppVoiceRecorder();
        phone->installApp(voiceRecApp);
        
        AppFindPhone *findPhoneApp = new (std::nothrow) AppFindPhone();
        phone->installApp(findPhoneApp);
        
                AppFlashlight *flashlightApp = new (std::nothrow) AppFlashlight();
        phone->installApp(flashlightApp);

        AppAgenda *agendaApp = new (std::nothrow) AppAgenda();
        phone->installApp(agendaApp);

        AppTransit *transitApp = new (std::nothrow) AppTransit();
        phone->installApp(transitApp);

        AppAirDrop *airdropApp = new (std::nothrow) AppAirDrop();
        if(airdropApp) phone->installApp(airdropApp);

        AppSchool *schoolApp = new (std::nothrow) AppSchool();
        if(schoolApp) phone->installApp(schoolApp);

        AppPower *powerApp = new (std::nothrow) AppPower();
        if(powerApp) phone->installApp(powerApp);

        AppTars *tarsApp = new (std::nothrow) AppTars();
        if(tarsApp) phone->installApp(tarsApp);

        /* Notifications UI Init */
        AppNotifications::init();
        CallManager::init();

        /* 8. Durum Cubugu Guncelleme (Saat, Wi-Fi, Pil) */
        // Acilista aninda ilk guncelleme (0. saniye)
        {
            time_t now;
            struct tm timeinfo;
            time(&now);
            localtime_r(&now, &timeinfo);
            phone->getDisplay().getStatusBar()->setClock(timeinfo.tm_hour, timeinfo.tm_min);
            StatusBar::WifiState ws = StatusBar::WifiState::DISCONNECTED;
            if (wifi_manager_is_connected()) ws = StatusBar::WifiState::SIGNAL_3;
            else if (wifi_manager_is_active()) ws = StatusBar::WifiState::SIGNAL_1;
            phone->getDisplay().getStatusBar()->setWifiIconState(ws);
            int percent = bsp_battery_get_percent();
            bool charging = bsp_battery_is_charging();
            if (percent >= 0 && percent <= 100) {
                phone->getDisplay().getStatusBar()->setBatteryPercent(charging, percent);
            }
        }

        // Periyodik guncelleme (Diff korumali: degismeyen saat/Wi-Fi/pil LVGL'i gereksiz cizdirmez)
        lv_timer_create([](lv_timer_t* t) {
            Phone* phone = (Phone*)t->user_data;
            static int s_last_h = -1, s_last_m = -1, s_last_ws = -1, s_last_bat = -1;
            static bool s_last_chg = false;

            time_t now;
            struct tm timeinfo;
            time(&now);
            localtime_r(&now, &timeinfo);
            if (timeinfo.tm_hour != s_last_h || timeinfo.tm_min != s_last_m) {
                s_last_h = timeinfo.tm_hour;
                s_last_m = timeinfo.tm_min;
                phone->getDisplay().getStatusBar()->setClock(timeinfo.tm_hour, timeinfo.tm_min);
            }
            
            // Wi-Fi durumu (sadece durum degistiginde ikon guncellenir)
            StatusBar::WifiState ws = StatusBar::WifiState::DISCONNECTED;
            if (wifi_manager_is_connected()) ws = StatusBar::WifiState::SIGNAL_3;
            else if (wifi_manager_is_active() && wifi_manager_get_state() != WIFI_STATE_FAILED) ws = StatusBar::WifiState::SIGNAL_1;
            if ((int)ws != s_last_ws) {
                s_last_ws = (int)ws;
                phone->getDisplay().getStatusBar()->setWifiIconState(ws);
            }

            // Pil durumu (her 5 saniyede bir, sadece yuzde/sarj degistiginde)
            static int bat_tick = 0;
            if (++bat_tick >= 5) {
                bat_tick = 0;
                int percent = bsp_battery_get_percent();
                bool charging = bsp_battery_is_charging();
                if (percent >= 0 && percent <= 100 && (percent != s_last_bat || charging != s_last_chg)) {
                    s_last_bat = percent;
                    s_last_chg = charging;
                    phone->getDisplay().getStatusBar()->setBatteryPercent(charging, percent);
                }
            }
        }, 1000, phone);
    }

    // Unified Pedometer & Wrist-Gesture callback (Eliminates separate imu_task & saves 4KB RAM stack)
    pedometer_register_acc_callback(on_pedometer_sample);

    // Hardware RTC-backed School Bell Background Engine (Works 100% reliably even when screen sleeps)
    AppSchool::start_background_timer();
    tars_alarms_init();

    ESP_UTILS_LOGI("UZ WATCH v3 - Sistem Hazir!");
    ble_manager_init();

    // True post-Brookesia + post-BLE memory snapshot (proves real headroom!)
    vTaskDelay(pdMS_TO_TICKS(300));
    ESP_LOGW(ESP_UTILS_LOG_TAG, "--- MEMORY AFTER BROOKESIA + BLE INIT ---");
    ESP_LOGW(ESP_UTILS_LOG_TAG, "INTERNAL Free: %u, Largest: %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    ESP_LOGW(ESP_UTILS_LOG_TAG, "DMA Free: %u, Largest: %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
    ESP_LOGW(ESP_UTILS_LOG_TAG, "PSRAM Free: %u, Largest: %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    ESP_LOGW(ESP_UTILS_LOG_TAG, "-----------------------------------------");
    // Wi-Fi is strictly on-demand (Settings/SmartHome/TARS/AirDrop) to achieve 10-12+ hour battery life
}


