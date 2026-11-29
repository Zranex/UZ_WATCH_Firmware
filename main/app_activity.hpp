#pragma once

#include "esp_brookesia.hpp"

class AppActivity : public esp_brookesia::systems::phone::App {
public:
    AppActivity();
    ~AppActivity();

    void request_close() { notifyCoreClosed(); }

protected:
    bool run() override;
    bool back() override;
    bool close() override;

private:
    void refresh_ui();

    lv_obj_t* _bg_obj = nullptr;
    lv_obj_t* _arc_steps = nullptr;
    lv_obj_t* _label_steps = nullptr;
    lv_obj_t* _label_pct = nullptr;
    lv_obj_t* _label_goal_badge = nullptr;
    lv_obj_t* _label_dist = nullptr;
    lv_obj_t* _label_kcal = nullptr;
    lv_obj_t* _label_avg = nullptr;
    lv_obj_t* _label_chart_scale = nullptr;
    lv_obj_t* _bar_fill[7] = {nullptr};
    lv_obj_t* _bar_val[7] = {nullptr};
    lv_obj_t* _bar_day[7] = {nullptr};
    lv_timer_t* _timer = nullptr;

    static void timer_cb(lv_timer_t* t);
    static void on_back_clicked(lv_event_t* e);
};
