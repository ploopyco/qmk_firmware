/* Copyright 2023 Colin Lam (Ploopy Corporation)
 * Copyright 2020 Christopher Courtney, aka Drashna Jael're  (@drashna) <drashna@live.com>
 * Copyright 2019 Sunjun Kim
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
#include QMK_KEYBOARD_H

#include "rgblight.h"
#include "printf.h"

#include "eeprom.h"
#include "../../../../../quantum/process_keycode/process_underglow.h"
#include "../../../common/tmag5273wheel.h"
#include "pointing_device_gestures.h"

#include <string.h>

/* State variables for wheels. */
uint16_t leftwheel_deadzone_center = 0;
uint16_t rightwheel_deadzone_center = 0;

uint16_t leftwheel_current_position = 0;
uint16_t rightwheel_current_position = 0;
uint32_t last_scroll_time = 0;

/* Layer lighting, used to blink when making gestures. */
const rgblight_segment_t PROGMEM righty_nav_layer_colour[] =        RGBLIGHT_LAYER_SEGMENTS( {0, 2, HSV_NAVBLUE} );
const rgblight_segment_t PROGMEM lefty_nav_layer_colour[] =         RGBLIGHT_LAYER_SEGMENTS( {0, 2, HSV_NAVGREEN} );
const rgblight_segment_t PROGMEM control_layer_colour[] =           RGBLIGHT_LAYER_SEGMENTS( {0, 2, HSV_RED} );
const rgblight_segment_t PROGMEM gesture_layer_colour[] =           RGBLIGHT_LAYER_SEGMENTS( {0, 2, HSV_GESTUREYELLOW} );
const rgblight_segment_t PROGMEM option_changed_layer_colour[] =    RGBLIGHT_LAYER_SEGMENTS( {0, 2, HSV_OPTIONCHANGED} );

/* Lighting layer definitions. Later layers take precedence, so these
   are defined in the order that they will be displayed in. */
const rgblight_segment_t *const PROGMEM my_rgb_layers[] = RGBLIGHT_LAYERS_LIST(righty_nav_layer_colour, lefty_nav_layer_colour, control_layer_colour, gesture_layer_colour, option_changed_layer_colour);

/* Colour layer names. */
enum { RIGHTY_NAV_LAYER_COLOUR = 0, LEFTY_NAV_LAYER_COLOUR, CONTROL_LAYER_COLOUR, GESTURE_LAYER_COLOUR, OPTION_CHANGED_LAYER_COLOUR };

 /* EEPROM memory for the various persistent states that the A+ can have. 
    See eeconfig_init_user() for default values and meanings. */
typedef union {
  uint32_t raw;
  struct {
    bool    left_handed :1;
    bool    horizontal_scroll_arrows :1;
    bool    vertical_scroll_arrows :1;
    bool    drag_scroll_mode :1;
    uint8_t led_brightness: 8;
  };
} user_config_t;

user_config_t user_config;

/* Custom keycodes (PKC_*) live in keymap.h so they stay in the QK_KB range
   that VIA can label; see that file for the ordering. */

/* Layer names. */
enum { LAYER_NAV_RIGHT_HANDED = 0, LAYER_NAV_LEFT_HANDED, LAYER_CONTROL, LAYER_GESTURE };

/* Per-layer trackball configuration, stored in the reserved tail of emulated
   EEPROM (see config.h). Keep in sync with via-design.json. */
#define TRACKBALL_CONFIG_MAGIC 0x54424C31UL // "TBL1"
#define TRACKBALL_CONFIG_VERSION 1

enum { TRACKBALL_MODE_MOUSE = 0, TRACKBALL_MODE_GESTURE = 1 };

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t  layer_mode[DYNAMIC_KEYMAP_LAYER_COUNT];
    uint16_t gesture[DYNAMIC_KEYMAP_LAYER_COUNT][NUM_GESTURE_DIRECTIONS];
    uint16_t encoder[DYNAMIC_KEYMAP_LAYER_COUNT][2][2]; // [layer][left=0/right=1][ccw=0/cw=1]
    /* Runtime settings from config.h, exposed in VIA's Settings menu. */
    uint16_t vert_base_speed_pct;      // 0..100 (% of stock vertical scroll speed)
    uint16_t vert_accel_min_tenths;    // 0.1 rev/s units, 1..50
    uint16_t vert_accel_factor_pct;    // 0..99 (% multiplier per fast revolution)
    uint16_t vert_accel_timeout_ms;    // 0..5000 ms
    uint8_t  startup_brightness;       // 0..255
} trackball_config_t;

STATIC_ASSERT(sizeof(trackball_config_t) == TRACKBALL_CONFIG_EEPROM_SIZE,
              "trackball_config_t size must match TRACKBALL_CONFIG_EEPROM_SIZE");
STATIC_ASSERT(TRACKBALL_CONFIG_EEPROM_ADDR + TRACKBALL_CONFIG_EEPROM_SIZE == TOTAL_EEPROM_BYTE_COUNT,
              "trackball config must end exactly at the end of emulated EEPROM");

static trackball_config_t trackball_config;
static uint8_t            gesture_active_layer  = 0xFF; // active gesture-mode layer, or none
static uint8_t            gesture_trigger_layer = LAYER_GESTURE; // layer used by the deferred gesture trigger
/* VIA-programmed encoder action accumulators: [wheel][0=ccw, 1=cw]. */
static int16_t via_wheel_tick[2][2];
static uint8_t via_wheel_tick_layer = 0xFF;

static void reset_vertical_scroll_acceleration(void);

/* Pending vertical scroll from the accelerated-scroll custom keycodes when
   used as buttons or gesture actions. Rotary assignments feed the wheel delta
   directly in pointing_device_task_user(). */
#define ACCEL_SCROLL_KEYCODE_DELTA (TMAG5273_LOWRES_TICK_SIZE * 2)
static int16_t pending_vertical_scroll_delta = 0;

static void add_pending_vertical_scroll(int16_t delta) {
    int32_t next = (int32_t)pending_vertical_scroll_delta + delta;
    if (next > TMAG5273_MAX_SENSOR_VALUE) {
        next = TMAG5273_MAX_SENSOR_VALUE;
    } else if (next < -TMAG5273_MAX_SENSOR_VALUE) {
        next = -TMAG5273_MAX_SENSOR_VALUE;
    }
    pending_vertical_scroll_delta = (int16_t)next;
}

/* Custom value IDs for the VIA Trackball menu (channel 0). */
enum {
    id_tb_layer_mode        = 1,
    id_tb_layer_gesture     = 2,
    id_tb_layer_encoder     = 3,
    id_tb_startup_brightness = 4,
    id_tb_vert_base_speed   = 5,
    id_tb_vert_accel_min    = 6,
    id_tb_vert_accel_factor = 7,
    id_tb_vert_accel_timeout = 8,
};

/* Built-in OS-aware default gesture actions. These are the default gesture
   map for every layer and are exposed as custom keycodes for VIA. */
