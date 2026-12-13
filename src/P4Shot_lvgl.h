// =============================================================================
//  P4Shot_lvgl.h - optional LVGL helper for P4Shot's pretend taps
// =============================================================================
//  Include this only if your project uses LVGL (v8 or v9). Call it at the top
//  of your touch read callback:
//
//    static void touchRead(lv_indev_t* indev, lv_indev_data_t* data) {
//      if (p4shot::lvglTap(shot, data)) return;   // the PC is tapping
//      ... read your real touch chip here ...
//    }
//
//  Copyright (c) 2026 The P4Shot contributors. MIT License, see LICENSE.
// =============================================================================
#pragma once
#include <lvgl.h>
#include "P4Shot.h"

namespace p4shot {

// If the PC asked for a tap that is still in progress, fills in a press at
// that point and returns true. Otherwise leaves data alone and returns false.
inline bool lvglTap(const P4Shot& shot, lv_indev_data_t* data) {
  uint16_t x, y;
  if (!shot.tapActive(x, y)) return false;
  data->point.x = x;
  data->point.y = y;
  data->state = LV_INDEV_STATE_PRESSED;
  return true;
}

}  // namespace p4shot
