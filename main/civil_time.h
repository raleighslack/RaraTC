#pragma once
#include <stdbool.h>
#include <stdint.h>

// The shared timeline is "microseconds since 1970-01-01 00:00:00 in local wall-clock time".
typedef struct {
    uint16_t year;      // full year, e.g. 2026
    uint8_t month;      // 1-12
    uint8_t day;        // 1-31
    uint8_t hour;       // 0-23
    uint8_t minute;     // 0-59
    uint8_t second;     // 0-59
} civil_time;

bool civil_is_valid(const civil_time *t);
int64_t civil_to_us(const civil_time *t);
void civil_from_us(int64_t us, civil_time *t);
uint8_t civil_weekday(int64_t us);      // 1 = Sunday ... 7 = Saturday, as in mcp7940.h
