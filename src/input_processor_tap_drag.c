/*
 * Tap-and-drag for the Toucan2 trackpad.
 *
 * Tap, then touch again within window-ms and keep the finger down:
 * the left button is held until the finger lifts (drag / select).
 * If the second touch is just a short tap, it becomes press + release,
 * so a double tap still works as a double click.
 *
 * The held button is pressed/released through a behavior binding
 * (bindings = <&mkp LCLK>), so INPUT_BTN_TOUCH still reaches
 * is_touching_processor unchanged. Place it before is_touching_processor.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <drivers/input_processor.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>

#include <zmk/keymap.h>
#include <zmk/behavior.h>
#include <zmk/virtual_key_position.h>

#define DT_DRV_COMPAT zmk_input_processor_tap_drag

#ifndef CONFIG_ZMK_INPUT_PROCESSOR_INIT_PRIORITY
#define CONFIG_ZMK_INPUT_PROCESSOR_INIT_PRIORITY 50
#endif

/* Virtual key position slot for the behavior invocation. */
#define TAP_DRAG_PROCESSOR_INDEX 16

struct tap_drag_config {
    const struct zmk_behavior_binding *binding;
    uint16_t window_ms;   /* max gap between first tap and second touch */
    uint16_t suppress_ms; /* ignore driver clicks right after a drag ends */
};

struct tap_drag_data {
    bool touching;          /* finger on the pad (from INPUT_BTN_TOUCH) */
    int64_t touch_down_ms;  /* when the current/last touch started */
    int64_t touch_up_ms;    /* when the last touch ended */
    int64_t last_tap_ms;    /* when the last tap click finished */
    bool tap_press_passed;  /* driver tap press seen, release pending */
    bool dragging;          /* we hold the left button */
    bool late_mode;         /* drag started from a late tap click */
    int64_t drag_start_ms;
    int64_t drag_end_ms;
    bool suppress_after;    /* drop driver clicks just after the drag */
};

/*
 * Events come from the right half over BLE, so timing between them is not
 * exact. A tap click is told apart from press-and-hold by whether the
 * finger was still on the pad when the click arrived.
 *
 * Order A: tap click arrives before the second touch.
 *   second touch within window -> press; finger up -> release.
 * Order B: the first tap's click arrives after the second touch started.
 *   pass its press, hold back its release -> button stays down;
 *   finger up -> release.
 */
static void hold_button(const struct tap_drag_config *cfg,
                        struct zmk_input_processor_state *state, bool pressed) {
    struct zmk_behavior_binding_event ev = {
        .position = ZMK_VIRTUAL_KEY_POSITION_BEHAVIOR_INPUT_PROCESSOR(
            state->input_device_index, TAP_DRAG_PROCESSOR_INDEX),
        .timestamp = k_uptime_get(),
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
        .source = ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL,
#endif
    };
    zmk_behavior_invoke_binding(cfg->binding, ev, pressed);
}

static int tap_drag_handle_event(const struct device *dev, struct input_event *event,
                                 uint32_t param1, uint32_t param2,
                                 struct zmk_input_processor_state *state) {
    const struct tap_drag_config *cfg = dev->config;
    struct tap_drag_data *data = dev->data;

    if (event->type != INPUT_EV_KEY) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    int64_t now = k_uptime_get();

    if (event->code == INPUT_BTN_TOUCH) {
        if (event->value) {
            data->touching = true;
            data->touch_down_ms = now;
            if (!data->dragging && data->last_tap_ms != 0 &&
                now - data->last_tap_ms <= cfg->window_ms) {
                /* Order A: the first tap's click already arrived. */
                data->dragging = true;
                data->late_mode = false;
                data->drag_start_ms = now;
                data->last_tap_ms = 0;
                hold_button(cfg, state, true);
            }
        } else {
            data->touching = false;
            data->touch_up_ms = now;
            if (data->dragging) {
                data->dragging = false;
                data->drag_end_ms = now;
                /* Order B with a short second touch is a double tap: the
                 * driver's second click must pass to make a double click. */
                data->suppress_after = !(data->late_mode &&
                                         now - data->drag_start_ms <= cfg->window_ms);
                hold_button(cfg, state, false);
            }
        }
        return ZMK_INPUT_PROC_CONTINUE; /* is_touching_processor still sees it */
    }

    if (event->code != INPUT_BTN_0) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    if (data->dragging) {
        return ZMK_INPUT_PROC_STOP; /* the button is ours while dragging */
    }

    if (data->suppress_after && now - data->drag_end_ms <= cfg->suppress_ms) {
        return ZMK_INPUT_PROC_STOP;
    }

    if (event->value) {
        if (data->touching && now - data->touch_down_ms <= cfg->window_ms &&
            data->touch_up_ms != 0 &&
            data->touch_down_ms - data->touch_up_ms <= cfg->window_ms) {
            /* Order B: late click from the first tap while the finger is
             * down again. Hold the button until the finger lifts. */
            data->dragging = true;
            data->late_mode = true;
            data->drag_start_ms = data->touch_down_ms;
            data->last_tap_ms = 0;
            hold_button(cfg, state, true);
            return ZMK_INPUT_PROC_STOP;
        }
        data->tap_press_passed = !data->touching; /* tap clicks come after lift */
    } else {
        data->last_tap_ms = data->tap_press_passed ? now : 0;
        data->tap_press_passed = false;
    }

    return ZMK_INPUT_PROC_CONTINUE;
}

static const struct zmk_input_processor_driver_api tap_drag_api = {
    .handle_event = tap_drag_handle_event,
};

#define TAP_DRAG_INST(inst)                                                    \
    static struct tap_drag_data tap_drag_data_##inst = {0};                   \
    static const struct zmk_behavior_binding tap_drag_binding_##inst =        \
        ZMK_KEYMAP_EXTRACT_BINDING(0, DT_DRV_INST(inst));                     \
    static const struct tap_drag_config tap_drag_config_##inst = {            \
        .binding = &tap_drag_binding_##inst,                                  \
        .window_ms = DT_INST_PROP(inst, window_ms),                           \
        .suppress_ms = DT_INST_PROP(inst, suppress_ms),                       \
    };                                                                         \
    DEVICE_DT_INST_DEFINE(inst, NULL, NULL, &tap_drag_data_##inst,            \
                          &tap_drag_config_##inst, POST_KERNEL,               \
                          CONFIG_ZMK_INPUT_PROCESSOR_INIT_PRIORITY,           \
                          &tap_drag_api);

DT_INST_FOREACH_STATUS_OKAY(TAP_DRAG_INST)
