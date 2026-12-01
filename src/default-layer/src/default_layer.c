/* SPDX-License-Identifier: MIT
 * Torabo-tsuki ZMK v0.3 per-endpoint base-layer adapter.
 * Uses the cormoran.default_layer Studio protocol; no OS auto-detection.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/settings/settings.h>
#include <zmk/endpoints.h>
#include <zmk/event_manager.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/keymap.h>
#include <cormoran/default-layer/default_layer.h>
#include <cormoran/os-detection/os_detection.h>

static int32_t os_layers[ZMK_DEFAULT_LAYER_OS_COUNT] = {
    [0 ... ZMK_DEFAULT_LAYER_OS_COUNT - 1] = ZMK_DEFAULT_LAYER_UNSET
};
static int32_t usb_layer = ZMK_DEFAULT_LAYER_UNSET;
static int32_t ble_layers[ZMK_BLE_PROFILE_COUNT] = {
    [0 ... ZMK_BLE_PROFILE_COUNT - 1] = ZMK_DEFAULT_LAYER_UNSET
};

static bool valid_layer(int32_t value) {
    return value == ZMK_DEFAULT_LAYER_UNSET ||
           (value >= 0 && value < ZMK_KEYMAP_LAYERS_LEN);
}

static int32_t *mapping(uint8_t index) {
#if IS_ENABLED(CONFIG_ZMK_USB)
    if (index == 0) { return &usb_layer; }
#endif
    int profile = (int)index - ZMK_ENDPOINT_USB_COUNT;
    if (profile < 0 || profile >= ZMK_BLE_PROFILE_COUNT) { return NULL; }
    return &ble_layers[profile];
}

int32_t zmk_default_layer_get_endpoint(uint8_t index) {
    int32_t *value = mapping(index);
    return value ? *value : ZMK_DEFAULT_LAYER_UNSET;
}
int32_t zmk_default_layer_get_os(uint8_t os) {
    return os < ZMK_DEFAULT_LAYER_OS_COUNT ? os_layers[os] : ZMK_DEFAULT_LAYER_UNSET;
}
int zmk_default_layer_set_os(uint8_t os, int32_t value, const char *command) {
    if (os >= ZMK_DEFAULT_LAYER_OS_COUNT || !valid_layer(value)) { return -EINVAL; }
    char key[20];
    snprintf(key,sizeof(key),"tdl/os/%u",os);
    int rc=settings_save_one(key,&value,sizeof(value));
    if (rc != 0) { return rc; }
    os_layers[os]=value;
    zmk_default_layer_resolve_and_apply("os-rpc");
    return 0;
}
int32_t zmk_default_layer_resolve_current(void) {
    int index = zmk_endpoint_instance_to_index(zmk_endpoints_selected());
    int32_t value = zmk_default_layer_get_endpoint(index);
    if (value == ZMK_DEFAULT_LAYER_OS_DETECTION) {
        value = zmk_default_layer_get_os(zmk_os_detection_current());
    }
    return value == ZMK_DEFAULT_LAYER_UNSET ? 0 : value;
}

static int32_t last_applied_layer;
void zmk_default_layer_resolve_and_apply(const char *reason) {
    int32_t layer = zmk_default_layer_resolve_current();
    if (last_applied_layer != 0 && last_applied_layer != layer) {
        zmk_keymap_layer_deactivate(zmk_keymap_layer_index_to_id(last_applied_layer));
    }
    last_applied_layer=layer;
    /* Clear the original OS base layers; Leave held function/scroll/unlock
     * layers alone. Layer zero always remains ZMK's fallback layer. */
    const uint8_t bases[] = {3, 6};
    for (int i = 0; i < ARRAY_SIZE(bases); i++) {
        if (bases[i] < ZMK_KEYMAP_LAYERS_LEN && bases[i] != layer) {
            zmk_keymap_layer_deactivate(zmk_keymap_layer_index_to_id(bases[i]));
        }
    }
    if (layer != 0) {
        zmk_keymap_layer_activate(zmk_keymap_layer_index_to_id(layer));
    }
}
static void apply_work_handler(struct k_work *work) {
    zmk_default_layer_resolve_and_apply("settings");
}
K_WORK_DEFINE(torabo_default_layer_apply_work, apply_work_handler);

int zmk_default_layer_set_endpoint(uint8_t index, int32_t value, const char *command) {
    int32_t *entry = mapping(index);
    if (!entry || (!valid_layer(value) && value != ZMK_DEFAULT_LAYER_OS_DETECTION)) { return -EINVAL; }
    char key[24];
#if IS_ENABLED(CONFIG_ZMK_USB)
    if (index == 0) { snprintf(key, sizeof(key), "tdl/usb"); }
    else
#endif
    { snprintf(key, sizeof(key), "tdl/ble/%u", index - ZMK_ENDPOINT_USB_COUNT); }
    /* Persist by stable transport/profile keys, not core endpoint indices. */
    int rc = settings_save_one(key, &value, sizeof(value));
    if (rc != 0) { return rc; }
    *entry = value;
    zmk_default_layer_resolve_and_apply("rpc");
    return 0;
}

static int tdl_settings_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg) {
    int32_t *entry = NULL;
    if (!strcmp(name, "usb")) { entry = &usb_layer; }
    else if (!strncmp(name,"os/",3)) {
        char *end;
        long os=strtol(name+3,&end,10);
        if (end == name+3 || *end || os < 0 || os >= ZMK_DEFAULT_LAYER_OS_COUNT) {
            return -EINVAL;
        }
        entry=&os_layers[os];
    }
    else if (!strncmp(name, "ble/", 4)) {
        char *end;
        long profile = strtol(name + 4, &end, 10);
        if (end == name + 4 || *end || profile < 0 || profile >= ZMK_BLE_PROFILE_COUNT) {
            return -ENOENT;
        }
        entry = &ble_layers[profile];
    }
    if (!entry) { return -ENOENT; }
    if (len != sizeof(int32_t)) { return -EINVAL; }
    int32_t value;
    int rc = read_cb(cb_arg, &value, sizeof(value));
    if (rc < 0) { return rc; }
    if (rc != sizeof(value) || (!valid_layer(value) &&
        (value != ZMK_DEFAULT_LAYER_OS_DETECTION || !strncmp(name,"os/",3)))) { return -EINVAL; }
    *entry = value;
    return 0;
}
static int tdl_settings_commit(void) {
    k_work_submit(&torabo_default_layer_apply_work);
    return 0;
}
SETTINGS_STATIC_HANDLER_DEFINE(torabo_default_layer, "tdl", NULL,
                              tdl_settings_set, tdl_settings_commit, NULL);
static int tdl_endpoint_listener(const zmk_event_t *event) {
    if (as_zmk_endpoint_changed(event) || as_zmk_os_changed(event)) {
        zmk_default_layer_resolve_and_apply("endpoint");
    }
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(torabo_default_layer, tdl_endpoint_listener);
ZMK_SUBSCRIPTION(torabo_default_layer, zmk_endpoint_changed);

ZMK_SUBSCRIPTION(torabo_default_layer, zmk_os_changed);