static void send_builtin_gesture(uint8_t direction) {
    switch( direction ) {
        case 0: /* East, Next Virtual Desktop. */
            if ( detected_host_os() == OS_WINDOWS ) {
                tap_code16( LCG( KC_RIGHT ) );
            } else if (detected_host_os() == OS_LINUX) {
                tap_code16( LCA( KC_RIGHT ) );
            } else {
                tap_code16( LCTL( KC_RIGHT ) );
            }
            break;
        case 1: /* South-East, Paste. */
            tap_code16( C(KC_V) );
            break;
        case 2: /* South, Copy. */
            tap_code16( C(KC_C) );
            break;
        case 3: /* South-West, Cut. */
            tap_code16( C(KC_X) );
            break;
        case 4: /* West, Previous Virtual Desktop. */
            if ( detected_host_os() == OS_WINDOWS ) {
                tap_code16( LCG( KC_LEFT ) );
            } else if (detected_host_os() == OS_LINUX) {
                tap_code16( LCA( KC_LEFT ) );
            } else {
                tap_code16( LCTL( KC_LEFT ) );
            }
            break;
        case 5: /* North-West, Undo. */
            tap_code16( C(KC_Z) );
            break;
        case 6: /* North, Play/Pause Audio. */
            tap_code16( KC_MEDIA_PLAY_PAUSE );
            break;
        case 7: /* North-East, Redo. */
            if ( detected_host_os() == OS_WINDOWS || detected_host_os() == OS_LINUX ) {
                tap_code16( C(KC_Y) );
            } else {
                register_code(KC_LCMD);
                register_code(KC_LSFT);
                tap_code(KC_Z);
                unregister_code(KC_LCMD);
                unregister_code(KC_LSFT);
            }
            break;
        default:
            break;
    }
}

/* Send an arbitrary VIA-selected keycode. Macros and custom keycodes need the
   normal record-processing path; tap_code16() only covers basic keycodes. */
static void tap_via_keycode(uint16_t keycode) {
    if (keycode == KC_NO || keycode == KC_TRNS || keycode == PKC_ENC_DEFAULT) {
        return;
    }

    if (IS_QK_MACRO(keycode)) {
        dynamic_keymap_macro_send(keycode - QK_MACRO);
        return;
    }

    if (IS_QK_KB(keycode)) {
        keyrecord_t record = {.event = MAKE_EVENT(0, 0, true, KEY_EVENT)};
        process_record_kb(keycode, &record);
        record.event.pressed = false;
        record.event.time    = timer_read();
        process_record_kb(keycode, &record);
        return;
    }

#if defined(RGBLIGHT_ENABLE) || defined(RGB_MATRIX_ENABLE)
    if (IS_UNDERGLOW_KEYCODE(keycode)) {
        keyrecord_t record = {.event = MAKE_EVENT(0, 0, true, KEY_EVENT)};
        process_underglow(keycode, &record);
        record.event.pressed = false;
        record.event.time    = timer_read();
        process_underglow(keycode, &record);
        return;
    }
#endif

    if (IS_BASIC_KEYCODE(keycode) || IS_MODIFIER_KEYCODE(keycode) || IS_SYSTEM_KEYCODE(keycode) ||
        IS_CONSUMER_KEYCODE(keycode) || IS_MOUSE_KEYCODE(keycode) || IS_QK_MODS(keycode)) {
        tap_code16(keycode);
        return;
    }

    action_t action = action_for_keycode(keycode);
    if (action.code != ACTION_NO) {
        keyrecord_t record = {.event = MAKE_EVENT(0, 0, true, KEY_EVENT)};
        process_action(&record, action);
        record.event.pressed = false;
        record.event.time    = timer_read();
        process_action(&record, action);
    }
}

static void trackball_config_init_defaults(void) {
    static const uint16_t default_gestures[NUM_GESTURE_DIRECTIONS] = {
        PKC_GESTURE_E, PKC_GESTURE_SE, PKC_GESTURE_S, PKC_GESTURE_SW,
        PKC_GESTURE_W, PKC_GESTURE_NW, PKC_GESTURE_N, PKC_GESTURE_NE,
    };

    memset(&trackball_config, 0, sizeof(trackball_config));
    trackball_config.magic   = TRACKBALL_CONFIG_MAGIC;
    trackball_config.version = TRACKBALL_CONFIG_VERSION;

    for (uint8_t layer = 0; layer < DYNAMIC_KEYMAP_LAYER_COUNT; layer++) {
        trackball_config.layer_mode[layer] = (layer == LAYER_GESTURE) ? TRACKBALL_MODE_GESTURE : TRACKBALL_MODE_MOUSE;
        for (uint8_t direction = 0; direction < NUM_GESTURE_DIRECTIONS; direction++) {
            trackball_config.gesture[layer][direction] = default_gestures[direction];
        }
        for (uint8_t wheel = 0; wheel < 2; wheel++) {
            for (uint8_t direction = 0; direction < 2; direction++) {
                trackball_config.encoder[layer][wheel][direction] = PKC_ENC_DEFAULT;
            }
        }
    }

    /* Default control layer: both wheels adjust volume. Explicit keycodes so
       VIA shows KC_VOLD / KC_VOLU instead of Encoder Default. */
    trackball_config.encoder[LAYER_CONTROL][0][0] = KC_VOLD; // CCW
    trackball_config.encoder[LAYER_CONTROL][0][1] = KC_VOLU; // CW
    trackball_config.encoder[LAYER_CONTROL][1][0] = KC_VOLD; // CCW
    trackball_config.encoder[LAYER_CONTROL][1][1] = KC_VOLU; // CW

    /* Settings from config.h. Stored as integers so VIA can edit them. */
    trackball_config.startup_brightness   = STARTUP_LED_BRIGHTNESS;
    trackball_config.vert_base_speed_pct  = (uint16_t)(VERTICAL_SCROLL_BASE_SPEED_SCALE * 100.0f + 0.5f);
    trackball_config.vert_accel_min_tenths = (uint16_t)(VERTICAL_SCROLL_ACCEL_MIN_REVS_PER_SEC * 10.0f + 0.5f);
    trackball_config.vert_accel_factor_pct = (uint16_t)(VERTICAL_SCROLL_ACCEL_FACTOR * 100.0f + 0.5f);
    trackball_config.vert_accel_timeout_ms = (uint16_t)VERTICAL_SCROLL_ACCEL_TIMEOUT_MS;

    if (trackball_config.vert_base_speed_pct > 100) {
        trackball_config.vert_base_speed_pct = 100;
    }
    if (trackball_config.vert_accel_min_tenths < 1) {
        trackball_config.vert_accel_min_tenths = 1;
    } else if (trackball_config.vert_accel_min_tenths > 50) {
        trackball_config.vert_accel_min_tenths = 50;
    }
    if (trackball_config.vert_accel_factor_pct > 99) {
        trackball_config.vert_accel_factor_pct = 99;
    }
    if (trackball_config.vert_accel_timeout_ms < 1) {
        trackball_config.vert_accel_timeout_ms = 1;
    } else if (trackball_config.vert_accel_timeout_ms > 5000) {
        trackball_config.vert_accel_timeout_ms = 5000;
    }
}

static void trackball_config_save(void) {
    eeprom_update_block(&trackball_config, (void *)(uintptr_t)TRACKBALL_CONFIG_EEPROM_ADDR, sizeof(trackball_config));
}

static void trackball_config_load(void) {
    eeprom_read_block(&trackball_config, (const void *)(uintptr_t)TRACKBALL_CONFIG_EEPROM_ADDR, sizeof(trackball_config));
    if (trackball_config.magic != TRACKBALL_CONFIG_MAGIC || trackball_config.version != TRACKBALL_CONFIG_VERSION) {
        trackball_config_init_defaults();
        trackball_config_save();
    }
    reset_vertical_scroll_acceleration();
}

