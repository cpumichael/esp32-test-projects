#pragma once
#include "lcd.h"

#define UI_JSON_SIZE 3072
void ui_observe(lcd_metric_t metric, int64_t value);
void ui_stage(const char *literal);
void ui_sample(int64_t timestamp, bool down, bool error);
void ui_presented(void);
int ui_json(char *dst, size_t capacity);
void ui_input(int64_t timestamp);
void ui_queue_stats(unsigned lost, unsigned moves);
