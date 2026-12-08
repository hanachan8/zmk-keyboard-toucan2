/*
 * Tap-and-drag for the Toucan2 trackpad.
 *
 * Tap, then touch again within window-ms and keep the finger down:
 * the left button is held until the finger lifts (drag / select).
 * If the second touch is just a short tap, it becomes press + release,
 * so a double tap still works as a double click.
 *
 * Must be placed before is_touching_processor in the listener, because it
 * turns the second touch (INPUT_BTN_TOUCH) into the left button (INPUT_BTN_0).
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <drivers/input_processor.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>

#define DT_DRV_COMPAT zmk_input_processor_tap_drag

#ifndef CONFIG_ZMK_INPUT_PROCESSOR_INIT_PRIORITY
#define CONFIG_ZMK_INPUT_PROCESSOR_INIT_PRIORITY 50
#endif

/* A driver tap is reported as press + release back to back. */
#define TAP_CLICK_MAX_MS 50

struct tap_drag_config {
    uint16_t window_ms;   /* max gap between first tap and second touch */
    uint16_t suppress_ms; /* ignore driver clicks right after a drag ends */
};

struct tap_drag_data {
    int64_t last_tap_ms;
    int64_t btn_press_ms;
    int64_t drag_end_ms;
    bool dragging;
};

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
            if (!data->dragging && data->last_tap_ms != 0 &&
                now - data->last_tap_ms <= cfg->window_ms) {
                data->dragging = true;
                data->last_tap_ms = 0;
                event->code = INPUT_BTN_0; /* press left button */
                event->value = 1;
            }
        } else if (data->dragging) {
            data->dragging = false;
            data->drag_end_ms = now;
            event->code = INPUT_BTN_0; /* release left button */
            event->value = 0;
        }
        return ZMK_INPUT_PROC_CONTINUE;
    }

    if (event->code == INPUT_BTN_0) {
        /* While dragging (and just after), the button is ours: drop the
         * driver's own tap / press-and-hold clicks. */
        if (data->dragging) {
            return ZMK_INPUT_PROC_STOP;
        }
        if (data->drag_end_ms != 0 && now - data->drag_end_ms <= cfg->suppress_ms) {
            return ZMK_INPUT_PROC_STOP;
        }
        if (event->value) {
            data->btn_press_ms = now;
        } else if (now - data->btn_press_ms <= TAP_CLICK_MAX_MS) {
            data->last_tap_ms = now; /* a tap click just finished */
        } else {
            data->last_tap_ms = 0; /* end of a long press, not a tap */
        }
    }

    return ZMK_INPUT_PROC_CONTINUE;
}

static const struct zmk_input_processor_driver_api tap_drag_api = {
    .handle_event = tap_drag_handle_event,
};

#define TAP_DRAG_INST(inst)                                                    \
    static struct tap_drag_data tap_drag_data_##inst = {0};                   \
    static const struct tap_drag_config tap_drag_config_##inst = {            \
        .window_ms = DT_INST_PROP(inst, window_ms),                           \
        .suppress_ms = DT_INST_PROP(inst, suppress_ms),                       \
    };                                                                         \
    DEVICE_DT_INST_DEFINE(inst, NULL, NULL, &tap_drag_data_##inst,            \
                          &tap_drag_config_##inst, POST_KERNEL,               \
                          CONFIG_ZMK_INPUT_PROCESSOR_INIT_PRIORITY,           \
                          &tap_drag_api);

DT_INST_FOREACH_STATUS_OKAY(TAP_DRAG_INST)
