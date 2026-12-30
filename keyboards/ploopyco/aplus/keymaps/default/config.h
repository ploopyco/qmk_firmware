/* Copyright 2020 Christopher Courtney, aka Drashna Jael're  (@drashna) <drashna@live.com>
 * Copyright 2019 Sunjun Kim
 * Copyright 2020 Ploopy Corporation
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#define DYNAMIC_KEYMAP_LAYER_COUNT 8

/* Initial LED brightness at startup (0-255). The Ploopy default is the
   brightest of the four board levels, RGBLIGHT_VAL_STEP * 4. */
#ifndef STARTUP_LED_BRIGHTNESS
#    define STARTUP_LED_BRIGHTNESS (RGBLIGHT_VAL_STEP * 4)
#endif

/* Vertical scroll base speed, relative to the stock firmware rate:
   1.0 = stock speed, 0.5 = half speed, 0 = no scrolling. Acceleration
   multiplies this value, so the first revolution lands at
   base * (1 + VERTICAL_SCROLL_ACCEL_FACTOR). The default keymap keeps the
   stock 1.0 speed and leaves acceleration disabled until configured in VIA. */
#ifndef VERTICAL_SCROLL_BASE_SPEED_SCALE
#    define VERTICAL_SCROLL_BASE_SPEED_SCALE 1.0f
#endif

/* Minimum vertical scroll speed, in revolutions per second, for acceleration to
   apply: only revolutions that complete within 1 / this value of a second raise
   the scroll speed. Scrolling slower than this stays at
   VERTICAL_SCROLL_BASE_SPEED_SCALE. 1.0 = one revolution per second.
   Must be greater than 0. */
#ifndef VERTICAL_SCROLL_ACCEL_MIN_REVS_PER_SEC
#    define VERTICAL_SCROLL_ACCEL_MIN_REVS_PER_SEC 0.8f
#endif

/* Vertical scroll acceleration. Each fast full revolution of the vertical
   scroll wheel multiplies the scroll speed by (1 + factor), compounding:
   factor 0.2 gives 1.0x -> 1.2x -> 1.44x -> 1.73x -> ... Set to 0 to disable.
   The default keymap starts with acceleration disabled so stock scrolling is
   unchanged; the VIA Settings tab can enable it. */
#ifndef VERTICAL_SCROLL_ACCEL_FACTOR
#    define VERTICAL_SCROLL_ACCEL_FACTOR 0.0f
#endif

/* Reset vertical scroll acceleration back to 1x after this many milliseconds
   with no vertical scrolling. */
#ifndef VERTICAL_SCROLL_ACCEL_TIMEOUT_MS
#    define VERTICAL_SCROLL_ACCEL_TIMEOUT_MS 500
#endif

/* Trackball config lives at the end of emulated EEPROM, after the dynamic
   keymap macro buffer. Reserve that tail so the macro buffer cannot overlap.
   Keeping the dynamic keymap start unchanged also preserves existing VIA
   EEPROM data across reflashes. */
#define TRACKBALL_CONFIG_EEPROM_SIZE 216
#define TRACKBALL_CONFIG_EEPROM_ADDR (TOTAL_EEPROM_BYTE_COUNT - TRACKBALL_CONFIG_EEPROM_SIZE)
#define DYNAMIC_KEYMAP_EEPROM_MAX_ADDR (TRACKBALL_CONFIG_EEPROM_ADDR - 1)