void via_init_kb(void) {
    trackball_config_load();
}

static uint8_t active_layer_from_state(layer_state_t state) {
    return get_highest_layer(state | default_layer_state);
}

static void sync_gesture_layer(layer_state_t state) {
    uint8_t layer   = active_layer_from_state(state);
    bool    gesture = (layer < DYNAMIC_KEYMAP_LAYER_COUNT) && (trackball_config.layer_mode[layer] == TRACKBALL_MODE_GESTURE);
    if (gesture) {
        if (gesture_active_layer == 0xFF) {
            gesture_active_layer = layer;
            pointing_device_gestures_start();
        } else {
            gesture_active_layer = layer;
        }
    } else if (gesture_active_layer != 0xFF) {
        gesture_trigger_layer = gesture_active_layer;
        gesture_active_layer  = 0xFF;
        pointing_device_gestures_end();
    }
}

void via_custom_value_command_kb(uint8_t *data, uint8_t length) {
    (void)length;
    uint8_t command_id = data[0];
    uint8_t channel_id = data[1];
    uint8_t value_id   = data[2];

    if (channel_id != 0) {
        data[0] = id_unhandled;
        return;
    }

    if (command_id == id_custom_get_value) {
        switch (value_id) {
            case id_tb_layer_mode: {
                uint8_t layer = data[3];
                if (layer < DYNAMIC_KEYMAP_LAYER_COUNT) {
                    data[4] = trackball_config.layer_mode[layer];
                    return;
                }
                break;
            }
            case id_tb_layer_gesture: {
                uint8_t layer     = data[3];
                uint8_t direction = data[4];
                if (layer < DYNAMIC_KEYMAP_LAYER_COUNT && direction < NUM_GESTURE_DIRECTIONS) {
                    uint16_t keycode = trackball_config.gesture[layer][direction];
                    data[5]          = keycode >> 8;
                    data[6]          = keycode & 0xFF;
                    return;
                }
                break;
            }
            case id_tb_layer_encoder: {
                uint8_t layer     = data[3];
                uint8_t encoder   = data[4];
                uint8_t direction = data[5];
                if (layer < DYNAMIC_KEYMAP_LAYER_COUNT && encoder < 2 && direction < 2) {
                    uint16_t keycode = trackball_config.encoder[layer][encoder][direction];
                    data[6]          = keycode >> 8;
                    data[7]          = keycode & 0xFF;
                    return;
                }
                break;
            }
            case id_tb_startup_brightness:
                data[3] = trackball_config.startup_brightness;
                return;
            case id_tb_vert_base_speed:
                data[3] = (uint8_t)trackball_config.vert_base_speed_pct;
                return;
            case id_tb_vert_accel_min:
                data[3] = (uint8_t)trackball_config.vert_accel_min_tenths;
                return;
            case id_tb_vert_accel_factor:
                data[3] = (uint8_t)trackball_config.vert_accel_factor_pct;
                return;
            case id_tb_vert_accel_timeout: {
                uint16_t value = trackball_config.vert_accel_timeout_ms;
                data[3]        = value >> 8;
                data[4]        = value & 0xFF;
                return;
            }
            default:
                break;
        }
        data[0] = id_unhandled;
        return;
    }

    if (command_id == id_custom_set_value) {
        switch (value_id) {
            case id_tb_layer_mode: {
                uint8_t layer = data[3];
                uint8_t mode  = data[4];
                if (layer < DYNAMIC_KEYMAP_LAYER_COUNT && mode <= TRACKBALL_MODE_GESTURE) {
                    trackball_config.layer_mode[layer] = mode;
                    trackball_config_save();
                    memset(via_wheel_tick, 0, sizeof(via_wheel_tick));
                    sync_gesture_layer(layer_state);
                    return;
                }
                break;
            }
            case id_tb_layer_gesture: {
                uint8_t layer     = data[3];
                uint8_t direction = data[4];
                if (layer < DYNAMIC_KEYMAP_LAYER_COUNT && direction < NUM_GESTURE_DIRECTIONS) {
                    trackball_config.gesture[layer][direction] = ((uint16_t)data[5] << 8) | data[6];
                    trackball_config_save();
                    return;
                }
                break;
            }
            case id_tb_layer_encoder: {
                uint8_t layer     = data[3];
                uint8_t encoder   = data[4];
                uint8_t direction = data[5];
                if (layer < DYNAMIC_KEYMAP_LAYER_COUNT && encoder < 2 && direction < 2) {
                    trackball_config.encoder[layer][encoder][direction] = ((uint16_t)data[6] << 8) | data[7];
                    trackball_config_save();
                    memset(via_wheel_tick, 0, sizeof(via_wheel_tick));
                    return;
                }
                break;
            }
            case id_tb_startup_brightness:
                trackball_config.startup_brightness = data[3];
                trackball_config_save();
                return;
            case id_tb_vert_base_speed:
                if (data[3] <= 100) {
                    trackball_config.vert_base_speed_pct = data[3];
                    trackball_config_save();
                    reset_vertical_scroll_acceleration();
                    return;
                }
                break;
            case id_tb_vert_accel_min:
                if (data[3] >= 1 && data[3] <= 50) {
                    trackball_config.vert_accel_min_tenths = data[3];
                    trackball_config_save();
                    reset_vertical_scroll_acceleration();
                    return;
                }
                break;
            case id_tb_vert_accel_factor:
                if (data[3] <= 99) {
                    trackball_config.vert_accel_factor_pct = data[3];
                    trackball_config_save();
                    reset_vertical_scroll_acceleration();
                    return;
                }
                break;
            case id_tb_vert_accel_timeout: {
                uint16_t value = ((uint16_t)data[3] << 8) | data[4];
                if (value >= 1 && value <= 5000) {
                    trackball_config.vert_accel_timeout_ms = value;
                    trackball_config_save();
                    reset_vertical_scroll_acceleration();
                    return;
                }
                break;
            }
            default:
                break;
        }
        data[0] = id_unhandled;
        return;
    }

    if (command_id == id_custom_save) {
        trackball_config_save();
        return;
    }

    data[0] = id_unhandled;
}

/* Called by the pointing-device-gestures module after a flick is completed.
   Resolve the action from the active gesture layer's VIA-programmed map. */
void pointing_device_gestures_trigger(uint8_t direction) {
    uint8_t layer = (gesture_trigger_layer < DYNAMIC_KEYMAP_LAYER_COUNT) ? gesture_trigger_layer : LAYER_GESTURE;
    if (direction >= NUM_GESTURE_DIRECTIONS) {
        return;
    }

    tap_via_keycode(trackball_config.gesture[layer][direction]);

    /* Flash light to indicate successful gesture processing. */
    rgblight_blink_layer(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT*2);
}

/* Mouse gestures keymap. Since we cannot use custom keycodes in this array and
   we've overridden the function that uses it, we define this here with
   KC_NO (no action) to prevent a compiler error. The actual actions come from
   the active gesture layer's VIA-programmed map in pointing_device_gestures_trigger(). */
