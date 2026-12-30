/* Custom keycodes for the default keymap.
 *
 * The keyboard-level Ploopy keycodes occupy QK_KB_0 (DPI_CONFIG) and QK_KB_1
 * (DRAG_SCROLL), so these start at QK_KB_2. VIA labels the QK_KB range as
 * CUSTOM(0), CUSTOM(1), ... from the position in via-design.json's
 * "customKeycodes" array. Keep this order in step with via-design.json:
 * entries 0 and 1 are the ploopyco keyboard-level codes and entries 2..24 are
 * the codes below. Keep related codes grouped.
 */

#pragma once

enum my_keycodes {
    /* Scrolling options. */
    PKC_TGL_VERT_SCRL = QK_KB_2,
    PKC_TGL_HORIZ_SCRL,
    PKC_ENC_DEFAULT,
    PKC_ACCEL_SCROLL_UP,
    PKC_ACCEL_SCROLL_DOWN,
    PKC_DRAG_SCROLL,
    PKC_TGL_DRAG_SCRL,
    /* LED brightness. */
    PKC_ADJUST_LED_BRIGHTNESS,
    PKC_LED_BRIGHTNESS_UP,
    PKC_LED_BRIGHTNESS_DOWN,
    /* Gestures. */
    PKC_GESTURE_E,
    PKC_GESTURE_SE,
    PKC_GESTURE_S,
    PKC_GESTURE_SW,
    PKC_GESTURE_W,
    PKC_GESTURE_NW,
    PKC_GESTURE_N,
    PKC_GESTURE_NE,
    /* Handedness / DPI / window management. */
    PKC_TGL_MIRROR,
    PKC_BLINKY_DPI_CONFIG,
    PKC_WIN_LEFT,
    PKC_WIN_RIGHT,
    PKC_WIN_MAXIMIZE,
};
