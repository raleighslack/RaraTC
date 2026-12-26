#pragma once
#include "esp_err.h"

// BLE service for the phone app. The app's side is lib/protocol.ts in RaraTC-app:
// change both together. All numbers are little-endian.
//
//   5a9d0001-7c1e-4b52-9f3a-6e2d8c41b7a0   service
//   5a9d0002-...  battery   read, notify   u8 percent
//   5a9d0003-...  set time  write          u16 year, u8 month, day, hour, minute, second, u16 ms
//   5a9d0004-...  config    read, write    u8 role (0 follower, 1 master), u8 group (1-255),
//                                          u8 frame rate (fps_mode in smpte_timecode.h)
//   5a9d0005-...  status    read, notify   see fill_status() in communication.c

esp_err_t bluetooth_main(const char *name);
void ble_deinit(void);

// Tell the connected phones that a value may have changed.
void ble_notify_battery(void);
void ble_notify_status(void);
