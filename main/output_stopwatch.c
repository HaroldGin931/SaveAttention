#include "output.h"
#include "notification_feedback.h"
#include "notification_filter.h"

#include <inttypes.h>
#include <string.h>
#include "bsp/esp-bsp.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "stopwatch";
const char output_device_name[] = "Harold's Stopwatch";

enum { HISTORY_CAPACITY = 64, VIBRATION_MS = 120 };
enum {
    BOTH_BUTTONS = (1U << BSP_BUTTON_NUM) - 1,
    G1_BUTTON = 1U << BSP_BUTTON_KEYB_BLUE,
    PAIRING_RESET_HOLD_US = 5000000,
    CORRECT_HOLD_US = 2000000,
    WRONG_HOLD_US = 3000000,
    FEEDBACK_RESULT_US = 900000,
};
// The BSP numbers M5IOE1 outputs from zero. PYG9 drives the motor.
#define MOTOR_PIN IO_EXPANDER_PIN_NUM_8

static SemaphoreHandle_t history_lock;
typedef struct {
    ancs_notification_t notification;
    const char *category;
    char app_name[ANCS_APP_NAME_CAPACITY];
} history_entry_t;

static history_entry_t *history;
static size_t history_count;
static size_t selected;
static ancs_state_t connection_state;
static uint32_t display_revision;
static TaskHandle_t display_worker;
static TaskHandle_t vibration_worker;
static esp_io_expander_handle_t expander;
static button_handle_t buttons[BSP_BUTTON_NUM];
static esp_timer_handle_t hold_timer;
static unsigned pressed_buttons;
static unsigned suppressed_clicks;
static bool wait_for_button_release;
static lv_obj_t *header;
static lv_obj_t *title;
static lv_obj_t *subtitle;
static lv_obj_t *message;
static lv_obj_t *feedback_arc;
static lv_obj_t *feedback_mark;

typedef enum {
    FEEDBACK_IDLE,
    FEEDBACK_HOLDING,
    FEEDBACK_SAVING,
    FEEDBACK_SAVED,
    FEEDBACK_FAILED,
} feedback_phase_t;

typedef struct {
    feedback_phase_t phase;
    feedback_vote_t vote;
    uint32_t revision;
    uint32_t token;
    int64_t since;
} feedback_indicator_t;

static feedback_indicator_t feedback_indicator;

LV_FONT_DECLARE(notification_font);

static bool has_notification_time(const char *date)
{
    return strlen(date) == 15 && date[8] == 'T' &&
           strspn(date, "0123456789") == 8 && strspn(date + 9, "0123456789") == 6;
}

static bool is_newer(const ancs_notification_t *incoming, const ancs_notification_t *stored)
{
    const char *incoming_date = has_notification_time(incoming->date) ? incoming->date : "";
    const char *stored_date = has_notification_time(stored->date) ? stored->date : "";
    int order = strcmp(incoming_date, stored_date);
    return order > 0 || (order == 0 && incoming->event_index > stored->event_index);
}

static size_t find_notification(uint32_t uid)
{
    for (size_t i = 0; i < history_count; ++i) {
        if (history[i].notification.uid == uid) {
            return i;
        }
    }
    return history_count;
}

static void prepare_display_text(char *text)
{
    const char *input = text;
    char *output = text;
    while (*input) {
        // Bitmap emoji use a single glyph per code point.
        if (strncmp(input, "\xef\xb8\x8e", 3) == 0 || strncmp(input, "\xef\xb8\x8f", 3) == 0 ||
            strncmp(input, "\xe2\x80\x8d", 3) == 0) {
            input += 3;
        } else {
            *output++ = *input++;
        }
    }
    *output = '\0';
}

