#include "notification_filter.h"

#include <regex.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_log.h"

static const char *TAG = "notification_filter";
extern const char rules_json[] asm("_binary_notification_rules_json_start");

enum { APP_ID, TITLE, SUBTITLE, MESSAGE, ANY_FIELD, PATTERN_COUNT };
static const char *const field_names[PATTERN_COUNT] = {"app_id", "title", "subtitle", "message", "pattern"};

typedef struct {
    regex_t expressions[PATTERN_COUNT];
    unsigned compiled;
    char *category;
} notification_rule_t;

typedef struct {
    notification_rule_t *rules;
    size_t count;
} rule_list_t;

static rule_list_t exclusions;
static rule_list_t inclusions;

static void free_rules(rule_list_t *list)
{
    for (size_t i = 0; i < list->count; ++i) {
        notification_rule_t *rule = &list->rules[i];
        for (size_t field = 0; field < PATTERN_COUNT; ++field) {
            if (rule->compiled & (1U << field)) {
                regfree(&rule->expressions[field]);
            }
        }
        free(rule->category);
    }
    free(list->rules);
    *list = (rule_list_t){0};
}

static bool compile_rule(const cJSON *item, notification_rule_t *rule, bool include)
{
    if (!cJSON_IsObject(item)) {
        return false;
    }
    const char *category = NULL;
    const cJSON *value;
    cJSON_ArrayForEach(value, item) {
        const char *text = cJSON_GetStringValue(value);
        if (!text || !text[0]) {
            return false;
        }
        if (include && strcmp(value->string, "category") == 0 && !category) {
            category = text;
            continue;
        }

        size_t field = 0;
        while (field < PATTERN_COUNT && strcmp(value->string, field_names[field]) != 0) {
            ++field;
        }
        if (field == PATTERN_COUNT || (rule->compiled & (1U << field))) {
            return false;
        }

        regex_t *expression = &rule->expressions[field];
        const int rc = regcomp(expression, text, REG_EXTENDED | REG_NOSUB | REG_ICASE);
        if (rc != 0) {
            char error[96];
            regerror(rc, expression, error, sizeof(error));
            ESP_LOGE(TAG, "Invalid %s regex: %s", value->string, error);
            return false;
        }
        rule->compiled |= 1U << field;
    }

    if (!rule->compiled || (include && !category)) {
        return false;
    }
    if (include) {
        rule->category = strdup(category);
        return rule->category != NULL;
    }
    return true;
}

static bool compile_list(const cJSON *array, rule_list_t *list, bool include)
{
    if (!cJSON_IsArray(array)) {
        return false;
    }
    const size_t count = cJSON_GetArraySize(array);
    if (count) {
        list->rules = calloc(count, sizeof(*list->rules));
        if (!list->rules) {
            return false;
        }
    }
    list->count = count;
    size_t index = 0;
    const cJSON *item;
    cJSON_ArrayForEach(item, array) {
        if (!compile_rule(item, &list->rules[index], include)) {
            ESP_LOGE(TAG, "Invalid %s rule %u", include ? "include" : "exclude", (unsigned)(index + 1));
            return false;
        }
        ++index;
    }
    return true;
}

void notification_filter_init(void)
{
    cJSON *config = cJSON_ParseWithOpts(rules_json, NULL, true);
    bool valid = false;
    if (cJSON_IsArray(config)) {
        valid = compile_list(config, &inclusions, true);
    } else if (cJSON_IsObject(config) && cJSON_GetArraySize(config) == 2) {
        valid = compile_list(cJSON_GetObjectItemCaseSensitive(config, "exclude"), &exclusions, false) &&
                compile_list(cJSON_GetObjectItemCaseSensitive(config, "include"), &inclusions, true);
    }
    cJSON_Delete(config);
    if (!valid) {
        free_rules(&exclusions);
        free_rules(&inclusions);
        ESP_LOGE(TAG, "Invalid notification_rules.json; notifications will be skipped");
        return;
    }
    ESP_LOGI(TAG, "Loaded %u exclusion rules and %u inclusion rules",
             (unsigned)exclusions.count, (unsigned)inclusions.count);
}

static int match_rule(const notification_rule_t *rule, const char *const fields[ANY_FIELD])
{
    for (size_t field = 0; field < ANY_FIELD; ++field) {
        if (!(rule->compiled & (1U << field))) {
            continue;
        }
        if (!fields[field][0]) {
            return REG_NOMATCH;
        }
        int rc = regexec(&rule->expressions[field], fields[field], 0, NULL, 0);
        if (rc != 0) {
            return rc;
        }
    }
    if (!(rule->compiled & (1U << ANY_FIELD))) {
        return 0;
    }
    for (size_t field = 0; field < ANY_FIELD; ++field) {
        if (fields[field][0]) {
            int rc = regexec(&rule->expressions[ANY_FIELD], fields[field], 0, NULL, 0);
            if (rc != REG_NOMATCH) {
                return rc;
            }
        }
    }
    return REG_NOMATCH;
}

const char *notification_filter_match(const ancs_notification_t *notification)
{
    const char *const fields[ANY_FIELD] = {
        [APP_ID] = notification->app_id,
        [TITLE] = notification->title,
        [SUBTITLE] = notification->subtitle,
        [MESSAGE] = notification->message,
    };
    for (size_t i = 0; i < exclusions.count; ++i) {
        if (match_rule(&exclusions.rules[i], fields) != REG_NOMATCH) {
            return NULL;
        }
    }
    for (size_t i = 0; i < inclusions.count; ++i) {
        int rc = match_rule(&inclusions.rules[i], fields);
        if (rc == 0) {
            return inclusions.rules[i].category;
        }
        if (rc != REG_NOMATCH) {
            return NULL;
        }
    }
    return NULL;
}
