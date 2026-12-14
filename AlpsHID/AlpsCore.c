/* ALPS HID driver core. See AlpsCore.h. Plain C11, no IOKit: everything platform specific goes through
 * struct alps_core_ops. Adapted from VoodooI2CHID's Multitouch Event Driver and Precision Touchpad Event
 * Driver and the Linux hid-alps driver. */

#include "AlpsCore.h"

#include <string.h>

/* ---- helpers ---- */

static void alps_log(struct alps_core* core, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void alps_log(struct alps_core* core, const char* fmt, ...) {
    if (!core->ops.log)
        return;
    va_list args;
    va_start(args, fmt);
    core->ops.log(core->ops.ctx, fmt, args);
    va_end(args);
}

static void alps_lock(struct alps_core* core) {
    if (core->ops.lock)
        core->ops.lock(core->ops.ctx);
}

static void alps_unlock(struct alps_core* core) {
    if (core->ops.unlock)
        core->ops.unlock(core->ops.ctx);
}

static void set_ready(struct alps_core* core, bool value) {
    __atomic_store_n(&core->ready, value, __ATOMIC_RELEASE);
}

bool alps_core_is_ready(const struct alps_core* core) {
    return __atomic_load_n(&core->ready, __ATOMIC_ACQUIRE);
}

bool alps_vendor_supported(uint32_t vendor) {
    return vendor == ALPS_VENDOR || vendor == CIRQUE_VENDOR;
}

enum alps_dev_type alps_dev_type_for_product(uint32_t product) {
    switch (product) {
        case HID_PRODUCT_ID_T4_USB:
        case HID_PRODUCT_ID_T4_USB_2:
        case HID_PRODUCT_ID_T4_USB_3:
        case HID_PRODUCT_ID_T4_USB_4:
        case HID_PRODUCT_ID_G1:
        case HID_PRODUCT_ID_T4_BTNLESS:
            return ALPS_DEV_T4;
        case HID_PRODUCT_ID_U1:
        case HID_PRODUCT_ID_U1_OLDMAN:
        case HID_PRODUCT_ID_U1_UNICORN_LEGACY:
        case HID_PRODUCT_ID_U1_DUAL:
        case HID_PRODUCT_ID_U1_DUAL_PTP:
        case HID_PRODUCT_ID_U1_PTP_1:
        case HID_PRODUCT_ID_U1_PTP_2:
        case HID_PRODUCT_ID_U1_DUAL_3BTN_PTP:
        case HID_PRODUCT_ID_U1_1222:
            return ALPS_DEV_U1;
        default:
            return ALPS_DEV_UNSUPPORTED;
    }
}

void alps_core_init(struct alps_core* core, const struct alps_core_ops* ops) {
    memset(core, 0, sizeof(*core));
    core->ops = *ops;
    core->dev_type = ALPS_DEV_U1;
    core->power_state = ALPS_ACTION_INITIAL_START;
    core->t4_y_min = T4_COUNT_PER_ELECTRODE;
    core->previous_thumb = -1;
    core->lid_state = ALPS_LID_UNKNOWN;
}

/* ---- feature report exchange ---- */

/* Writes the request (and for a read fetches and validates the reply into bytes). The order matters:
 * the reply area is cleared before it is requested, so an empty or short reply cannot be mistaken for
 * stale data, and only the bytes the transport proved to have written are used. */
static int alps_exchange_feature(struct alps_core* core, uint8_t id, uint8_t* bytes, size_t size, bool read) {
    if (!core->has_interface || !bytes || !size)
        return ALPS_E_BADARG;

    int ret = core->ops.feature_begin(core->ops.ctx, size);
    if (ret != ALPS_OK)
        return ret;
    uint8_t* data = core->ops.feature_data(core->ops.ctx);
    if (!data)
        return ALPS_E_GENERIC;
    memcpy(data, bytes, size);
    ret = core->ops.feature_send(core->ops.ctx, id);
    if (ret != ALPS_OK || !read)
        return ret;

    core->ops.feature_begin_reply(core->ops.ctx, size);
    ret = core->ops.feature_receive(core->ops.ctx, id);
    if (ret != ALPS_OK)
        return ret;
    /* Some transports leave the descriptor length at capacity: coverage tells what was really written */
    const unsigned needed = alps_reply_length(id);
    /* Fetch the bytes again: the platform may have replaced its buffer while preparing the reply */
    data = core->ops.feature_data(core->ops.ctx);
    if (!data)
        return ALPS_E_GENERIC;
    if (needed > size || !core->ops.feature_covers(core->ops.ctx, needed) || data[0] != id)
        return ALPS_E_IO;
    memcpy(bytes, data, needed);
    return ALPS_OK;
}

/* ---- register I/O ---- */

static int u1_read_write_register(struct alps_core* core, uint32_t address, uint8_t* read_val, uint8_t write_val, bool read_flag) {
    if (!core->has_interface || (read_flag && !read_val))
        return ALPS_E_BADARG;

    uint8_t input[U1_FEATURE_REPORT_LEN];
    alps_build_u1_request(address, read_flag, write_val, input);

    int ret = alps_exchange_feature(core, U1_FEATURE_REPORT_ID, input, sizeof(input), read_flag);
    if (ret == ALPS_OK && read_flag)
        *read_val = input[6];
    return ret;
}

static int t4_read_write_register(struct alps_core* core, uint32_t address, uint8_t* read_val, uint8_t write_val, bool read_flag) {
    if (!core->has_interface || (read_flag && !read_val))
        return ALPS_E_BADARG;

    uint8_t input[T4_FEATURE_REPORT_LEN];
    alps_build_t4_request(address, read_flag, write_val, input);

    int ret = alps_exchange_feature(core, T4_FEATURE_REPORT_ID, input, sizeof(input), read_flag);
    if (ret != ALPS_OK || !read_flag)
        return ret;

    if (!alps_parse_t4_reply(input, address, read_val)) {
        alps_log(core, "invalid T4 reply for register %x\n", (unsigned)address);
        return ALPS_E_IO;
    }
    return ALPS_OK;
}

/* ---- device setup ---- */

struct alps_dev {
    uint8_t has_sp;
    uint8_t sp_btn_info;
    uint32_t x_active_len_mm;
    uint32_t y_active_len_mm;
    uint32_t x_max;
    uint32_t y_max;
    uint32_t x_min;
    uint32_t y_min;
    uint32_t btn_cnt;
    uint32_t sp_btn_cnt;
};

static bool t4_device_init(struct alps_core* core) {
    set_ready(core, false);

    uint8_t tmp = 0;
    struct alps_dev pri_data;
    memset(&pri_data, 0, sizeof(pri_data));
    int ret = ALPS_OK;

    /* has_interface is cleared on stop; this is also called from the wake-up path */
    if (!core->has_interface) {
        alps_log(core, "HID interface not found\n");
        return false;
    }
    if (!core->geometry_valid) {
        const bool buttonless = core->product_id == HID_PRODUCT_ID_T4_BTNLESS;
        if (buttonless) {
            ret = t4_read_write_register(core, T4_PRM_ID_CONFIG_3, &tmp, 0, true);
            if (ret != ALPS_OK) {
                alps_log(core, "failed T4_PRM_ID_CONFIG_3 (%d)\n", ret);
                goto exit;
            }
        }

        struct alps_geometry g;
        alps_t4_geometry(buttonless, tmp, &g);
        pri_data.x_max = g.xMax;
        pri_data.x_min = g.xMin;
        pri_data.y_max = g.yMax;
        pri_data.y_min = g.yMin;
        pri_data.x_active_len_mm = g.xActiveLenMm;
        pri_data.y_active_len_mm = g.yActiveLenMm;
        pri_data.btn_cnt = 1;
    }

    /* Preserve unrelated configuration bits on every T4 variant, not only BTNLESS. */
    ret = t4_read_write_register(core, PRM_SYS_CONFIG_1, &tmp, 0, true);
    if (ret != ALPS_OK) {
        alps_log(core, "failed PRM_SYS_CONFIG_1 (%d)\n", ret);
        goto exit;
    }
    tmp |= 0x02;

    ret = t4_read_write_register(core, PRM_SYS_CONFIG_1, NULL, tmp, false);
    if (ret != ALPS_OK) {
        alps_log(core, "failed PRM_SYS_CONFIG_1 (%d)\n", ret);
        goto exit;
    }

    ret = t4_read_write_register(core, T4_PRM_FEED_CONFIG_1, NULL, T4_I2C_ABS, false);
    if (ret != ALPS_OK) {
        alps_log(core, "failed T4_PRM_FEED_CONFIG_1 (%d)\n", ret);
        goto exit;
    }

    ret = t4_read_write_register(core, T4_PRM_FEED_CONFIG_4, NULL, T4_FEEDCFG4_ADVANCED_ABS_ENABLE, false);
    if (ret != ALPS_OK) {
        alps_log(core, "failed T4_PRM_FEED_CONFIG_4 (%d)\n", ret);
        goto exit;
    }
    if (!core->geometry_valid) {
        /* The Y range differs between T4 variants; use the probed geometry for inversion. */
        core->t4_y_max = pri_data.y_max;
        core->t4_y_min = pri_data.y_min;
        core->ops.set_geometry(core->ops.ctx, pri_data.x_max, pri_data.y_max, 10240, 6140);
    }

    core->geometry_valid = true;
    set_ready(core, true);
    return true;

exit:
    core->geometry_valid = false;
    set_ready(core, false);
    return false;
}

static bool u1_device_init(struct alps_core* core) {
    set_ready(core, false);

    uint8_t tmp = 0;
    uint8_t dev_ctrl = 0;
    uint8_t sen_line_num_x = 0;
    uint8_t sen_line_num_y = 0;
    uint8_t pitch_x = 0;
    uint8_t pitch_y = 0;
    uint8_t resolution = 0;

    struct alps_dev pri_data;
    memset(&pri_data, 0, sizeof(pri_data));
    int ret = ALPS_OK;

    if (!core->has_interface)
        return false;

    /* Read device control register. */
    ret = u1_read_write_register(core, ADDRESS_U1_DEV_CTRL_1, &dev_ctrl, 0, true);
    if (ret != ALPS_OK)
        goto exit;

    dev_ctrl &= (uint8_t)~U1_DISABLE_DEV;
    dev_ctrl |= U1_TP_ABS_MODE;

    ret = u1_read_write_register(core, ADDRESS_U1_DEV_CTRL_1, NULL, dev_ctrl, false);
    if (ret != ALPS_OK)
        goto exit;

    if (!core->geometry_valid) {
        /* Read sensor geometry. */
        ret = u1_read_write_register(core, ADDRESS_U1_NUM_SENS_X, &sen_line_num_x, 0, true);
        if (ret != ALPS_OK)
            goto exit;

        ret = u1_read_write_register(core, ADDRESS_U1_NUM_SENS_Y, &sen_line_num_y, 0, true);
        if (ret != ALPS_OK)
            goto exit;

        ret = u1_read_write_register(core, ADDRESS_U1_PITCH_SENS_X, &pitch_x, 0, true);
        if (ret != ALPS_OK)
            goto exit;

        ret = u1_read_write_register(core, ADDRESS_U1_PITCH_SENS_Y, &pitch_y, 0, true);
        if (ret != ALPS_OK)
            goto exit;

        ret = u1_read_write_register(core, ADDRESS_U1_RESO_DWN_ABS, &resolution, 0, true);
        if (ret != ALPS_OK)
            goto exit;

        /* Reject invalid geometry before calculating coordinate ranges. */
        struct alps_geometry g;
        if (!alps_u1_geometry(sen_line_num_x, sen_line_num_y, pitch_x, pitch_y, resolution, &g)) {
            alps_log(core, "Invalid U1 geometry: sensors=%u,%u pitch=%u,%u resolution=%u\n",
                     sen_line_num_x, sen_line_num_y, pitch_x, pitch_y, resolution);
            ret = ALPS_E_GENERIC;
            goto exit;
        }

        pri_data.x_active_len_mm = g.xActiveLenMm;
        pri_data.y_active_len_mm = g.yActiveLenMm;
        pri_data.x_max = g.xMax;
        pri_data.x_min = g.xMin;
        pri_data.y_max = g.yMax;
        pri_data.y_min = g.yMin;
    }

    /* Read button configuration. */
    ret = u1_read_write_register(core, ADDRESS_U1_PAD_BTN, &tmp, 0, true);
    if (ret != ALPS_OK)
        goto exit;

    pri_data.btn_cnt = alps_u1_button_count(tmp);

    /* Detect optional trackpoint support. */
    ret = u1_read_write_register(core, ADDRESS_U1_DEVICE_TYP, &tmp, 0, true);
    if (ret != ALPS_OK)
        goto exit;

    if (tmp & U1_DEVTYPE_SP_SUPPORT) {
        dev_ctrl |= U1_SP_ABS_MODE;

        ret = u1_read_write_register(core, ADDRESS_U1_DEV_CTRL_1, NULL, dev_ctrl, false);
        if (ret == ALPS_OK)
            ret = u1_read_write_register(core, ADDRESS_U1_SP_BTN, &pri_data.sp_btn_info, 0, true);

        if (ret == ALPS_OK) {
            pri_data.has_sp = 1;
        } else {
            /* Trackpoint initialization is optional. */
            alps_log(core, "Trackpoint initialization failed: %d\n", ret);
            pri_data.has_sp = 0;
        }
    }

    if (!core->geometry_valid) {
        core->ops.set_geometry(core->ops.ctx, pri_data.x_max, pri_data.y_max,
                               pri_data.x_active_len_mm * 10, pri_data.y_active_len_mm * 10);
    }

    /* ret can only be an error here from the optional trackpoint setup; the geometry was read fine */
    core->geometry_valid = true;
    core->u1_button_count = pri_data.btn_cnt;
    core->has_stick = pri_data.has_sp != 0;
    set_ready(core, true);
    return true;

exit:
    core->geometry_valid = false;
    alps_log(core, "U1 initialization failed: %d\n", ret);
    set_ready(core, false);
    return false;
}

static bool initialise_device(struct alps_core* core) {
    /* The interface can disappear while a wake-up is pending */
    if (!core->has_interface) {
        set_ready(core, false);
        return false;
    }

    switch (core->dev_type) {
        case ALPS_DEV_T4:
            return t4_device_init(core);
        case ALPS_DEV_U1:
            return u1_device_init(core);
        case ALPS_DEV_UNSUPPORTED:
            break;
    }

    set_ready(core, false);
    return false;
}

/* initialise_device() with back-off: the touchpad needs time to answer after a power loss (S4).
 * first_delay_ms is the settle time before the first attempt. */
static bool initialise_device_with_retry(struct alps_core* core, uint32_t first_delay_ms) {
    /* Delay (ms) before every further attempt: the firmware needs time to come back after a power loss */
    static const uint32_t retry_delays_ms[] = { 50, 100, 250, 500, 1000 };
    const int attempts = 1 + (int)(sizeof(retry_delays_ms) / sizeof(retry_delays_ms[0]));

    for (int attempt = 0; attempt < attempts; ++attempt) {
        uint32_t delay_ms = attempt == 0 ? first_delay_ms : retry_delays_ms[attempt - 1];

        if (delay_ms)
            core->ops.sleep_ms(core->ops.ctx, delay_ms);

        /* The device may have been terminated while we were waiting */
        if (!core->has_interface)
            break;

        if (initialise_device(core)) {
            alps_log(core, "Initialization succeeded (attempt %d/%d)\n", attempt + 1, attempts);
            return true;
        }

        alps_log(core, "Initialization failed (attempt %d/%d)\n", attempt + 1, attempts);
    }

    return false;
}

/* ---- power and start/stop recovery ---- */

/* The initial six delays match the previous wake policy. Leave time between attempts
 * for the transport to finish resuming; a failed device must not poll indefinitely. */
static const uint32_t wake_delays_ms[] = { 10, 50, 100, 250, 500, 1000, 2000, 4000, 8000, 8000 };
#define WAKE_ATTEMPT_COUNT ((unsigned)(sizeof(wake_delays_ms) / sizeof(wake_delays_ms[0])))

static void schedule_wake_attempt(struct alps_core* core) {
    int ret = core->ops.schedule_wake(core->ops.ctx, wake_delays_ms[core->wake_attempt]);
    if (ret != ALPS_OK) {
        /* Without a timer the device stays dead until the next sleep/wake cycle: try once more */
        alps_log(core, "Cannot schedule wake attempt %u: 0x%x, trying again\n", core->wake_attempt + 1, (unsigned)ret);
        ret = core->ops.schedule_wake(core->ops.ctx, wake_delays_ms[core->wake_attempt]);
        if (ret != ALPS_OK)
            alps_log(core, "Cannot schedule wake attempt %u: 0x%x\n", core->wake_attempt + 1, (unsigned)ret);
    }
}

void alps_core_recovery(struct alps_core* core, enum alps_recovery_action action, uint64_t timestamp) {
    if (core->power_state == ALPS_ACTION_STOP)
        return;

    switch (action) {
        case ALPS_ACTION_INITIAL_START:
            if (core->power_state == ALPS_ACTION_INITIAL_START) {
                /* set_geometry() publishes the geometry and makes the driver visible to VoodooInput, which needs
                 * it when it starts. Synchronous so that in the normal case everything is ready when start()
                 * returns; if this attempt fails, the background retry publishes it later. */
                core->power_state = ALPS_ACTION_POWER_ON;
                if (!initialise_device_with_retry(core, 0)) {
                    /* Keep trying with the wake back-off instead of leaving the touchpad dead until
                     * the next sleep/wake cycle (POWER_ON is only acted on after a POWER_OFF) */
                    alps_log(core, "Initial device setup failed, retrying in the background\n");
                    core->wake_attempt = 0;
                    schedule_wake_attempt(core);
                }
            }
            break;

        case ALPS_ACTION_POWER_ON:
            if (core->power_state == ALPS_ACTION_POWER_OFF) {
                core->power_state = action;
                core->wake_attempt = 0;
                schedule_wake_attempt(core);
            }
            break;

        case ALPS_ACTION_POWER_OFF:
            core->power_state = action;
            core->ops.cancel_wake(core->ops.ctx);
            core->wake_attempt = 0;
            set_ready(core, false);
            alps_core_release_input(core, timestamp);
            alps_log(core, "Going to sleep\n");
            break;

        case ALPS_ACTION_STOP:
            core->power_state = action;
            core->ops.cancel_wake(core->ops.ctx);
            set_ready(core, false);
            if (core->has_interface) {
                core->ops.close_interface(core->ops.ctx);
                core->has_interface = false;
            }
            break;
    }
}

void alps_core_wake_timer_fired(struct alps_core* core, bool inactive) {
    if (core->power_state != ALPS_ACTION_POWER_ON || inactive || !core->has_interface || alps_core_is_ready(core))
        return;

    unsigned attempt = ++core->wake_attempt;
    if (initialise_device(core)) {
        alps_log(core, "Wake initialization succeeded (attempt %u/%u)\n", attempt, WAKE_ATTEMPT_COUNT);
        return;
    }

    alps_log(core, "Wake initialization failed (attempt %u/%u)\n", attempt, WAKE_ATTEMPT_COUNT);
    if (attempt < WAKE_ATTEMPT_COUNT)
        schedule_wake_attempt(core);
}

/* ---- delivery queue ---- */

/* Called with the lock held. Returns NULL without a client or when no memory is left. */
static struct alps_delivery* reserve_delivery_locked(struct alps_core* core, bool release) {
    if (!core->client)
        return NULL;
    struct alps_delivery* event = &core->first_delivery;
    if (event->client) {
        if (release && !core->release_delivery.client)
            event = &core->release_delivery;
        else
            event = (struct alps_delivery*)core->ops.alloc(core->ops.ctx, sizeof(struct alps_delivery));
    }
    if (!event)
        return NULL;
    event->client = core->client;
    core->ops.client_retain(core->ops.ctx, event->client);
    event->next = NULL;
    event->touch = event->pointer = false;
    if (core->delivery_tail)
        core->delivery_tail->next = event;
    else
        core->delivery_head = event;
    core->delivery_tail = event;
    return event;
}

/* Called with the lock held. Reentrant reports append behind the current
 * delivery, including releases, without recursing into the client. */
static void unlock_and_deliver(struct alps_core* core) {
    if (core->delivering || !core->delivery_head) {
        alps_unlock(core);
        return;
    }
    core->delivering = true;
    while (core->delivery_head) {
        struct alps_delivery* event = core->delivery_head;
        core->delivery_head = event->next;
        if (!core->delivery_head)
            core->delivery_tail = NULL;
        void* client = event->client;
        bool current = client == core->client;
        alps_unlock(core);
        if (current && event->touch)
            core->ops.send_touch(core->ops.ctx, client, &event->contacts);
        if (current && event->touch && event->pointer) {
            alps_lock(core);
            current = client == core->client;
            alps_unlock(core);
        }
        if (current && event->pointer)
            core->ops.send_pointer(core->ops.ctx, client, &event->relative);
        core->ops.client_release(core->ops.ctx, client);
        bool embedded = event == &core->first_delivery || event == &core->release_delivery;
        if (!embedded)
            core->ops.release_memory(core->ops.ctx, event, sizeof(struct alps_delivery));
        alps_lock(core);
        if (embedded)
            event->client = NULL;
    }
    core->delivering = false;
    alps_unlock(core);
}

/* Nothing can deliver any more: drop queued snapshots and their client references. Every queued
 * event is normally delivered by the caller that queued it, so this only covers a partial start. */
void alps_core_discard_deliveries(struct alps_core* core) {
    while (core->delivery_head) {
        struct alps_delivery* event = core->delivery_head;
        core->delivery_head = event->next;
        if (event->client) {
            core->ops.client_release(core->ops.ctx, event->client);
            event->client = NULL;
        }
        if (event != &core->first_delivery && event != &core->release_delivery)
            core->ops.release_memory(core->ops.ctx, event, sizeof(struct alps_delivery));
    }
    core->delivery_tail = NULL;
}

/* ---- input state ---- */

static void set_pointer_locked(struct alps_core* core, struct alps_delivery* event, uint64_t timestamp, int32_t dx, int32_t dy) {
    const uint8_t buttons = (uint8_t)(core->pad_buttons | core->stick_buttons);
    if (!dx && !dy && buttons == core->sent_buttons)
        return;
    core->sent_buttons = buttons;
    event->pointer = true;
    memset(&event->relative, 0, sizeof(event->relative));
    event->relative.dx = dx;
    event->relative.dy = dy;
    event->relative.buttons = buttons;
    event->relative.timestamp = timestamp;
}

static void snapshot_contacts(struct alps_core* core, struct alps_delivery* event) {
    event->touch = true;
    event->contacts.timestamp = core->input_timestamp;
    memcpy(event->contacts.contacts, core->contacts, sizeof(core->contacts));
}

/* Release both endpoints before input is disabled. Clear cached source state
 * even if the VoodooInput client has already disconnected. */
static bool release_input_locked(struct alps_core* core, uint64_t timestamp, bool release_stick) {
    struct alps_delivery* event = reserve_delivery_locked(core, true);
    if (core->client && !event)
        return false;
    core->pad_buttons = 0;
    if (release_stick)
        core->stick_buttons = 0;
    for (int i = 0; i < MAX_TOUCHES; ++i) {
        struct alps_contact* contact = &core->contacts[i];
        contact->valid = contact->active || (contact->valid && contact->button_down);
        contact->active = false;
        contact->button_down = false;
        contact->timestamp = timestamp;
    }
    core->input_timestamp = timestamp;
    if (event) {
        snapshot_contacts(core, event);
        set_pointer_locked(core, event, timestamp, 0, 0);
    }
    return true;
}

void alps_core_release_input(struct alps_core* core, uint64_t timestamp) {
    alps_lock(core);
    release_input_locked(core, timestamp, true);
    unlock_and_deliver(core);
}

static bool suppress_contacts(const struct alps_core* core, uint64_t timestamp) {
    const uint64_t key = __atomic_load_n(&core->key_time, __ATOMIC_ACQUIRE);
    return key && timestamp >= key && timestamp - key < core->max_after_typing;
}

static void stick_event_locked(struct alps_core* core, uint64_t timestamp, const struct u1_sp_input_report* report) {
    int32_t dx, dy;
    alps_stick_delta(report, &dx, &dy);
    core->stick_buttons = alps_stick_buttons(report);
    if (!dx && !dy && (uint8_t)(core->pad_buttons | core->stick_buttons) == core->sent_buttons)
        return;
    struct alps_delivery* event = reserve_delivery_locked(core, false);
    if (event)
        set_pointer_locked(core, event, timestamp, dx, dy);
}

/* The decoder supplies device-specific contact decoding. Slot history stays at the
 * hardware index, including sparse slots and the first inactive lift frame. */
static bool decode_slot(const struct alps_core* core, bool t4, const void* report, int i, uint32_t* x, uint32_t* y) {
    if (t4)
        return alps_t4_decode_contact(&((const struct t4_input_report*)report)->contact[i], core->t4_y_min, core->t4_y_max, x, y);
    return alps_u1_decode_contact(&((const struct u1_input_report*)report)->contact[i], x, y);
}

static void touch_event_locked(struct alps_core* core, uint64_t timestamp, bool click, bool t4, const void* report) {
    struct alps_delivery* event = reserve_delivery_locked(core, false);
    if (!event)
        return;
    if (core->previous_thumb >= 0)
        core->contacts[core->previous_thumb].thumb = false;
    core->previous_thumb = -1;
    const bool suppress = suppress_contacts(core, timestamp);
    unsigned count = 0;
    uint32_t lowest_y = 0;
    int lowest = -1;
    for (int i = 0; i < MAX_TOUCHES; ++i) {
        struct alps_contact* slot = &core->contacts[i];
        uint32_t x = 0, y = 0;
        const bool active = !suppress && decode_slot(core, t4, report, i, &x, &y);
        slot->valid = active || slot->active || (slot->valid && slot->button_down);
        slot->active = active;
        slot->button_down = click;
        slot->prev_x = slot->x;
        slot->prev_y = slot->y;
        slot->timestamp = timestamp;
        if (active) {
            slot->x = x;
            slot->y = y;
            ++count;
            if (y >= lowest_y) {
                lowest_y = y;
                lowest = i;
            }
        }
    }
    if (lowest >= 0 && (count >= 4 || click)) {
        core->contacts[lowest].thumb = true;
        core->previous_thumb = lowest;
    }
    core->input_timestamp = timestamp;
    snapshot_contacts(core, event);
    set_pointer_locked(core, event, timestamp, 0, 0);
}

static void t4_raw_event(struct alps_core* core, uint64_t timestamp, const struct t4_input_report* report) {
    touch_event_locked(core, timestamp, report->button, true, report);
}

static void u1_raw_event(struct alps_core* core, uint64_t timestamp, const struct u1_input_report* report) {
    const bool clickpad = core->u1_button_count == 1;
    core->pad_buttons = alps_u1_pad_buttons(report->buttons, clickpad);
    touch_event_locked(core, timestamp, alps_u1_click(report->buttons, clickpad), false, report);
}

/* Called with the lock held for every touchpad report: drops it while the touchpad is switched off,
 * releasing the contacts once. */
static bool drop_touchpad_report_locked(struct alps_core* core, uint64_t timestamp) {
    if (!__atomic_load_n(&core->touchpad_disabled, __ATOMIC_RELAXED)) {
        core->touchpad_released = false;
        return false;
    }
    if (!core->touchpad_released)
        core->touchpad_released = release_input_locked(core, timestamp, false);
    return true;
}

void alps_core_handle_report(struct alps_core* core, uint64_t timestamp, uint32_t report_id,
                             const uint8_t* data, size_t len) {
    if (!alps_core_is_ready(core) || !data)
        return;

    unsigned size = 0;
    const enum alps_report_kind kind = alps_classify_input(core->dev_type == ALPS_DEV_T4, report_id, &size);
    if (kind == ALPS_REPORT_NONE || len < size)
        return;
    const bool lid_closed = alps_core_lid_closed(core);

    /* The report length is device-controlled: only the bytes this report kind needs are copied */
    union {
        struct t4_input_report t4;
        struct u1_input_report pad;
        struct u1_sp_input_report stick;
    } frame;
    memset(&frame, 0, sizeof(frame));
    memcpy(&frame, data, size);
    const bool stick = kind == ALPS_REPORT_U1_STICK;

    alps_lock(core);
    if (alps_core_is_ready(core) && core->client) {
        if (lid_closed) {
            if (!core->lid_released)
                core->lid_released = release_input_locked(core, timestamp, true);
        } else {
            core->lid_released = false;
            if (stick) {
                if (core->has_stick)
                    stick_event_locked(core, timestamp, &frame.stick);
            } else if (!drop_touchpad_report_locked(core, timestamp)) {
                if (core->dev_type == ALPS_DEV_T4)
                    t4_raw_event(core, timestamp, &frame.t4);
                else
                    u1_raw_event(core, timestamp, &frame.pad);
            }
        }
    }
    unlock_and_deliver(core);
}

/* ---- lid state ---- */

void alps_core_lid_notification(struct alps_core* core, bool closed) {
    __atomic_store_n(&core->lid_state, closed ? ALPS_LID_CLOSED : ALPS_LID_OPEN, __ATOMIC_RELEASE);
}

void alps_core_lid_snapshot(struct alps_core* core, bool closed) {
    unsigned unknown = ALPS_LID_UNKNOWN;
    /* A notification during registration takes precedence over this snapshot. */
    __atomic_compare_exchange_n(&core->lid_state, &unknown, closed ? ALPS_LID_CLOSED : ALPS_LID_OPEN, false,
                                __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

bool alps_core_lid_closed(const struct alps_core* core) {
    const unsigned state = __atomic_load_n(&core->lid_state, __ATOMIC_ACQUIRE);
    if (state == ALPS_LID_UNKNOWN)
        return core->ops.lid_query ? core->ops.lid_query(core->ops.ctx) : false;
    return state != ALPS_LID_OPEN;
}

/* ---- client and keyboard interaction ---- */

void alps_core_open_client(struct alps_core* core, void* client) {
    if (!client)
        return;
    core->ops.client_retain(core->ops.ctx, client);
    alps_lock(core);
    /* A second open must not leak the first retain */
    void* previous = core->client;
    if (previous != client)
        core->sent_buttons = 0;
    __atomic_store_n(&core->client, client, __ATOMIC_RELEASE);
    alps_unlock(core);
    if (previous)
        core->ops.client_release(core->ops.ctx, previous);
}

bool alps_core_close_client(struct alps_core* core, void* client) {
    alps_lock(core);
    void* previous = NULL;
    if (client && core->client == client) {
        previous = core->client;
        __atomic_store_n(&core->client, (void*)NULL, __ATOMIC_RELEASE);
    }
    alps_unlock(core);
    if (!previous)
        return false;
    core->ops.client_release(core->ops.ctx, previous);
    return true;
}

void alps_core_release_client(struct alps_core* core) {
    alps_lock(core);
    void* previous = core->client;
    __atomic_store_n(&core->client, (void*)NULL, __ATOMIC_RELEASE);
    alps_unlock(core);
    if (previous)
        core->ops.client_release(core->ops.ctx, previous);
}

void* alps_core_client(const struct alps_core* core) {
    /* No lock: open-state queries may come from contexts that hold it. The pointer is only compared. */
    return __atomic_load_n(&core->client, __ATOMIC_ACQUIRE);
}

void alps_core_set_touchpad_enabled(struct alps_core* core, bool enable, uint64_t timestamp) {
    alps_lock(core);
    __atomic_store_n(&core->touchpad_disabled, !enable, __ATOMIC_RELAXED);
    /* Lift the fingers right away instead of waiting for the next report */
    if (!enable && !core->touchpad_released)
        core->touchpad_released = release_input_locked(core, timestamp, false);
    if (enable)
        core->touchpad_released = false;
    unlock_and_deliver(core);
}

bool alps_core_touchpad_enabled(const struct alps_core* core) {
    return !__atomic_load_n(&core->touchpad_disabled, __ATOMIC_RELAXED);
}

void alps_core_key_pressed(struct alps_core* core, uint64_t absolute_time) {
    __atomic_store_n(&core->key_time, absolute_time, __ATOMIC_RELEASE);
}
