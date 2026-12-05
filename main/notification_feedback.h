#pragma once

#include "ancs_client.h"

typedef enum {
    FEEDBACK_CORRECT,
    FEEDBACK_WRONG,
} feedback_vote_t;

typedef void (*feedback_saved_cb_t)(uint32_t token, esp_err_t result);

void notification_feedback_init(feedback_saved_cb_t callback);

// Copy a sample into the writer queue. The callback confirms the durable write.
bool notification_feedback_save(uint32_t token, feedback_vote_t vote, const ancs_notification_t *notification,
                                const char *app_name, const char *rule_category);
