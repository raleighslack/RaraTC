#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "driver/i2c_master.h"
#include "civil_time.h"

#define MCP7940_I2C         0x6F
#define REG_SECONDS         0x00
#define REG_MINUTES         0x01
#define REG_HOUR            0x02
#define REG_WEEKDAY         0x03
#define REG_DATE            0x04
#define REG_MONTH           0x05
#define REG_YEAR            0x06
#define REG_CONTROL         0x07
#define REG_OSCTRIM         0x08

#define SCL_PIN             6
#define SDA_PIN             7
#define I2C_PORT_NUM        0

#define HOUR_MODE_12        0x01
#define HOUR_MODE_24        0x00
#define AM_INDICATOR        0x00
#define PM_INDICATOR        0x01

enum {
   DAY_INVALID,
   DAY_SUNDAY,
   DAY_MONDAY,
   DAY_TUESDAY,
   DAY_WEDNESDAY,
   DAY_THURSDAY,
   DAY_FRIDAY,
   DAY_SATURDAY
};

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t init_rtc(void);
//Getters
esp_err_t rtc_read_time(civil_time *t);
uint8_t get_rtc_seconds();
uint8_t get_rtc_minutes();
uint8_t get_rtc_hours();
uint8_t get_rtc_weekday();
uint8_t get_rtc_date();
uint8_t get_rtc_month();
uint8_t get_rtc_year();
uint8_t get_rtc_register(uint8_t REG);
//Setters
esp_err_t set_rtc_date_from_bt(uint8_t year, uint8_t month, uint8_t date, uint8_t weekday, uint8_t hour, uint8_t minute, uint8_t second);
esp_err_t set_rtc_seconds(uint8_t seconds);
esp_err_t set_rtc_minutes(uint8_t minutes);
esp_err_t set_rtc_hour_mode24(uint8_t hour);
esp_err_t set_rtc_weekday(uint8_t weekday);
esp_err_t set_rtc_date(uint8_t date);
esp_err_t set_rtc_month(uint8_t month, uint8_t year);
esp_err_t set_rtc_year(uint8_t year); //without the 20
esp_err_t set_rtc_register(uint8_t REG, uint8_t DATA);

#ifdef __cplusplus
}
#endif
