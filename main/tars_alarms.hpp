#pragma once

#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize NVS-backed TARS Timer / Reminder / Alarm background engine
 */
void tars_alarms_init(void);

/**
 * @brief Schedule a relative countdown timer/reminder in seconds (1..86400)
 * @return true if scheduled
 */
bool tars_alarms_add_timer(int duration_sec, const char* label, char* out_summary, size_t max_len);

/**
 * @brief Schedule a wall-clock RTC alarm (HH:MM, 24h) — today if future, otherwise tomorrow
 * @return true if scheduled
 */
bool tars_alarms_add_clock(int hour, int minute, const char* label, char* out_summary, size_t max_len);

/**
 * @brief Cancel alarms/timers matching keyword (or "HEPSI"/"ALL" to clear all)
 * @return number of cancelled items
 */
int tars_alarms_cancel(const char* query, char* out_summary, size_t max_len);

/**
 * @brief Format active timers & alarms for TARS voice tool response
 */
void tars_alarms_format_list(char* out, size_t max_len);

/**
 * @brief Format compact active timers & alarms for TARS system instruction
 */
void tars_alarms_format_prompt(char* out, size_t max_len);

/**
 * @brief Stop currently ringing alarm immediately
 */
void tars_alarms_stop_ringing(void);

#ifdef __cplusplus
}
#endif