static lv_obj_t *create_label(lv_obj_t *parent, const char *text, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_width(label, lv_pct(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_letter_space(label, 1, 0);
    lv_obj_set_style_text_line_space(label, -3, 0);
    lv_label_set_text(label, text);
    return label;
}

static lv_obj_t *create_panel(lv_obj_t *screen)
{
    lv_obj_t *panel = lv_obj_create(screen);
    lv_obj_center(panel);
    lv_obj_set_size(panel, 330, 302);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x0B1018), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_pad_all(panel, 12, 0);
    lv_obj_set_style_pad_row(panel, 12, 0);
    lv_obj_set_scroll_dir(panel, LV_DIR_VER);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_text_font(panel, &notification_font, 0);
    return panel;
}

static void show_notification_header(const char *date, const char *app_name)
{
    const char *name = app_name[0] ? app_name : "iPhone 通知";
    if (has_notification_time(date)) {
        lv_label_set_text_fmt(header, "%.2s:%.2s · %.2s-%.2s · %s",
                              date + 9, date + 11, date + 4, date + 6, name);
    } else {
        lv_label_set_text(header, name);
    }
}

static int feedback_hold_us(feedback_vote_t vote)
{
    return vote == FEEDBACK_CORRECT ? CORRECT_HOLD_US : WRONG_HOLD_US;
}

static void show_feedback(const feedback_indicator_t *indicator, int64_t now, bool changed)
{
    const bool correct = indicator->vote == FEEDBACK_CORRECT;
    const lv_color_t color = lv_color_hex(correct ? 0x42E685 : 0xFF555F);
    if (indicator->phase == FEEDBACK_HOLDING || indicator->phase == FEEDBACK_SAVING) {
        int64_t elapsed = now - indicator->since;
        const int duration = feedback_hold_us(indicator->vote);
        const int progress = elapsed >= duration || indicator->phase == FEEDBACK_SAVING ? 1000 : elapsed * 1000 / duration;
        if (changed) {
            lv_obj_set_style_arc_color(feedback_arc, color, LV_PART_INDICATOR);
            lv_obj_set_hidden(feedback_arc, false);
            lv_obj_set_hidden(feedback_mark, true);
        }
        lv_arc_set_value(feedback_arc, progress);
    } else {
        lv_obj_set_hidden(feedback_arc, true);
        if (indicator->phase == FEEDBACK_IDLE) {
            lv_obj_set_hidden(feedback_mark, true);
            return;
        }
        const bool saved = indicator->phase == FEEDBACK_SAVED;
        lv_obj_set_style_text_color(feedback_mark, saved ? color : lv_color_hex(0xFF555F), 0);
        lv_obj_set_style_transform_scale(feedback_mark, saved ? 512 : 256, 0);
        lv_label_set_text(feedback_mark, saved ? (correct ? "✔" : "✖") : "保存失败");
        lv_obj_set_hidden(feedback_mark, false);
    }
}

static void display_task(void *arg)
{
    const char *const states[] = {"等待连接", "正在配对", "正在订阅通知", ""};
    ancs_state_t displayed_state = ANCS_WAITING;
    uint32_t displayed_revision = 0;
    char displayed_app_name[ANCS_APP_NAME_CAPACITY] = "";
    feedback_phase_t displayed_feedback = FEEDBACK_IDLE;
    uint32_t displayed_token = 0;
    TickType_t wait = portMAX_DELAY;
    while (true) {
        ulTaskNotifyTake(pdTRUE, wait);
        history_entry_t entry;
        xSemaphoreTake(history_lock, portMAX_DELAY);
        const uint32_t revision = display_revision;
        const ancs_state_t state = connection_state;
        const size_t count = history_count;
        const size_t position = selected;
        const bool notification_changed = revision != displayed_revision;
        const bool state_changed = state != displayed_state;
        const bool app_name_changed = count && strcmp(history[position].app_name, displayed_app_name) != 0;
        const bool content_changed = notification_changed || state_changed || app_name_changed;
        if (count && content_changed) {
            entry = history[position];
        }
        const int64_t now = esp_timer_get_time();
        const bool feedback_result = feedback_indicator.phase == FEEDBACK_SAVED || feedback_indicator.phase == FEEDBACK_FAILED;
        if (feedback_indicator.revision != revision ||
            (feedback_result && now - feedback_indicator.since >= FEEDBACK_RESULT_US)) {
            feedback_indicator.phase = FEEDBACK_IDLE;
        }
        const feedback_indicator_t indicator = feedback_indicator;
        xSemaphoreGive(history_lock);
        const bool indicator_changed = indicator.phase != displayed_feedback || indicator.token != displayed_token;
        const bool feedback_changed = indicator_changed || indicator.phase == FEEDBACK_HOLDING;
        wait = indicator.phase == FEEDBACK_HOLDING || indicator.phase == FEEDBACK_SAVED || indicator.phase == FEEDBACK_FAILED
               ? pdMS_TO_TICKS(33) : portMAX_DELAY;
        if (!content_changed && !feedback_changed) {
            continue;
        }

        ancs_notification_t *notification = &entry.notification;
        if (count && notification_changed) {
            prepare_display_text(notification->title);
            prepare_display_text(notification->subtitle);
            prepare_display_text(notification->message);
        }

        bsp_display_lock(0);
        if (content_changed) {
            if (state == ANCS_CONNECTED && count) {
                show_notification_header(notification->date, entry.app_name);
                strcpy(displayed_app_name, entry.app_name);
            } else {
                lv_label_set_text(header, states[state]);
                displayed_app_name[0] = '\0';
            }
            if (!count) {
                lv_label_set_text(title, "等待匹配通知 🔔");
                if (state == ANCS_WAITING) {
                    lv_label_set_text_fmt(subtitle, "在 iPhone 蓝牙设置中配对 %s", output_device_name);
                } else {
                    lv_label_set_text(subtitle, "");
                }
                lv_label_set_text(message, "");
            } else if (notification_changed) {
                lv_label_set_text(title, notification->title);
                lv_label_set_text(subtitle, notification->subtitle);
                lv_label_set_text(message, notification->message);
            }
            if (notification_changed) {
                lv_obj_scroll_to_y(lv_obj_get_parent(message), 0, LV_ANIM_OFF);
            }
        }
        if (feedback_changed) {
            show_feedback(&indicator, now, indicator_changed);
        }
        bsp_display_unlock();
        if (count && notification_changed) {
            ESP_LOGI(TAG, "Displayed notification %" PRIu32 " event=#%" PRIu32
                     " position=%u/%u date=%s category=%s",
                     notification->uid, notification->event_index, (unsigned)(position + 1), (unsigned)count,
                     notification->date[0] ? notification->date : "unavailable", entry.category);
        }
        displayed_state = state;
        displayed_revision = revision;
        displayed_feedback = indicator.phase;
        displayed_token = indicator.token;
    }
}

static void vibration_task(void *arg)
{
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        esp_err_t result = esp_io_expander_set_level(expander, MOTOR_PIN, 1);
        if (result == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(VIBRATION_MS));
        }
        while (esp_io_expander_set_level(expander, MOTOR_PIN, 0) != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        if (result == ESP_OK) {
            ESP_LOGI(TAG, "New notification vibration: %u ms", VIBRATION_MS);
        } else {
            ESP_LOGW(TAG, "Could not start vibration: %s", esp_err_to_name(result));
        }
    }
}

