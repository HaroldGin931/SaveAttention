#include "notification_feedback.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "feedback";
static const char *STORAGE = "notify_votes_v1";
enum { FEEDBACK_CAPACITY = 8, FEEDBACK_QUEUE_LENGTH = 2 };

typedef struct {
    uint32_t sequence;
    feedback_vote_t vote;
    char app_id[ANCS_APP_ID_CAPACITY];
    char app_name[ANCS_APP_NAME_CAPACITY];
    char date[sizeof(((ancs_notification_t *)0)->date)];
    char title[sizeof(((ancs_notification_t *)0)->title)];
    char subtitle[sizeof(((ancs_notification_t *)0)->subtitle)];
    char message[sizeof(((ancs_notification_t *)0)->message)];
    char category[64];
} feedback_record_t;

typedef struct {
    uint32_t token;
    feedback_record_t record;
} feedback_job_t;

static QueueHandle_t pending;
static feedback_saved_cb_t on_saved;
static bool console_readable;

static void slot_key(unsigned slot, char key[8])
{
    snprintf(key, 8, "vote%u", slot);
}

static esp_err_t read_record(nvs_handle_t handle, unsigned slot, feedback_record_t *record)
{
    char key[8];
    slot_key(slot, key);
    size_t length = sizeof(*record);
    esp_err_t result = nvs_get_blob(handle, key, record, &length);
    if (result == ESP_OK && (length != sizeof(*record) || record->sequence == 0 ||
                            (record->vote != FEEDBACK_CORRECT && record->vote != FEEDBACK_WRONG))) {
        return ESP_ERR_INVALID_SIZE;
    }
    return result;
}

static bool same_notification(const feedback_record_t *a, const feedback_record_t *b)
{
    return strcmp(a->app_id, b->app_id) == 0 && strcmp(a->date, b->date) == 0 &&
           strcmp(a->title, b->title) == 0 && strcmp(a->subtitle, b->subtitle) == 0 &&
           strcmp(a->message, b->message) == 0;
}

static esp_err_t write_record(nvs_handle_t handle, feedback_record_t *record)
{
    unsigned matching_slot = FEEDBACK_CAPACITY;
    unsigned free_slot = FEEDBACK_CAPACITY;
    unsigned oldest_slot = 0;
    uint32_t newest = 0;
    uint32_t oldest = UINT32_MAX;
    feedback_record_t saved;
    for (unsigned slot = 0; slot < FEEDBACK_CAPACITY; ++slot) {
        esp_err_t result = read_record(handle, slot, &saved);
        if (result == ESP_ERR_NVS_NOT_FOUND) {
            free_slot = slot;
            continue;
        }
        if (result != ESP_OK) {
            return result;
        }
        if (saved.sequence < oldest) {
            oldest = saved.sequence;
            oldest_slot = slot;
        }
        if (saved.sequence > newest) {
            newest = saved.sequence;
        }
        if (same_notification(record, &saved)) {
            matching_slot = slot;
        }
    }

    unsigned target = oldest_slot;
    if (matching_slot < FEEDBACK_CAPACITY) {
        target = matching_slot;
    } else if (free_slot < FEEDBACK_CAPACITY) {
        target = free_slot;
    }
    record->sequence = newest + 1;
    char key[8];
    slot_key(target, key);
    esp_err_t result = nvs_set_blob(handle, key, record, sizeof(*record));
    return result == ESP_OK ? nvs_commit(handle) : result;
}

static bool print_record(const feedback_record_t *record)
{
    cJSON *item = cJSON_CreateObject();
    const bool formatted = item &&
        cJSON_AddNumberToObject(item, "sequence", record->sequence) &&
        cJSON_AddStringToObject(item, "feedback", record->vote == FEEDBACK_CORRECT ? "correct" : "wrong") &&
        cJSON_AddStringToObject(item, "app_id", record->app_id) &&
        cJSON_AddStringToObject(item, "app_name", record->app_name) &&
        cJSON_AddStringToObject(item, "date", record->date) &&
        cJSON_AddStringToObject(item, "title", record->title) &&
        cJSON_AddStringToObject(item, "subtitle", record->subtitle) &&
        cJSON_AddStringToObject(item, "message", record->message) &&
        cJSON_AddStringToObject(item, "category", record->category);
    char *json = formatted ? cJSON_PrintUnformatted(item) : NULL;
    cJSON_Delete(item);
    if (!json) {
        return false;
    }
    const bool printed = printf("STOPWATCH_FEEDBACK_JSON %s\n", json) >= 0;
    cJSON_free(json);
    return printed;
}