const uint16_t PROGMEM pointing_device_gestures[NUM_GESTURE_DIRECTIONS] = GESTURES_CARDINAL_AND_ORDINAL_DIRECTIONS(KC_NO, KC_NO, KC_NO, KC_NO, KC_NO, KC_NO, KC_NO, KC_NO);

/* Keymap. Layer 3 is the default gesture layer; any layer can be switched
   between "Mouse movement" and "Gesture" in VIA's Trackball menu. Layers 4-7
   are free VIA layers. */
const uint16_t PROGMEM keymaps[][MATRIX_ROWS][MATRIX_COLS] = {
    // Base layer with the default right-handed navigation mapping.
    [LAYER_NAV_RIGHT_HANDED] = LAYOUT(  MS_BTN4, MS_BTN5, PKC_DRAG_SCROLL, MS_BTN2, 
                                        MS_BTN1, MS_BTN3, 
                                      MO(LAYER_GESTURE), TG(LAYER_CONTROL)),
    // Mirror-image of the right-handed mapping for left-handed use.
    [LAYER_NAV_LEFT_HANDED] = LAYOUT(   MS_BTN2, PKC_DRAG_SCROLL, MS_BTN4, MS_BTN5, 
                                        MS_BTN3, MS_BTN1, 
                                     TG(LAYER_CONTROL), MO(LAYER_GESTURE)),
    // Control layer with all of the default customization options.
    [LAYER_CONTROL] = LAYOUT(           PKC_BLINKY_DPI_CONFIG, PKC_ADJUST_LED_BRIGHTNESS, PKC_TGL_VERT_SCRL, PKC_TGL_HORIZ_SCRL,
                                        PKC_TGL_MIRROR, PKC_TGL_DRAG_SCRL, 
                                        TG(LAYER_CONTROL), TG(LAYER_CONTROL) ),
    // Default gesture layer: transparent so the base layer buttons remain usable while held.
    [LAYER_GESTURE] = LAYOUT(_______, _______, _______, _______, _______, _______, _______, _______),
    [4] = LAYOUT( _______, _______, _______, _______, _______, _______, _______, _______ ),
    [5] = LAYOUT( _______, _______, _______, _______, _______, _______, _______, _______ ),
    [6] = LAYOUT( _______, _______, _______, _______, _______, _______, _______, _______ ),
    [7]             = LAYOUT(_______, _______, _______, _______, _______, _______, _______, _______)};

/* Called whenever layers are modified. */
layer_state_t layer_state_set_user(layer_state_t state) {
    /* Start/stop gesture tracking when the active layer's mode changes. */
    sync_gesture_layer(state);

    /* Set layer colours. Every non-active layer must be explicitly disabled:
       rgblight_set_layer_state() only toggles one bit in the enabled-layer
       mask, and later layers take precedence over earlier ones. Leaving a
       stale layer enabled would make its colour win forever (e.g. the gesture
       layer staying orange after it has been used once). */

    rgblight_set_layer_state(RIGHTY_NAV_LAYER_COLOUR, false);
    rgblight_set_layer_state(LEFTY_NAV_LAYER_COLOUR, false);
    rgblight_set_layer_state(CONTROL_LAYER_COLOUR, false);
    rgblight_set_layer_state(GESTURE_LAYER_COLOUR, false);

    uint8_t active_layer = active_layer_from_state(state);
    bool    gesture_mode = (active_layer < DYNAMIC_KEYMAP_LAYER_COUNT) &&
                           (trackball_config.layer_mode[active_layer] == TRACKBALL_MODE_GESTURE);

    if (gesture_mode) {
        rgblight_set_layer_state(GESTURE_LAYER_COLOUR, true);
        dprintf("change layer: gesture mode (%u)\n", active_layer);
    } else {
        switch (active_layer) {
        case LAYER_NAV_RIGHT_HANDED:
            rgblight_set_layer_state(RIGHTY_NAV_LAYER_COLOUR, true);
            dprintf("change layer: right-handed nav\n");
            break;
        case LAYER_NAV_LEFT_HANDED:
            rgblight_set_layer_state(LEFTY_NAV_LAYER_COLOUR, true);
            dprintf("change layer: left-handed nav\n");
            break;
        case LAYER_CONTROL:
            rgblight_set_layer_state(CONTROL_LAYER_COLOUR, true);
            dprintf("change layer: control\n");
            break;
        default:
            rgblight_setrgb(RGB_CYAN);
                dprintf("change layer: mouse mode (%u)\n", active_layer);
            break;
    }
    }
    return state;
}

/* Set sane defaults when EEPROM is reset. */
void eeconfig_init_user(void) {
    user_config.raw = 0;

    user_config.left_handed = false;                // Right-handed.
    user_config.horizontal_scroll_arrows = false;   // False = Scroll events, True = left/right arrows.
    user_config.vertical_scroll_arrows = false;     // False = Scroll events, True = up/down arrows.
    user_config.drag_scroll_mode = false;           // Hold to activate.
    user_config.led_brightness = 4;                 // Brightest mode by default.

    eeconfig_update_user(user_config.raw);
}

void keyboard_pre_init_user(void) {
    /* Set up GPIO for both TMAG sensors. */
    gpio_set_pin_output_push_pull(TMAG5273_D0_PWR_PIN);
    gpio_set_pin_output_push_pull(TMAG5273_D1_PWR_PIN);
    gpio_write_pin_low(TMAG5273_D0_PWR_PIN);
    gpio_write_pin_low(TMAG5273_D1_PWR_PIN);
}

void keyboard_post_init_user(void) {
    /* ============================ Debug Setup ============================ */

    /* If you turn these on, also uncomment CONSOLE_ENABLE = yes in
       post_rules.mk! */
    //debug_enable = true;
    //debug_matrix=true;
    //debug_keyboard=true;
    //debug_mouse=true;

    /* ========================== Scroll Wheel Setup ======================= */

    /* Start up the two wheels. */
    tmag5273_init();

    /* Init TMAG5273 D0 (left wheel) */
    gpio_write_pin_high(TMAG5273_D0_PWR_PIN);
    wait_us(370);  // TMAG tstart_power_up, plus 100us margin
    tmag5273_init_device(TMAG5273_D0_I2C_ADDRESS);
    wait_ms(20);
    leftwheel_current_position = tmag5273_get_angle(TMAG5273_D0_I2C_ADDRESS);
    leftwheel_deadzone_center = leftwheel_current_position;

    /* Init TMAG5273 D1 (right wheel) */
    gpio_write_pin_high(TMAG5273_D1_PWR_PIN);
    wait_us(370);  // TMAG tstart_power_up, plus 100us margin
    tmag5273_init_device(TMAG5273_D1_I2C_ADDRESS);
    wait_ms(20);
    rightwheel_current_position = tmag5273_get_angle(TMAG5273_D1_I2C_ADDRESS);
    rightwheel_deadzone_center = rightwheel_current_position;

    /* =================== Persistent Configuration Setup ================== */

    /* Load up configuration details from the EEPROM. */
    user_config.raw = eeconfig_read_user();

    /* Set the startup layer based on handed-ness. */
    if( user_config.left_handed ) {
        layer_on(LAYER_NAV_LEFT_HANDED);
    }

    /* ============================ Lighting Setup ========================= */

    /* Enable the LED layers. */
    rgblight_layers = my_rgb_layers;

    /* Enable RGB lighting for layer indicators. */
    rgblight_enable_noeeprom();
    rgblight_mode_noeeprom(RGBLIGHT_MODE_STATIC_LIGHT);

    /* Set the initial brightness from the VIA-configurable startup setting. */
    rgblight_sethsv(0, 0, trackball_config.startup_brightness);
}  