static void select_notification(bool older)
{
    xSemaphoreTake(history_lock, portMAX_DELAY);
    const size_t previous = selected;
    if (older && selected + 1 < history_count) {
        ++selected;
    } else if (!older && selected > 0) {
        --selected;
    }
    const bool changed = selected != previous;
    if (changed) {
        ++display_revision;
    }
    xSemaphoreGive(history_lock);
    if (changed) {
        xTaskNotifyGive(display_worker);
    }
}

static void clear_history_locked(void)
{
    if (history_count) {
        history_count = 0;
        selected = 0;
        ++display_revision;
    }
}

static void cancel_feedback_hold(void)
{
    xSemaphoreTake(history_lock, portMAX_DELAY);
    const bool changed = feedback_indicator.phase == FEEDBACK_HOLDING;
    if (changed) {
        feedback_indicator.phase = FEEDBACK_IDLE;
    }
    xSemaphoreGive(history_lock);
    if (changed) {
        xTaskNotifyGive(display_worker);
    }
}

static bool start_feedback_hold(feedback_vote_t vote)
{
    xSemaphoreTake(history_lock, portMAX_DELAY);
    const bool started = history_count != 0;
    if (started) {
        feedback_indicator.phase = FEEDBACK_HOLDING;
        feedback_indicator.vote = vote;
        feedback_indicator.revision = display_revision;
        ++feedback_indicator.token;
        feedback_indicator.since = esp_timer_get_time();
    }
    xSemaphoreGive(history_lock);
    if (started) {
        xTaskNotifyGive(display_worker);
    }
    return started;
}