static esp_err_t export_records(unsigned *count)
{
    nvs_handle_t handle;
    esp_err_t result = nvs_open(STORAGE, NVS_READONLY, &handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (result != ESP_OK) {
        return result;
    }

    feedback_record_t record;
    for (unsigned slot = 0; slot < FEEDBACK_CAPACITY; ++slot) {
        result = read_record(handle, slot, &record);
        if (result == ESP_ERR_NVS_NOT_FOUND) {
            result = ESP_OK;
            continue;
        }
        if (result != ESP_OK) {
            break;
        }
        if (!print_record(&record)) {
            result = ESP_FAIL;
            break;
        }
        ++*count;
    }
    nvs_close(handle);
    return result;
}

static void export_feedback(void)
{
    unsigned count = 0;
    const esp_err_t result = export_records(&count);
    if (result == ESP_OK) {
        printf("STOPWATCH_FEEDBACK_END %u\n", count);
    } else {
        printf("STOPWATCH_FEEDBACK_ERROR %s\n", esp_err_to_name(result));
    }
    fflush(stdout);
}

static void feedback_task(void *arg)
{
    feedback_job_t job;
    char command[16];
    size_t command_length = 0;
    while (true) {
        if (xQueueReceive(pending, &job, pdMS_TO_TICKS(50)) == pdPASS) {
            nvs_handle_t handle;
            esp_err_t result = nvs_open(STORAGE, NVS_READWRITE, &handle);
            if (result == ESP_OK) {
                result = write_record(handle, &job.record);
                nvs_close(handle);
            }
            if (result == ESP_OK) {
                ESP_LOGI(TAG, "Saved notification feedback #%" PRIu32, job.record.sequence);
            } else {
                ESP_LOGW(TAG, "Could not save notification feedback: %s", esp_err_to_name(result));
            }
            on_saved(job.token, result);
        }

        char bytes[32];
        const int length = console_readable ? usb_serial_jtag_read_bytes(bytes, sizeof(bytes), 0) : 0;
        for (int i = 0; i < length; ++i) {
            if (bytes[i] == '\r' || bytes[i] == '\n') {
                if (command_length == sizeof("feedback") - 1 && memcmp(command, "feedback", command_length) == 0) {
                    export_feedback();
                }
                command_length = 0;
            } else if (command_length < sizeof(command)) {
                command[command_length++] = bytes[i];
            }
        }
    }
}

void notification_feedback_init(feedback_saved_cb_t callback)
{
    pending = xQueueCreate(FEEDBACK_QUEUE_LENGTH, sizeof(feedback_job_t));
    ESP_ERROR_CHECK(pending ? ESP_OK : ESP_ERR_NO_MEM);
    on_saved = callback;
    usb_serial_jtag_driver_config_t usb_config = {.tx_buffer_size = 2048, .rx_buffer_size = 256};
    const esp_err_t usb_result = usb_serial_jtag_driver_install(&usb_config);
    console_readable = usb_result == ESP_OK;
    if (console_readable) {
        usb_serial_jtag_vfs_use_driver();
    } else {
        ESP_LOGW(TAG, "Could not enable USB feedback export: %s", esp_err_to_name(usb_result));
    }
    BaseType_t created = xTaskCreate(feedback_task, "notification_feedback", 6144, NULL, 4, NULL);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}

bool notification_feedback_save(uint32_t token, feedback_vote_t vote, const ancs_notification_t *notification,
                                const char *app_name, const char *rule_category)
{
    feedback_job_t job = {.token = token, .record = {.vote = vote}};
    feedback_record_t *record = &job.record;
    strlcpy(record->app_id, notification->app_id, sizeof(record->app_id));
    strlcpy(record->app_name, app_name, sizeof(record->app_name));
    strlcpy(record->date, notification->date, sizeof(record->date));
    strlcpy(record->title, notification->title, sizeof(record->title));
    strlcpy(record->subtitle, notification->subtitle, sizeof(record->subtitle));
    strlcpy(record->message, notification->message, sizeof(record->message));
    strlcpy(record->category, rule_category, sizeof(record->category));
    return xQueueSend(pending, &job, 0) == pdPASS;
}
