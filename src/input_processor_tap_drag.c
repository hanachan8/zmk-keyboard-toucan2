/*
 * Tap-and-drag for the Toucan2 trackpad (works like a laptop touchpad).
 *
 * - Tap: the click is held back for window-ms. If the finger does not touch
 *   again, the click is sent then (so a single tap click is slightly late).
 * - Tap, then touch again within window-ms and keep the finger down:
 *   only the left button press is sent (no click before it), held until
 *   the finger lifts. Works for file drag and drop.
 * - Quick double tap: click + click = double click.
 *
 * Events come from the right half over BLE, so their timing is loose:
 * a tap click is told apart from press-and-hold by whether the finger was
 * on the pad, and the first tap's click may even arrive after the second
 * touch started; both orders are handled.
 *
 * The button is pressed/released through a behavior binding
 * (bindings = <&mkp LCLK>), so INPUT_BTN_TOUCH still reaches
 * is_touching_processor unchanged. Place it before is_touching_processor.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <drivers/input_processor.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(tap_drag, CONFIG_ZMK_LOG_LEVEL);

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
    const struct device *dev;
    struct k_work_delayable click_work; /* sends a held-back tap click */
    uint8_t input_device_index;
    bool pending_click;     /* a tap click is being held back */
    bool touching;          /* finger on the pad (from INPUT_BTN_TOUCH) */
    int64_t touch_down_ms;  /* when the current/last touch started */
    int64_t touch_up_ms;    /* when the last touch ended */
    bool tap_press_passed;  /* driver tap press seen, release pending */
    bool dragging;          /* we hold the left button */
    int64_t drag_start_ms;
    int64_t drag_end_ms;
    bool suppress_after;    /* drop driver clicks just after the drag */
    bool pass_next_tap;     /* after a double tap, send the 2nd click at once */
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
static void invoke_button(const struct tap_drag_config *cfg, uint8_t input_device_index,
                          bool pressed) {
    struct zmk_behavior_binding_event ev = {
        .position = ZMK_VIRTUAL_KEY_POSITION_BEHAVIOR_INPUT_PROCESSOR(
            input_device_index, TAP_DRAG_PROCESSOR_INDEX),
        .timestamp = k_uptime_get(),
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
        .source = ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL,
#endif
    };
    zmk_behavior_invoke_binding(cfg->binding, ev, pressed);
}

static void click_work_cb(struct k_work *work) {
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct tap_drag_data *data = CONTAINER_OF(dwork, struct tap_drag_data, click_work);
    const struct tap_drag_config *cfg = data->dev->config;

    if (!data->pending_click) {
        return;
    }
    data->pending_click = false;
    invoke_button(cfg, data->input_device_index, true);
    invoke_button(cfg, data->input_device_index, false);
}

static void start_drag(const struct tap_drag_config *cfg, struct tap_drag_data *data,
                       int64_t start_ms) {
    data->pending_click = false;
    k_work_cancel_delayable(&data->click_work);
    data->dragging = true;
    data->drag_start_ms = start_ms;
    invoke_button(cfg, data->input_device_index, true);
}

static int tap_drag_handle_event(const struct device *dev, struct input_event *event,
                                 uint32_t param1, uint32_t param2,
                                 struct zmk_input_processor_state *state) {
    const struct tap_drag_config *cfg = dev->config;
    struct tap_drag_data *data = dev->data;

    if (event->type != INPUT_EV_KEY) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    data->input_device_index = state->input_device_index;
    int64_t now = k_uptime_get();

    if (event->code == INPUT_BTN_TOUCH) {
        /* Debug trace: did the right half's touch up/down reach the left? */
        LOG_INF("left got touch %s", event->value ? "down" : "up");
        if (event->value) {
            data->touching = true;
            data->touch_down_ms = now;
            if (!data->dragging && data->pending_click) {
                /* Tap, then touch again: drop the held-back click, hold the button. */
                start_drag(cfg, data, now);
            }
        } else {
            data->touching = false;
            data->touch_up_ms = now;
            if (data->dragging) {
                data->dragging = false;
                data->drag_end_ms = now;
                invoke_button(cfg, data->input_device_index, false);
                /* A short second touch is a double tap: let the driver's
                 * second click through to make a double click. */
                data->suppress_after = now - data->drag_start_ms > cfg->window_ms;
                data->pass_next_tap = !data->suppress_after;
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

    if (data->pass_next_tap && !data->touching && now - data->drag_end_ms <= cfg->window_ms) {
        /* Second click of a double tap: send it right away. */
        if (!event->value) {
            data->pass_next_tap = false;
        }
        return ZMK_INPUT_PROC_CONTINUE;
    }
    data->pass_next_tap = false;

    if (event->value) {
        if (data->touching) {
            if (now - data->touch_down_ms <= cfg->window_ms && data->touch_up_ms != 0 &&
                data->touch_down_ms - data->touch_up_ms <= cfg->window_ms) {
                /* The first tap's click arrived after the second touch. */
                start_drag(cfg, data, data->touch_down_ms);
                return ZMK_INPUT_PROC_STOP;
            }
            data->tap_press_passed = false; /* press-and-hold: pass through */
            return ZMK_INPUT_PROC_CONTINUE;
        }
        /* Tap click (finger already up): hold it back. */
        data->tap_press_passed = true;
        return ZMK_INPUT_PROC_STOP;
    }

    /* release */
    if (data->tap_press_passed) {
        data->tap_press_passed = false;
        data->pending_click = true;
        k_work_reschedule(&data->click_work, K_MSEC(cfg->window_ms));
        return ZMK_INPUT_PROC_STOP;
    }
    return ZMK_INPUT_PROC_CONTINUE;
}

static int tap_drag_init(const struct device *dev) {
    struct tap_drag_data *data = dev->data;
    data->dev = dev;
    k_work_init_delayable(&data->click_work, click_work_cb);
    return 0;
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
    DEVICE_DT_INST_DEFINE(inst, tap_drag_init, NULL, &tap_drag_data_##inst,            \
                          &tap_drag_config_##inst, POST_KERNEL,               \
                          CONFIG_ZMK_INPUT_PROCESSOR_INIT_PRIORITY,           \
                          &tap_drag_api);

DT_INST_FOREACH_STATUS_OKAY(TAP_DRAG_INST)