bool process_record_user(uint16_t keycode, keyrecord_t* record) {
    switch (keycode) {
        case PKC_TGL_VERT_SCRL:
            if (record->event.pressed) {
                user_config.vertical_scroll_arrows ^= 1;
                eeconfig_update_user(user_config.raw);

                if( user_config.vertical_scroll_arrows ) {
                    rgblight_blink_layer(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT*2);
                    dprintf("Vert. scroll = arrows.\n");
                } else {
                    rgblight_blink_layer_repeat(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT, 2);
                    dprintf("Vert. scroll = scroll events.\n");
                }
            }
            return true;
        case PKC_TGL_HORIZ_SCRL:
            if (record->event.pressed) {
                user_config.horizontal_scroll_arrows ^= 1;
                eeconfig_update_user(user_config.raw);

                if( user_config.horizontal_scroll_arrows ) {
                    rgblight_blink_layer(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT*2);
                    dprintf("Horiz. scroll = arrows.\n");
                } else {
                    rgblight_blink_layer_repeat(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT, 2);
                    dprintf("Horiz. scroll = scroll events.\n");
                }
            }
            return true;
        case PKC_ACCEL_SCROLL_UP:
            if (record->event.pressed) {
                add_pending_vertical_scroll(-ACCEL_SCROLL_KEYCODE_DELTA);
            }
            return true;
        case PKC_ACCEL_SCROLL_DOWN:
            if (record->event.pressed) {
                add_pending_vertical_scroll(ACCEL_SCROLL_KEYCODE_DELTA);
            }
            return true;
        case PKC_TGL_MIRROR:
            if (record->event.pressed) {
                /* Toggle handed-ness, record new state to EEPROM. */
                user_config.left_handed ^= 1;
                eeconfig_update_user(user_config.raw);

                if (user_config.left_handed) {
                    dprintf("Lefty nav mode.\n");
                    layer_on(LAYER_NAV_LEFT_HANDED);
                    rgblight_blink_layer(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT * 2);
                } else {
                    dprintf("Righty nav mode.\n");
                    layer_off(LAYER_NAV_LEFT_HANDED);
                    rgblight_blink_layer_repeat(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT, 2);
                }
            }
            return true;
        case PKC_TGL_DRAG_SCRL:
            if (record->event.pressed) {
                user_config.drag_scroll_mode ^= 1;
                eeconfig_update_user(user_config.raw);

                if( user_config.drag_scroll_mode ) {
                    rgblight_blink_layer(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT*2);
                    dprintf("Drag scroll: toggle to activate.\n");
                } else {
                    rgblight_blink_layer_repeat(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT, 2);
                    dprintf("Drag scroll: hold to activate.\n");
                }
            }
            return true;
        case PKC_GESTURE_E:
        case PKC_GESTURE_SE:
        case PKC_GESTURE_S:
        case PKC_GESTURE_SW:
        case PKC_GESTURE_W:
        case PKC_GESTURE_NW:
        case PKC_GESTURE_N:
        case PKC_GESTURE_NE:
            if (record->event.pressed) {
                send_builtin_gesture(keycode - PKC_GESTURE_E);
            }
            return true;
        case PKC_WIN_LEFT:
            if (record->event.pressed) {
                /* Cancel any pending gesture -- easier to accidentally move the ball than press a button. */
                pointing_device_gestures_cancel();

                /* mac: ctrl+option+left, linux: ctrl+windows+left, windows: windows+left */
                if (detected_host_os() == OS_WINDOWS) {
                    register_code(KC_LGUI);
                    tap_code(KC_LEFT);
                    unregister_code(KC_LGUI);
                } else if (detected_host_os() == OS_LINUX) {
                    register_code(KC_LCTL);
                    register_code(KC_LGUI);
                    tap_code(KC_LEFT);
                    unregister_code(KC_LCTL);
                    unregister_code(KC_LGUI);
                } else {
                    register_code(KC_LCTL);
                    register_code(KC_LALT);
                    register_code(KC_LGUI);
                    tap_code(KC_LEFT);
                    unregister_code(KC_LCTL);
                    unregister_code(KC_LALT);
                    unregister_code(KC_LGUI);
                }
            }
            return true;
        case PKC_WIN_RIGHT:
            if (record->event.pressed) {
                /* Cancel any pending gesture -- easier to accidentally move the ball than press a button. */
                pointing_device_gestures_cancel();

                /* mac: ctrl+option+right, linux: ctrl+windows+right, windows: windows+right */
                if (detected_host_os() == OS_WINDOWS) {
                    register_code(KC_LGUI);
                    tap_code(KC_RIGHT);
                    unregister_code(KC_LGUI);
                } else if (detected_host_os() == OS_LINUX) {
                    register_code(KC_LCTL);
                    register_code(KC_LGUI);
                    tap_code(KC_RIGHT);
                    unregister_code(KC_LCTL);
                    unregister_code(KC_LGUI);
                } else {
                    register_code(KC_LCTL);
                    register_code(KC_LALT);
                    register_code(KC_LGUI);
                    tap_code(KC_RIGHT);
                    unregister_code(KC_LCTL);
                    unregister_code(KC_LALT);
                    unregister_code(KC_LGUI);
                }
            }
            return true;
        case PKC_WIN_MAXIMIZE:
            if (record->event.pressed) {
                /* Cancel any pending gesture -- easier to accidentally move the ball than press a button. */
                pointing_device_gestures_cancel();

                /* mac: ctrl+option+enter, linux: win+f, windows: windows+up */
                if (detected_host_os() == OS_WINDOWS) {
                    register_code(KC_LGUI);
                    tap_code(KC_UP);
                    unregister_code(KC_LGUI);
                } else if (detected_host_os() == OS_LINUX) {
                    register_code(KC_LGUI);
                    tap_code(KC_F);
                    unregister_code(KC_LGUI);
                } else {
                    register_code(KC_LCTL);
                    register_code(KC_LALT);
                    tap_code(KC_ENTER);
                    unregister_code(KC_LCTL);
                    unregister_code(KC_LALT);
            }
            }
            return true; 
        case PKC_DRAG_SCROLL:
            if( user_config.drag_scroll_mode ) {
                if (record->event.pressed) {
                    toggle_drag_scroll();
                }
            } else {
                is_drag_scroll = record->event.pressed;
            }
            return true;
        case PKC_ADJUST_LED_BRIGHTNESS:
            /* Cycle the board's brightness levels. Go back to the first level
               when the brightest is reached. */
            if (record->event.pressed) {
                if( rgblight_get_val() >= RGBLIGHT_VAL_STEP * 4 ) {
                    rgblight_decrease_val_noeeprom();
                    rgblight_decrease_val_noeeprom();
                    rgblight_decrease_val_noeeprom();
                    user_config.led_brightness = 1;
                } else {
                    rgblight_increase_val_noeeprom();
                    user_config.led_brightness += 1;
                }
                eeconfig_update_user(user_config.raw);

                trackball_config.startup_brightness = rgblight_get_val();
                trackball_config_save();

                dprintf("Adjusted LED brightness. Current brightness = %d/255\n", rgblight_get_val());
            }
            return true;
        case PKC_BLINKY_DPI_CONFIG:
            if (record->event.pressed) {
                cycle_dpi();

                dprintf("DPI changed. Current DPI = %d\n", dpi_array[keyboard_config.dpi_config]);
                rgblight_blink_layer_repeat(OPTION_CHANGED_LAYER_COLOUR, OPTION_CHANGE_BLINK_TIMEOUT, keyboard_config.dpi_config + 1);
            }
            return true;         
        case PKC_LED_BRIGHTNESS_UP:
            if (record->event.pressed) {
                rgblight_increase_val_noeeprom();
                dprintf("Adjusted LED brightness up. Current brightness = %d/255\n", rgblight_get_val());
            }
            return true;
        case PKC_LED_BRIGHTNESS_DOWN:
            if (record->event.pressed) {
                rgblight_decrease_val_noeeprom();
                dprintf("Adjusted LED brightness down. Current brightness = %d/255\n", rgblight_get_val());
            }
            return true;
        case PKC_ENC_DEFAULT:
            /* Wheel-action sentinel; handled by the wheel processor. */
            return true;
        default:
            return true;
    }
}