static void on_feedback_saved(uint32_t token, esp_err_t result)
{
    xSemaphoreTake(history_lock, portMAX_DELAY);
    const bool current = feedback_indicator.phase == FEEDBACK_SAVING && feedback_indicator.token == token;
    if (current) {
        feedback_indicator.phase = result == ESP_OK ? FEEDBACK_SAVED : FEEDBACK_FAILED;
        feedback_indicator.since = esp_timer_get_time();
    }
    xSemaphoreGive(history_lock);
    if (current) {
        xTaskNotifyGive(display_worker);
    }
}

static void on_button_hold(void *arg)
{
    const unsigned g1 = iot_button_get_key_level(buttons[BSP_BUTTON_KEYB_BLUE]) ? G1_BUTTON : 0;
    const unsigned g2 = iot_button_get_key_level(buttons[BSP_BUTTON_KEYA_YELLOW]) ? 1U << BSP_BUTTON_KEYA_YELLOW : 0;
    if (wait_for_button_release || !pressed_buttons || (g1 | g2) != pressed_buttons) {
        cancel_feedback_hold();
        return;
    }
    wait_for_button_release = true;
    suppressed_clicks |= pressed_buttons;
    if (pressed_buttons == BOTH_BUTTONS) {
        ancs_client_reset_pairing();
        return;
    }

    xSemaphoreTake(history_lock, portMAX_DELAY);
    if (feedback_indicator.phase == FEEDBACK_HOLDING && history_count &&
        feedback_indicator.revision == display_revision) {
        const history_entry_t *entry = &history[selected];
        feedback_indicator.phase = FEEDBACK_SAVING;
        if (!notification_feedback_save(feedback_indicator.token, feedback_indicator.vote, &entry->notification,
                                        entry->app_name, entry->category)) {
            feedback_indicator.phase = FEEDBACK_FAILED;
            feedback_indicator.since = esp_timer_get_time();
        }
    } else {
        feedback_indicator.phase = FEEDBACK_IDLE;
    }
    xSemaphoreGive(history_lock);
    xTaskNotifyGive(display_worker);
}

static void arm_hold_timer(void)
{
    if (esp_timer_is_active(hold_timer)) {
        esp_timer_stop(hold_timer);
    }
    if (wait_for_button_release) {
        return;
    }
    int duration = PAIRING_RESET_HOLD_US;
    if (pressed_buttons == BOTH_BUTTONS) {
        cancel_feedback_hold();
    } else {
        const feedback_vote_t vote = pressed_buttons == G1_BUTTON ? FEEDBACK_CORRECT : FEEDBACK_WRONG;
        if (!start_feedback_hold(vote)) {
            return;
        }
        duration = feedback_hold_us(vote);
    }
    const esp_err_t result = esp_timer_start_once(hold_timer, duration);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Could not arm hold timer: %s", esp_err_to_name(result));
        cancel_feedback_hold();
    }
}

static void on_button_event(void *button, void *user_data)
{
    // The button library and the hold timer dispatch on the ESP timer task.
    const bsp_button_t index = (uintptr_t)user_data;
    const unsigned mask = 1U << index;
    switch (iot_button_get_event(button)) {
    case BUTTON_PRESS_DOWN:
        pressed_buttons |= mask;
        if (pressed_buttons == BOTH_BUTTONS) {
            suppressed_clicks = BOTH_BUTTONS;
        }
        arm_hold_timer();
        break;
    case BUTTON_PRESS_UP:
        pressed_buttons &= ~mask;
        if (esp_timer_is_active(hold_timer)) {
            esp_timer_stop(hold_timer);
        }
        cancel_feedback_hold();
        if (!pressed_buttons && !iot_button_get_key_level(buttons[BSP_BUTTON_KEYA_YELLOW]) &&
            !iot_button_get_key_level(buttons[BSP_BUTTON_KEYB_BLUE])) {
            wait_for_button_release = false;
        }
        break;
    case BUTTON_SINGLE_CLICK:
        if (!(suppressed_clicks & mask)) {
            select_notification(index == BSP_BUTTON_KEYA_YELLOW);
        }
        break;
    case BUTTON_PRESS_END:
        suppressed_clicks &= ~mask;
        break;
    default:
        break;
    }
}

