/* SPDX-License-Identifier: MIT
 * v0.3 persistence adapter for the upstream OS-detection module.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zmk/ble.h>
#include "os_detection_internal.h"
static enum zmk_os overrides[ZMK_BLE_PROFILE_COUNT];
enum zmk_os zmk_os_detection_settings_get_override(uint8_t index) {
    return index < ZMK_BLE_PROFILE_COUNT ? overrides[index] : ZMK_OS_UNKNOWN;
}
int zmk_os_detection_settings_set_override(uint8_t index, enum zmk_os os) {
    if (index >= ZMK_BLE_PROFILE_COUNT || os < ZMK_OS_UNKNOWN || os > ZMK_OS_ANDROID) {
        return -EINVAL;
    }
    char key[20];
    snprintf(key, sizeof(key), "tos/o/%u", index);
    uint8_t value = os;
    int rc = settings_save_one(key, &value, sizeof(value));
    if (rc == 0) { overrides[index] = os; }
    return rc;
}
/* Detection is refreshed on every connection; do not write a guess to flash. */
enum zmk_os zmk_os_detection_settings_get_detected_cache(uint8_t index) {
    return ZMK_OS_UNKNOWN;
}
int zmk_os_detection_settings_set_detected_cache(uint8_t index, enum zmk_os os) { return 0; }
static int tos_set(const char *name, size_t len, settings_read_cb read_cb, void *arg) {
    if (strncmp(name,"o/",2) || len != 1) { return -ENOENT; }
    char *end;
    long index=strtol(name+2,&end,10);
    if (end == name+2 || *end || index < 0 || index >= ZMK_BLE_PROFILE_COUNT) { return -EINVAL; }
    uint8_t value;
    int rc=read_cb(arg,&value,sizeof(value));
    if (rc < 0) { return rc; }
    if (rc != 1 || value > ZMK_OS_ANDROID) { return -EINVAL; }
    overrides[index]=value;
    return 0;
}
static void tos_apply(struct k_work *work) {
    raise_zmk_os_changed((struct zmk_os_changed){.os=zmk_os_detection_current()});
}
K_WORK_DEFINE(tos_apply_work,tos_apply);
static int tos_commit(void) { k_work_submit(&tos_apply_work); return 0; }
SETTINGS_STATIC_HANDLER_DEFINE(torabo_os,"tos",NULL,tos_set,tos_commit,NULL);