/* State variables for the scroll wheels. Vertical/horizontal are resolved
   after applying the left-handed wheel-role swap. */
int16_t vertical_lowres_scroll_tick   = 0;
int16_t horizontal_lowres_scroll_tick = 0;

int16_t vertical_arrow_scroll_tick   = 0;
int16_t horizontal_arrow_scroll_tick = 0;

int16_t leftwheel_volume_scroll_tick = 0;
int16_t rightwheel_volume_scroll_tick = 0;

static void tap_via_wheel_action(uint8_t wheel, uint8_t direction, int16_t magnitude, uint16_t keycode) {
    if (keycode == PKC_ENC_DEFAULT || keycode == KC_NO || keycode == KC_TRNS) {
        return;
    }
    via_wheel_tick[wheel][direction] += magnitude;
    if (via_wheel_tick[wheel][direction] > TMAG5273_VOLUME_SCROLL_TICK_SIZE) {
        tap_via_keycode(keycode);
        via_wheel_tick[wheel][direction] = 0;
    }
}

/* Accelerated vertical scroll keycodes feed the vertical scroll acceleration
   pipeline relative to the scroll direction, not the physical wheel direction. */
static bool handle_accel_scroll_action(uint16_t keycode, int16_t magnitude, int16_t *vertical_delta) {
    if (keycode == PKC_ACCEL_SCROLL_UP) {
        *vertical_delta -= magnitude;
        return true;
    }
    if (keycode == PKC_ACCEL_SCROLL_DOWN) {
        *vertical_delta += magnitude;
        return true;
    }
    return false;
}

uint32_t leftwheel_timeout = 0;
uint32_t rightwheel_timeout = 0;

/* ====================== Vertical scroll acceleration ====================== */
/* One physical revolution of the wheel, in TMAG5273 angle units (see
   TMAG5273_MAX_SENSOR_VALUE). */
#define VERT_ACCEL_UNITS_PER_REV TMAG5273_MAX_SENSOR_VALUE
/* The multiplier is held in 1/256ths so no floating point math runs on the MCU. */
#define VERT_ACCEL_ONE_Q8 256
/* Deltas this small are sensor noise, not wheel movement -- the same threshold
   the wheel timeout logic above uses. They must not feed the acceleration
   state, or they would scale up with the multiplier and, worse, refresh the
   idle timer often enough that the speed never resets. */
#define VERT_ACCEL_NOISE_THRESHOLD 2
/* Safety ceiling so a long uninterrupted spin cannot produce absurd speeds,
   expressed as a multiple of the base speed. Keep the resulting absolute
   multiplier below ~11x: the largest possible delta
   (TMAG5273_MAX_SENSOR_VALUE/2) times it has to fit into an int16_t. */
#ifndef VERTICAL_SCROLL_ACCEL_MAX_MULTIPLIER
#    define VERTICAL_SCROLL_ACCEL_MAX_MULTIPLIER 8.0f
#endif
#define VERT_ACCEL_MAX_MULTIPLIER_Q8 ((int32_t)(VERTICAL_SCROLL_ACCEL_MAX_MULTIPLIER * 256.0f + 0.5f))

/* Runtime settings, expressed as integer percentages/tenths in EEPROM. */
static int32_t vert_accel_base_q8(void) {
    uint16_t pct = trackball_config.vert_base_speed_pct;
    if (pct > 100) {
        pct = 100;
    }
    return ((int32_t)pct * VERT_ACCEL_ONE_Q8 + 50) / 100;
}

static int32_t vert_accel_factor_q8(void) {
    uint16_t pct = trackball_config.vert_accel_factor_pct;
    if (pct > 99) {
        pct = 99;
    }
    return ((int32_t)pct * VERT_ACCEL_ONE_Q8 + 50) / 100;
}

static uint32_t vert_accel_min_rev_period_ms(void) {
    uint16_t tenths = trackball_config.vert_accel_min_tenths;
    if (tenths < 1) {
        tenths = 1;
    }
    return 10000 / tenths;
}

static int32_t vert_accel_max_q8(int32_t base_q8) {
    return (base_q8 * VERT_ACCEL_MAX_MULTIPLIER_Q8) / VERT_ACCEL_ONE_Q8;
}

/* Current speed multiplier, in 1/256ths (base_q8 = unaccelerated). */
static int32_t  vert_accel_mult_q8  = 0;
/* Rotation accrued toward the next full revolution, in angle units. */
static uint16_t vert_accel_rev_units = 0;
/* Sub-unit scroll remainder, carried so that small deltas are not lost. */
static int32_t vert_accel_residue = 0;
/* Timestamp of the last vertical scroll input. */
static uint32_t vert_accel_last_input = 0;
/* Timestamp at which the revolution currently being accrued started. */
static uint32_t vert_accel_rev_start = 0;

static void reset_vertical_scroll_acceleration(void) {
    vert_accel_mult_q8   = vert_accel_base_q8();
    vert_accel_rev_units = 0;
    vert_accel_residue   = 0;
    vert_accel_last_input = timer_read32();
    vert_accel_rev_start  = vert_accel_last_input;
}

/* Fold one poll's worth of vertical rotation into the acceleration state and
   return the accelerated delta for that poll.

   Only fast scrolling accelerates: a revolution that completes within the
   configured minimum-speed period multiplies the speed by (1 + factor). A
   slower revolution leaves the speed alone -- slow scrolling neither grows
   nor drops the rate, it keeps whatever the rate already is. The one thing
   that lowers the rate back to the base speed is a gap of the configured
   timeout or more since the last input, i.e. the wheel actually stopping. */