void output_init(void)
{
    const bsp_display_cfg_t config = {
        .lvgl_port_cfg = ESP_LVGL_PORT_INIT_CONFIG(),
        .buffer_size = BSP_LCD_H_RES * 20,
        .double_buffer = false,
        .flags = {.buff_dma = true},
    };
    lv_display_t *display = bsp_display_start_with_config(&config);
    ESP_ERROR_CHECK(display ? ESP_OK : ESP_FAIL);
    ESP_ERROR_CHECK(bsp_display_brightness_set(70));

    bsp_display_lock(0);
    lv_obj_t *screen = lv_display_get_screen_active(display);
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x0B1018), 0);
    header = create_label(screen, "等待连接", 0x62D2FF);
    lv_obj_set_style_text_font(header, &notification_font, 0);
    lv_obj_set_width(header, 260);
    lv_obj_set_height(header, lv_font_get_line_height(&notification_font));
    lv_label_set_long_mode(header, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(header, LV_ALIGN_TOP_MID, 0, 40);
    lv_obj_t *content = create_panel(screen);

    title = create_label(content, "等待匹配通知 🔔", 0xFFFFFF);
    subtitle = create_label(content, "", 0xABBDD0);
    lv_label_set_text_fmt(subtitle, "在 iPhone 蓝牙设置中配对 %s", output_device_name);
    message = create_label(content, "", 0xE0E9F4);

    feedback_arc = lv_arc_create(screen);
    lv_obj_set_size(feedback_arc, BSP_LCD_H_RES - 8, BSP_LCD_V_RES - 8);
    lv_obj_center(feedback_arc);
    lv_obj_set_style_pad_all(feedback_arc, 0, 0);
    lv_obj_set_style_arc_opa(feedback_arc, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_width(feedback_arc, 5, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(feedback_arc, true, LV_PART_INDICATOR);
    lv_obj_remove_style(feedback_arc, NULL, LV_PART_KNOB);
    lv_arc_set_rotation(feedback_arc, 270);
    lv_arc_set_bg_angles(feedback_arc, 0, 360);
    lv_arc_set_range(feedback_arc, 0, 1000);
    lv_arc_set_value(feedback_arc, 0);
    lv_obj_set_clickable(feedback_arc, false);
    lv_obj_set_scrollable(feedback_arc, false);
    lv_obj_set_hidden(feedback_arc, true);

    feedback_mark = lv_label_create(screen);
    lv_obj_center(feedback_mark);
    lv_obj_set_style_text_font(feedback_mark, &notification_font, 0);
    lv_obj_set_style_bg_color(feedback_mark, lv_color_hex(0x0B1018), 0);
    lv_obj_set_style_bg_opa(feedback_mark, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(feedback_mark, 8, 0);
    lv_obj_set_style_pad_all(feedback_mark, 8, 0);
    lv_obj_set_style_transform_pivot_x(feedback_mark, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(feedback_mark, lv_pct(50), 0);
    lv_obj_set_hidden(feedback_mark, true);

    bsp_display_unlock();

    history = heap_caps_malloc(HISTORY_CAPACITY * sizeof(*history), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    history_lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(history && history_lock ? ESP_OK : ESP_ERR_NO_MEM);
    notification_filter_init();
    BaseType_t created = xTaskCreate(display_task, "notification_display", 4096, NULL, 4, &display_worker);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    notification_feedback_init(on_feedback_saved);

    expander = bsp_io_expander_init();
    ESP_ERROR_CHECK(expander ? ESP_OK : ESP_FAIL);
    ESP_ERROR_CHECK(esp_io_expander_set_dir(expander, MOTOR_PIN, IO_EXPANDER_OUTPUT));
    ESP_ERROR_CHECK(esp_io_expander_set_level(expander, MOTOR_PIN, 0));
    created = xTaskCreate(vibration_task, "notification_vibration", 3072, NULL, 4, &vibration_worker);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);

    const esp_timer_create_args_t hold_timer_args = {
        .callback = on_button_hold,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "button_hold",
    };
    ESP_ERROR_CHECK(esp_timer_create(&hold_timer_args, &hold_timer));
    ESP_ERROR_CHECK(bsp_iot_button_create(buttons, NULL, BSP_BUTTON_NUM));
    // Require release before arming again if the reset chord is still held on reboot.
    wait_for_button_release = iot_button_get_key_level(buttons[BSP_BUTTON_KEYA_YELLOW]) ||
                              iot_button_get_key_level(buttons[BSP_BUTTON_KEYB_BLUE]);
    const button_event_t events[] = {BUTTON_PRESS_DOWN, BUTTON_PRESS_UP, BUTTON_SINGLE_CLICK, BUTTON_PRESS_END};
    for (size_t i = 0; i < BSP_BUTTON_NUM; ++i) {
        for (size_t event = 0; event < sizeof(events) / sizeof(events[0]); ++event) {
            ESP_ERROR_CHECK(iot_button_register_cb(buttons[i], events[event], NULL, on_button_event,
                                                  (void *)(uintptr_t)i));
        }
    }
    ESP_LOGI(TAG, "Display, G1/G2 buttons and vibration ready (history=%u)", HISTORY_CAPACITY);
}

static void update_app_name(const char *app_id, const char *display_name)
{
    bool redraw = false;
    xSemaphoreTake(history_lock, portMAX_DELAY);
    for (size_t i = 0; i < history_count; ++i) {
        if (strcmp(history[i].notification.app_id, app_id) == 0 && strcmp(history[i].app_name, display_name) != 0) {
            strlcpy(history[i].app_name, display_name, sizeof(history[i].app_name));
            redraw |= i == selected;
        }
    }
    xSemaphoreGive(history_lock);
    if (redraw) {
        xTaskNotifyGive(display_worker);
    }
}

void output_notification(const ancs_notification_t *notification)
{
    const char *category = notification_filter_match(notification);
    xSemaphoreTake(history_lock, portMAX_DELAY);
    size_t existing = find_notification(notification->uid);
    const bool new_uid = existing == history_count;
    if (!category && new_uid) {
        xSemaphoreGive(history_lock);
        return;
    }

    const bool follow_latest = selected == 0;
    const uint32_t previous_uid = history_count ? history[selected].notification.uid : 0;
    const uint32_t previous_event = history_count ? history[selected].notification.event_index : 0;
    if (!new_uid) {
        --history_count;
        memmove(&history[existing], &history[existing + 1], (history_count - existing) * sizeof(*history));
    }

    bool retained = false;
    if (category) {
        size_t position = 0;
        while (position < history_count && !is_newer(notification, &history[position].notification)) {
            ++position;
        }
        if (position < HISTORY_CAPACITY) {
            if (history_count == HISTORY_CAPACITY) {
                --history_count;
            }
            if (position < history_count) {
                memmove(&history[position + 1], &history[position], (history_count - position) * sizeof(*history));
            }
            history[position] = (history_entry_t){.notification = *notification, .category = category};
            const char *app_name = ancs_client_app_name(notification->app_id, update_app_name);
            strlcpy(history[position].app_name, app_name, sizeof(history[position].app_name));
            ++history_count;
            retained = true;
        }
    }

    selected = follow_latest || !history_count ? 0 : find_notification(previous_uid);
    if (history_count && selected == history_count) {
        selected = history_count - 1;
    }
    const uint32_t visible_event = history_count ? history[selected].notification.event_index : 0;
    const bool redraw = visible_event != previous_event;
    if (redraw) {
        ++display_revision;
    }
    xSemaphoreGive(history_lock);
    if (redraw) {
        xTaskNotifyGive(display_worker);
    }
    if (retained) {
        ESP_LOGI(TAG, "Matched ANCS event #%" PRIu32 " category=%s", notification->event_index, category);
        if (new_uid && notification->is_new) {
            xTaskNotifyGive(vibration_worker);
        }
    }
}

void output_state(ancs_state_t state)
{
    xSemaphoreTake(history_lock, portMAX_DELAY);
    connection_state = state;
    if (state == ANCS_WAITING) {
        clear_history_locked();
    }
    xSemaphoreGive(history_lock);
    xTaskNotifyGive(display_worker);
}
