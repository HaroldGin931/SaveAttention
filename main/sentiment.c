#include "sentiment.h"

#include <stdbool.h>
#include <stdint.h>

#include "sentiment_weights.inc"

enum { NEUTRAL, POSITIVE, NEGATIVE, LABEL_COUNT };
static const uint32_t FNV_OFFSET = 2166136261u;
static const uint32_t FNV_PRIME = 16777619u;

static void score_text(const char *text, int32_t scores[LABEL_COUNT])
{
    const uint8_t *cursor = (const uint8_t *)text;
    uint32_t previous = FNV_OFFSET;
    bool has_previous = false;
    while (*cursor) {
        if (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n') {
            has_previous = false;
            ++cursor;
            continue;
        }

        uint32_t unigram = FNV_OFFSET;
        uint32_t bigram = previous;
        do {
            uint8_t byte = *cursor++;
            if (byte >= 'A' && byte <= 'Z') {
                byte += 'a' - 'A';
            }
            unigram = (unigram ^ byte) * FNV_PRIME;
            bigram = (bigram ^ byte) * FNV_PRIME;
        } while ((*cursor & 0xc0) == 0x80);

        for (int i = 0; i < LABEL_COUNT; ++i) {
            scores[i] += weights[unigram % SENTIMENT_BUCKETS][i];
            if (has_previous) {
                scores[i] += weights[bigram % SENTIMENT_BUCKETS][i];
            }
        }
        previous = unigram;
        has_previous = true;
    }
}

const char *sentiment_label(const char *title, const char *subtitle, const char *message)
{
    const char *const labels[] = {"中性", "积极", "消极"};
    int32_t scores[LABEL_COUNT] = {0};
    score_text(title, scores);
    score_text(subtitle, scores);
    score_text(message, scores);

    // Use neutral when neither polarity has a clear lead.
    const int32_t margin = 16;
    if (scores[POSITIVE] > scores[NEUTRAL] + margin && scores[POSITIVE] > scores[NEGATIVE] + margin) {
        return labels[POSITIVE];
    }
    if (scores[NEGATIVE] > scores[NEUTRAL] + margin && scores[NEGATIVE] > scores[POSITIVE] + margin) {
        return labels[NEGATIVE];
    }
    return labels[NEUTRAL];
}
