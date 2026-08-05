#define DT_DRV_COMPAT zmk_behavior_layer_dance

#include <zephyr/device.h>
#include <drivers/behavior.h>
#include <zephyr/logging/log.h>
#include <zmk/keymap.h>
#include <zmk/behavior.h>
#include <zmk/hid.h>
#include <zmk/keys.h>
#include <zmk/event_manager.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/keycode_state_changed.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

struct behavior_ld_config { uint32_t tapping_term_ms; };

struct pos_state {
    int counter;
    int active_layer;
    bool oneshot;
    bool is_pressed;
    bool chorded;
    bool is_held;
    struct k_work_delayable timer;
};
static struct pos_state states[64];
static uint32_t tap_term_ms;

static void timer_handler(struct k_work *item) {
    struct k_work_delayable *dwork = k_work_delayable_from_work(item);
    struct pos_state *s = CONTAINER_OF(dwork, struct pos_state, timer);
    s->is_held = true;
}

static int ld_pressed(struct zmk_behavior_binding *binding,
                      struct zmk_behavior_binding_event event) {
    if (event.position >= 64) return ZMK_BEHAVIOR_OPAQUE;

    struct pos_state *s = &states[event.position];

    // Alt+key: deactivate the highest active layer, locked or not
    if (zmk_hid_is_pressed(ZMK_HID_USAGE(HID_USAGE_KEY, 0xE2)) ||
        zmk_hid_is_pressed(ZMK_HID_USAGE(HID_USAGE_KEY, 0xE6))) {
        zmk_keymap_layer_index_t highest = zmk_keymap_highest_layer_active();
        zmk_keymap_layer_id_t def = zmk_keymap_layer_default();
        zmk_keymap_layer_id_t hid = zmk_keymap_layer_index_to_id(highest);
        if (hid != def && hid != ZMK_KEYMAP_LAYER_ID_INVAL) {
            zmk_keymap_layer_deactivate(hid, true);
        }
        s->active_layer = 0;
        s->counter = 0;
        return ZMK_BEHAVIOR_OPAQUE;
    }

    // Rule 4: check if another dance key is already held — sibling combo
    for (int i = 0; i < 64; i++) {
        if (states[i].active_layer > 0 && states[i].is_pressed) {
            zmk_keymap_layer_toggle(states[i].active_layer, true);
            states[i].active_layer = 0;
            states[i].counter = 0;
            return ZMK_BEHAVIOR_OPAQUE;
        }
    }

    s->is_pressed = true;
    s->is_held = false;

    k_work_cancel_delayable(&s->timer);

    s->counter++;
    int layer = s->counter;
    if (layer < 1 || layer >= ZMK_KEYMAP_LAYERS_LEN) layer = 1;

    if (s->active_layer > 0 && s->active_layer != layer) {
        zmk_keymap_layer_deactivate(s->active_layer, false);
    }
    s->active_layer = layer;
    s->oneshot = false;
    s->chorded = false;
    k_work_schedule(&s->timer, K_MSEC(tap_term_ms));
    return zmk_keymap_layer_activate(layer, false);
}

static int ld_released(struct zmk_behavior_binding *binding,
                       struct zmk_behavior_binding_event event) {
    if (event.position >= 64) return ZMK_BEHAVIOR_OPAQUE;

    struct pos_state *s = &states[event.position];
    s->is_pressed = false;

    if (s->chorded) {
        // Chord mode: release immediately deactivates
        if (s->active_layer > 0) {
            zmk_keymap_layer_deactivate(s->active_layer, false);
        }
        s->active_layer = 0;
        s->counter = 0;
        s->oneshot = false;
    } else if (s->is_held) {
        // Held past tapping-term: momentary — deactivate immediately
        if (s->active_layer > 0) {
            zmk_keymap_layer_deactivate(s->active_layer, false);
        }
        s->active_layer = 0;
        s->counter = 0;
    } else if (s->active_layer > 0) {
        // Released within tapping-term: oneshot
        s->oneshot = true;
    }
    return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api layer_dance_api = {
    .binding_pressed = ld_pressed,
    .binding_released = ld_released,
};

// Hold detection: other key pressed while dance key held
static int ld_pos_listener(const zmk_event_t *eh);
ZMK_LISTENER(behavior_layer_dance_pos, ld_pos_listener);
ZMK_SUBSCRIPTION(behavior_layer_dance_pos, zmk_position_state_changed);

static int ld_pos_listener(const zmk_event_t *eh) {
    struct zmk_position_state_changed *ev = as_zmk_position_state_changed(eh);
    if (ev == NULL || !ev->state) return ZMK_EV_EVENT_BUBBLE;

    for (int i = 0; i < 64; i++) {
        struct pos_state *s = &states[i];
        if ((uint32_t)i == ev->position) continue;
        if (s->active_layer == 0) continue;
        if (s->is_pressed) {
            s->chorded = true;
            k_work_cancel_delayable(&s->timer);
        }
    }
    return ZMK_EV_EVENT_BUBBLE;
}

// Oneshot consumption: actual keycode sent ? deactivate
static int ld_kc_listener(const zmk_event_t *eh);
ZMK_LISTENER(behavior_layer_dance_kc, ld_kc_listener);
ZMK_SUBSCRIPTION(behavior_layer_dance_kc, zmk_keycode_state_changed);

static int ld_kc_listener(const zmk_event_t *eh) {
    struct zmk_keycode_state_changed *ev = as_zmk_keycode_state_changed(eh);
    if (ev == NULL || !ev->state) return ZMK_EV_EVENT_BUBBLE;
    // Don"t deactivate on modifiers
    if (is_mod(ev->usage_page, ev->keycode)) return ZMK_EV_EVENT_BUBBLE;

    for (int i = 0; i < 64; i++) {
        struct pos_state *s = &states[i];
        if (s->oneshot && s->active_layer > 0) {
            zmk_keymap_layer_deactivate(s->active_layer, false);
            s->active_layer = 0;
            s->counter = 0;
            s->oneshot = false;
        }
    }
    return ZMK_EV_EVENT_BUBBLE;
}

#define LD_INST(n)                                                                      \
    static const struct behavior_ld_config ld_config_##n = {                             \
        .tapping_term_ms = DT_INST_PROP(n, tapping_term_ms),                             \
    };                                                                                   \
    static int ld_init_##n(const struct device *dev) {                                   \
        const struct behavior_ld_config *cfg = dev->config;                              \
        tap_term_ms = cfg->tapping_term_ms;                                              \
        for (int i = 0; i < 64; i++)                                                     \
            k_work_init_delayable(&states[i].timer, timer_handler);                      \
        return 0;                                                                        \
    }                                                                                    \
    BEHAVIOR_DT_INST_DEFINE(n, ld_init_##n, NULL, NULL, &ld_config_##n, POST_KERNEL,    \
                            CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &layer_dance_api);

DT_INST_FOREACH_STATUS_OKAY(LD_INST)

#endif