static int16_t vertical_scroll_accelerate(int16_t delta) {
    int32_t base_q8 = vert_accel_base_q8();
    if (base_q8 <= 0) {
        return 0;
    }

    /* Pass jitter straight through, unscaled and without touching the
       multiplier or the idle timer. */
    if (delta <= VERT_ACCEL_NOISE_THRESHOLD && delta >= -VERT_ACCEL_NOISE_THRESHOLD) {
        return delta;
    }

    uint32_t now = timer_read32();
    uint32_t dt  = timer_elapsed32(vert_accel_last_input);
    if (dt == 0) {
        dt = 1;
    }

    /* First input after a long pause: start over from the base speed, and do
       not count the pause itself. */
    if (dt >= trackball_config.vert_accel_timeout_ms) {
        vert_accel_mult_q8   = base_q8;
        vert_accel_rev_units = 0;
        vert_accel_residue   = 0;
        /* Do not charge the pause to the revolution that starts now. */
        dt = 0;
    }
    vert_accel_last_input = now;

    /* Accrue rotation toward the next full revolution. A delta never exceeds
       half a revolution (TMAG5273_MAX_SENSOR_VALUE/2), so at most one boundary
       is crossed per poll. */
    uint16_t accrued = (delta < 0) ? (uint16_t)-delta : (uint16_t)delta;
    if (vert_accel_rev_units == 0) {
        /* Time the revolution from the start of this poll. */
        vert_accel_rev_start = now - dt;
    }

    uint16_t total = vert_accel_rev_units + accrued;
    if (total < VERT_ACCEL_UNITS_PER_REV) {
        vert_accel_rev_units = total;
    } else {
        uint32_t rev_elapsed = timer_elapsed32(vert_accel_rev_start);
        vert_accel_rev_units = total - VERT_ACCEL_UNITS_PER_REV;
        vert_accel_rev_start = now;

        /* Only a fast revolution multiplies the speed, by (1 + factor). A slow
           one leaves it untouched: slow scrolling must not change the rate,
           only the idle timeout above may reset it. */
        int32_t factor_q8 = vert_accel_factor_q8();
        if (factor_q8 > 0 && rev_elapsed <= vert_accel_min_rev_period_ms()) {
            vert_accel_mult_q8 += (vert_accel_mult_q8 * factor_q8) / VERT_ACCEL_ONE_Q8;
            int32_t max_q8 = vert_accel_max_q8(base_q8);
            if (vert_accel_mult_q8 > max_q8) {
                vert_accel_mult_q8 = max_q8;
            }
        }
    }

    /* Scale, carrying the truncated fraction into the next call. */
    int32_t scaled = (int32_t)delta * vert_accel_mult_q8 + vert_accel_residue;
    vert_accel_residue = scaled % VERT_ACCEL_ONE_Q8;
    return (int16_t)(scaled / VERT_ACCEL_ONE_Q8);
}

