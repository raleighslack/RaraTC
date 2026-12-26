#include "civil_time.h"

#define US_PER_SEC 1000000LL
#define SEC_PER_DAY 86400LL

static int64_t floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    return (a % b < 0) ? q - 1 : q;
}

bool civil_is_valid(const civil_time *t) {
    static const uint8_t days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (t->year < 2000 || t->year > 2099 || t->month < 1 || t->month > 12) return false;
    int max_day = days[t->month - 1] + ((t->month == 2 && t->year % 4 == 0) ? 1 : 0);
    return t->day >= 1 && t->day <= max_day && t->hour < 24 && t->minute < 60 && t->second < 60;
}

int64_t civil_to_us(const civil_time *t) {
    // Days since 1970-01-01, counting years from March so that leap days fall at the end
    int64_t y = t->year - (t->month <= 2 ? 1 : 0);
    int64_t era = floor_div(y, 400);
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (t->month + (t->month > 2 ? -3 : 9)) + 2) / 5 + t->day - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;
    return (days * SEC_PER_DAY + t->hour * 3600 + t->minute * 60 + t->second) * US_PER_SEC;
}

void civil_from_us(int64_t us, civil_time *t) {
    int64_t secs = floor_div(us, US_PER_SEC);
    int64_t days = floor_div(secs, SEC_PER_DAY);
    int32_t tod = (int32_t)(secs - days * SEC_PER_DAY);
    int64_t z = days + 719468;
    int64_t era = floor_div(z, 146097);
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    t->day = doy - (153 * mp + 2) / 5 + 1;
    t->month = mp < 10 ? mp + 3 : mp - 9;
    t->year = yoe + era * 400 + (t->month <= 2 ? 1 : 0);
    t->hour = tod / 3600;
    t->minute = (tod / 60) % 60;
    t->second = tod % 60;
}

uint8_t civil_weekday(int64_t us) {
    int64_t days = floor_div(us, US_PER_SEC * SEC_PER_DAY);
    int64_t wd = (days + 4) % 7;        // 1970-01-01 was a Thursday
    return (uint8_t)(wd < 0 ? wd + 7 : wd) + 1;
}