report_mouse_t pointing_device_task_user(report_mouse_t mouse_report) {
    // throttle reads
    if (timer_elapsed32(last_scroll_time) > 10) {
        uint16_t leftwheel_rawangle = tmag5273_get_angle(TMAG5273_D0_I2C_ADDRESS);
        uint16_t rightwheel_rawangle = tmag5273_get_angle(TMAG5273_D1_I2C_ADDRESS);

        int16_t leftwheel_deadzone_distance = calculate_deadzone_distance( leftwheel_rawangle, &leftwheel_deadzone_center );
        int16_t rightwheel_deadzone_distance = calculate_deadzone_distance( rightwheel_rawangle, &rightwheel_deadzone_center );

        int16_t leftwheel_delta = calculate_wheel_delta( leftwheel_rawangle, leftwheel_current_position );
        leftwheel_current_position = leftwheel_rawangle;

        int16_t rightwheel_delta = calculate_wheel_delta( rightwheel_rawangle, rightwheel_current_position );
        rightwheel_current_position = rightwheel_rawangle;

        /* If either wheel moved, we reset the timeout counter. Else, we start 
           counting inactivity. */
        if( abs(leftwheel_delta) > 2 ) { 
            leftwheel_timeout = 0;
        } else {
            /* Don't increment forever, you'll get rollover. */
            if( leftwheel_timeout < TMAG5273_DEADZONE_PROTECTOR_TIMEOUT ) {
                leftwheel_timeout += timer_elapsed32(last_scroll_time);
            }
        }
        if( abs(rightwheel_delta) > 2 ) { 
            rightwheel_timeout = 0; 
        } else {
            /* Don't increment forever, you'll get rollover. */
            if( rightwheel_timeout < TMAG5273_DEADZONE_PROTECTOR_TIMEOUT ) {
                rightwheel_timeout += timer_elapsed32(last_scroll_time);
            }
        }

        /* Reset the counter so we know when to next perform all this scroll processing. */
        last_scroll_time = timer_read32();

        /* If either of the wheels times out, we move the deadzone window to
           where the position is. This prevents spurious scroll events. */
        if (leftwheel_timeout >= TMAG5273_DEADZONE_PROTECTOR_TIMEOUT && leftwheel_timeout < TMAG5273_DEADZONE_PROTECTOR_TIMEOUT * 2) {
            leftwheel_deadzone_center = leftwheel_current_position;
            dprintf("Left wheel timeout, deadzone moved to: %d\n", leftwheel_deadzone_center);
            
            /* Set the timeout to a large number so that we only shift the window once. */
            leftwheel_timeout = TMAG5273_DEADZONE_PROTECTOR_TIMEOUT * 4;
        }
        if (rightwheel_timeout >= TMAG5273_DEADZONE_PROTECTOR_TIMEOUT && rightwheel_timeout < TMAG5273_DEADZONE_PROTECTOR_TIMEOUT * 2) {
            rightwheel_deadzone_center = rightwheel_current_position;
            dprintf("Right wheel timeout, deadzone moved to: %d\n", rightwheel_deadzone_center);
            
            /* Set the timeout to a large number so that we only shift the window once. */
            rightwheel_timeout = TMAG5273_DEADZONE_PROTECTOR_TIMEOUT * 4;
        }

        uint8_t active_layer = active_layer_from_state(layer_state);
        if (active_layer >= DYNAMIC_KEYMAP_LAYER_COUNT) {
            active_layer = DYNAMIC_KEYMAP_LAYER_COUNT - 1;
        }
        bool gesture_layer = (trackball_config.layer_mode[active_layer] == TRACKBALL_MODE_GESTURE);
        bool left_handed   = user_config.left_handed || (active_layer == LAYER_NAV_LEFT_HANDED);

        if (via_wheel_tick_layer != active_layer) {
            via_wheel_tick_layer = active_layer;
            memset(via_wheel_tick, 0, sizeof(via_wheel_tick));
        }

        /* Encoder entries are [layer][left=0/right=1][ccw=0/cw=1]. Positive
           delta is clockwise. PKC_ENC_DEFAULT means built-in wheel behavior on
           mouse-mode layers and no action on gesture-mode layers. */
        uint16_t left_ccw  = trackball_config.encoder[active_layer][0][0];
        uint16_t left_cw   = trackball_config.encoder[active_layer][0][1];
        uint16_t right_ccw = trackball_config.encoder[active_layer][1][0];
        uint16_t right_cw  = trackball_config.encoder[active_layer][1][1];

        /* The default control layer adjusts volume with both wheels. Keep that
           behavior if a direction is left at Encoder Default. */
        if (active_layer == LAYER_CONTROL) {
            if (left_ccw == PKC_ENC_DEFAULT) {
                left_ccw = KC_VOLD;
            }
            if (left_cw == PKC_ENC_DEFAULT) {
                left_cw = KC_VOLU;
            }
            if (right_ccw == PKC_ENC_DEFAULT) {
                right_ccw = KC_VOLD;
            }
            if (right_cw == PKC_ENC_DEFAULT) {
                right_cw = KC_VOLU;
            }
        }

        int16_t accelerated_scroll_delta = pending_vertical_scroll_delta;
        pending_vertical_scroll_delta    = 0;

        int16_t left_native_delta  = 0;
        int16_t right_native_delta = 0;

        if (leftwheel_delta > 0) {
            if (!handle_accel_scroll_action(left_cw, leftwheel_delta, &accelerated_scroll_delta)) {
                if (left_cw == PKC_ENC_DEFAULT) {
                    if (!gesture_layer) {
                        left_native_delta = leftwheel_delta;
                    }
                } else {
                    tap_via_wheel_action(0, 1, leftwheel_delta, left_cw);
                }
            }
        } else if (leftwheel_delta < 0) {
            if (!handle_accel_scroll_action(left_ccw, -leftwheel_delta, &accelerated_scroll_delta)) {
                if (left_ccw == PKC_ENC_DEFAULT) {
                    if (!gesture_layer) {
                        left_native_delta = leftwheel_delta;
                    }
                } else {
                    tap_via_wheel_action(0, 0, -leftwheel_delta, left_ccw);
                }
            }
        }

        if (rightwheel_delta > 0) {
            if (!handle_accel_scroll_action(right_cw, rightwheel_delta, &accelerated_scroll_delta)) {
                if (right_cw == PKC_ENC_DEFAULT) {
                    if (!gesture_layer) {
                        right_native_delta = rightwheel_delta;
                    }
                } else {
                    tap_via_wheel_action(1, 1, rightwheel_delta, right_cw);
                }
            }
        } else if (rightwheel_delta < 0) {
            if (!handle_accel_scroll_action(right_ccw, -rightwheel_delta, &accelerated_scroll_delta)) {
                if (right_ccw == PKC_ENC_DEFAULT) {
                    if (!gesture_layer) {
                        right_native_delta = rightwheel_delta;
            }
                } else {
                    tap_via_wheel_action(1, 0, -rightwheel_delta, right_ccw);
            }
            }
        }

        int16_t vertical_delta   = 0;
        int16_t horizontal_delta = 0;

        if (gesture_layer) {
            if (accelerated_scroll_delta == 0) {
                return mouse_report;
            }
            vertical_delta = accelerated_scroll_delta;
        } else if (active_layer == LAYER_CONTROL) {
            /* All control-layer wheel actions are tapped above. */
            if (accelerated_scroll_delta == 0) {
            return mouse_report;
        }
            vertical_delta = accelerated_scroll_delta;
        } else {
            /* Default right-handed behavior: left wheel vertical, right wheel
               horizontal. The left-handed layer swaps the two roles. */
            if (left_handed) {
                vertical_delta   = right_native_delta;
                horizontal_delta = left_native_delta;
            } else {
                vertical_delta   = left_native_delta;
                horizontal_delta = right_native_delta;
            }
            vertical_delta += accelerated_scroll_delta;
        }

        /* Vertical scrolling accelerates while the vertical wheel keeps turning. */
        vertical_delta = vertical_scroll_accelerate(vertical_delta);

        /* Horizontal scroll arrow mode. */
        if( user_config.horizontal_scroll_arrows ) {
            horizontal_arrow_scroll_tick += horizontal_delta;

            if (horizontal_arrow_scroll_tick > TMAG5273_HORIZ_SCROLL_TICK_SIZE) {
                    tap_code(KC_RIGHT);
                horizontal_arrow_scroll_tick = 0;
            } else if (horizontal_arrow_scroll_tick < -TMAG5273_HORIZ_SCROLL_TICK_SIZE) {
                    tap_code(KC_LEFT);
                horizontal_arrow_scroll_tick = 0;
            }
            /* Do not scroll and arrow at the same time. */
            horizontal_delta = 0;
        }

        /* Vertical scroll arrow mode. */
        if( user_config.vertical_scroll_arrows ) {
            vertical_arrow_scroll_tick += vertical_delta;

            if (vertical_arrow_scroll_tick > TMAG5273_VERT_SCROLL_TICK_SIZE) {
                    tap_code(KC_DOWN);
                vertical_arrow_scroll_tick = 0;
            } else if (vertical_arrow_scroll_tick < -TMAG5273_VERT_SCROLL_TICK_SIZE) {
                    tap_code(KC_UP);
                vertical_arrow_scroll_tick = 0;
            }
            /* Do not scroll and arrow at the same time. */
            vertical_delta = 0;
        }

        /* If we're on Windows or Linux, send hi-res scroll events. */
        if (detected_host_os() == OS_WINDOWS || detected_host_os() == OS_LINUX) {
            int16_t vertical_deadzone_distance   = left_handed ? rightwheel_deadzone_distance : leftwheel_deadzone_distance;
            int16_t horizontal_deadzone_distance = left_handed ? leftwheel_deadzone_distance : rightwheel_deadzone_distance;
            
            if (vertical_deadzone_distance > (TMAG5273_WHEEL_DEADZONE - 10) || vertical_deadzone_distance < (-TMAG5273_WHEEL_DEADZONE + 10)) {
                mouse_report.v = -vertical_delta / TMAG5273_VERTICAL_WHEEL_SPEED_DIV;
                }
            if (horizontal_deadzone_distance > (TMAG5273_WHEEL_DEADZONE - 10) || horizontal_deadzone_distance < (-TMAG5273_WHEEL_DEADZONE + 10)) {
                    if( !user_config.horizontal_scroll_arrows ) {
                    mouse_report.h = horizontal_delta / TMAG5273_HORIZONAL_WHEEL_SPEED_DIV;
                    }
                }
        } else {
            /* Certain operating systems, like macOS, don't play well with the
               high-res scrolling implementation; send regular scroll events. */
            vertical_lowres_scroll_tick += vertical_delta;
            horizontal_lowres_scroll_tick += horizontal_delta;

            if (vertical_lowres_scroll_tick > TMAG5273_LOWRES_TICK_SIZE) {
                    mouse_report.v = -1;
                vertical_lowres_scroll_tick = 0;
            } else if (vertical_lowres_scroll_tick < -TMAG5273_LOWRES_TICK_SIZE) {
                    mouse_report.v = 1;
                vertical_lowres_scroll_tick = 0;
                }

            if (horizontal_lowres_scroll_tick > TMAG5273_LOWRES_TICK_SIZE) {
                    if( !user_config.horizontal_scroll_arrows ) {
                        mouse_report.h = 1;
                    }
                horizontal_lowres_scroll_tick = 0;
            } else if (horizontal_lowres_scroll_tick < -TMAG5273_LOWRES_TICK_SIZE) {
                    if( !user_config.horizontal_scroll_arrows ) {
                        mouse_report.h = -1;
                    }
                horizontal_lowres_scroll_tick = 0;
                }
            }

        /* Set scroll data to zero if the corresponding physical knob button is
           currently held down. */
        if( matrix_is_on(0,6) ) {
            if (left_handed) {
                mouse_report.h = 0;
            } else {
                mouse_report.v = 0;
            }
        }
        if( matrix_is_on(0,7) ) {
            if (left_handed) {
                mouse_report.v = 0;
            } else {
                mouse_report.h = 0;
            }
        }
    }

    return mouse_report;
}