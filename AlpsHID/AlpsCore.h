/* ALPS HID driver core: device setup, power recovery, input state and delivery queue.
 *
 * This is the whole driver logic as plain C11 with no IOKit dependency. AlpsHID.cpp only holds the IOKit
 * glue (the IOHIDEventService subclass, locks, timers, HID transport, VoodooInput messages) and reaches
 * the platform through struct alps_core_ops, so the host tests and fuzzers under Tests/ run the same code
 * the kext runs against a simulated device.
 *
 * Locking contract (unchanged from the C++ driver): ops.lock/ops.unlock guard the input state, the delivery
 * queue and the client pointer. Functions with "locked" in their name expect the lock to be held. Device
 * setup and power recovery (alps_core_recovery, alps_core_wake_timer_fired) must all run on one serialized
 * context (the recovery work loop); input reports may arrive concurrently. */

#ifndef AlpsCore_h
#define AlpsCore_h

#include "AlpsProtocol.h"

#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ALPS_VENDOR 0x44e
#define CIRQUE_VENDOR 0x0488

#define HID_PRODUCT_ID_T3_BTNLESS 0xD0C0
#define HID_PRODUCT_ID_COSMO 0x1202
#define HID_PRODUCT_ID_U1_DUAL 0x120B
#define HID_PRODUCT_ID_T4_BTNLESS 0x120C
#define HID_PRODUCT_ID_G1 0x120D
#define HID_PRODUCT_ID_U1 0x1209
#define HID_PRODUCT_ID_U1_UNICORN_LEGACY 0x121E
#define HID_PRODUCT_ID_U1_OLDMAN 0x1215
#define HID_PRODUCT_ID_T4_USB 0x1216
#define HID_PRODUCT_ID_T4_USB_2 0x1217
#define HID_PRODUCT_ID_T4_USB_3 0x120f
#define HID_PRODUCT_ID_T4_USB_4 0x1218
#define HID_PRODUCT_ID_U1_PTP_1 0x1207
#define HID_PRODUCT_ID_U1_PTP_2 0x120A
#define HID_PRODUCT_ID_U1_DUAL_PTP 0x121F
#define HID_PRODUCT_ID_U1_DUAL_3BTN_PTP 0x1220
#define HID_PRODUCT_ID_U1_1222 0x1222

/* Status codes of the ops callbacks and register helpers: 0 is success, anything else a failure. The
 * platform may pass its own non-zero codes through exchange_feature. */
#define ALPS_OK 0
#define ALPS_E_BADARG (-1)
#define ALPS_E_IO (-2)
#define ALPS_E_GENERIC (-3)

enum alps_dev_type { ALPS_DEV_U1, ALPS_DEV_T4, ALPS_DEV_UNSUPPORTED };

/* Supported vendor and product IDs. Returns ALPS_DEV_UNSUPPORTED for anything else. */
bool alps_vendor_supported(uint32_t vendor);
enum alps_dev_type alps_dev_type_for_product(uint32_t product);

/* One contact slot as the driver tracks it. Slot history stays at the hardware index. */
struct alps_contact {
    uint64_t timestamp;
    bool valid;
    bool button_down;
    bool active;
    bool thumb;
    uint32_t x, y;
    uint32_t prev_x, prev_y;
};

struct alps_touch_event {
    uint64_t timestamp;
    struct alps_contact contacts[MAX_TOUCHES];
};

struct alps_pointer_event {
    uint64_t timestamp;
    int32_t dx, dy;
    int32_t buttons;
};

/* A queued snapshot. next/client are owned by the core. */
struct alps_delivery {
    struct alps_delivery* next;
    void* client;
    bool touch;
    bool pointer;
    struct alps_touch_event contacts;
    struct alps_pointer_event relative;
};

struct alps_core_ops {
    void* ctx;

    void (*lock)(void* ctx);
    void (*unlock)(void* ctx);

    void* (*alloc)(void* ctx, size_t size);          /* may return NULL */
    void (*release_memory)(void* ctx, void* p, size_t size);

    void (*client_retain)(void* ctx, void* client);
    void (*client_release)(void* ctx, void* client);
    /* Called without the lock. They may re-enter alps_core_handle_report. */
    void (*send_touch)(void* ctx, void* client, const struct alps_touch_event* event);
    void (*send_pointer)(void* ctx, void* client, const struct alps_pointer_event* event);

    /* Feature report transport, called on the recovery context only. The platform owns one reusable buffer;
     * the core decides the order of operations and validates every reply (alps_exchange_feature in
     * AlpsCore.c). All return 0 on success.
     *   feature_begin        make sure the buffer holds size bytes and set its length to size
     *   feature_data         the buffer's bytes (valid after a successful feature_begin)
     *   feature_send         write the buffer as a feature report with this ID
     *   feature_begin_reply  set the length to size, clear the buffer and reset the reply coverage
     *   feature_receive      read the feature report with this ID into the buffer
     *   feature_covers       whether the reply covers its first length bytes (see alps_covers) */
    int (*feature_begin)(void* ctx, size_t size);
    uint8_t* (*feature_data)(void* ctx);
    int (*feature_send)(void* ctx, uint8_t id);
    void (*feature_begin_reply)(void* ctx, size_t size);
    int (*feature_receive)(void* ctx, uint8_t id);
    bool (*feature_covers)(void* ctx, unsigned length);

    /* Current lid state when no notification has arrived yet (true: closed) */
    bool (*lid_query)(void* ctx);

    void (*sleep_ms)(void* ctx, uint32_t ms);
    int (*schedule_wake)(void* ctx, uint32_t ms);    /* returns 0 on success */
    void (*cancel_wake)(void* ctx);
    void (*close_interface)(void* ctx);
    void (*set_geometry)(void* ctx, uint32_t logical_x, uint32_t logical_y, uint32_t physical_x, uint32_t physical_y);
    void (*log)(void* ctx, const char* fmt, va_list args);
};

/* Lid state values of alps_core.lid_state */
#define ALPS_LID_OPEN 0
#define ALPS_LID_CLOSED 1
#define ALPS_LID_UNKNOWN 2

enum alps_recovery_action {
    ALPS_ACTION_INITIAL_START,
    ALPS_ACTION_POWER_ON,
    ALPS_ACTION_POWER_OFF,
    ALPS_ACTION_STOP
};

struct alps_core {
    struct alps_core_ops ops;

    /* Set once by the platform before alps_core_start_device() */
    enum alps_dev_type dev_type;
    uint32_t product_id;
    bool has_interface;
    uint64_t max_after_typing;

    /* Recovery context only */
    enum alps_recovery_action power_state;
    unsigned wake_attempt;
    bool geometry_valid;
    uint32_t t4_y_max, t4_y_min;
    uint32_t u1_button_count;
    bool has_stick;

    /* Atomic */
    unsigned lid_state;
    bool ready;
    bool touchpad_disabled;
    uint64_t key_time;

    /* Guarded by the lock */
    void* client;
    struct alps_contact contacts[MAX_TOUCHES];
    uint64_t input_timestamp;
    int previous_thumb;
    uint8_t pad_buttons, stick_buttons, sent_buttons;
    bool lid_released, touchpad_released;
    struct alps_delivery first_delivery, release_delivery;
    struct alps_delivery* delivery_head;
    struct alps_delivery* delivery_tail;
    bool delivering;
};

/* Resets all state. ops must be complete. */
void alps_core_init(struct alps_core* core, const struct alps_core_ops* ops);

bool alps_core_is_ready(const struct alps_core* core);

/* Input path. data/len is the raw report starting at the report ID; len may exceed what the report needs
 * but must never be trusted beyond the buffer. While the lid is closed, input is dropped after the
 * contacts were released once. */
void alps_core_handle_report(struct alps_core* core, uint64_t timestamp, uint32_t report_id,
                             const uint8_t* data, size_t len);

/* Lid state. A notification is authoritative and may arrive at any time; the snapshot taken when the
 * platform registers for notifications only fills in a state that is still unknown, so a notification
 * delivered during registration is never overwritten. While nothing is known, ops.lid_query decides. */
void alps_core_lid_notification(struct alps_core* core, bool closed);
void alps_core_lid_snapshot(struct alps_core* core, bool closed);
bool alps_core_lid_closed(const struct alps_core* core);

/* VoodooInput client ownership. The core holds one reference through ops.client_retain/client_release:
 *   open     retains the new client, makes it current and releases the one it replaces (opening the
 *            current client again keeps exactly one reference)
 *   close    releases the client if it is the current one and returns true; otherwise false and the
 *            platform handles the close itself
 *   release  drops whatever client is current (stop and free)
 * client returns the current client without a reference, for open-state queries. */
void alps_core_open_client(struct alps_core* core, void* client);
bool alps_core_close_client(struct alps_core* core, void* client);
void alps_core_release_client(struct alps_core* core);
void* alps_core_client(const struct alps_core* core);

/* Keyboard touchpad key and key press time */
void alps_core_set_touchpad_enabled(struct alps_core* core, bool enable, uint64_t timestamp);
bool alps_core_touchpad_enabled(const struct alps_core* core);
void alps_core_key_pressed(struct alps_core* core, uint64_t absolute_time);

/* Power and start/stop recovery. Serialize all calls with alps_core_wake_timer_fired. */
void alps_core_recovery(struct alps_core* core, enum alps_recovery_action action, uint64_t timestamp);
void alps_core_wake_timer_fired(struct alps_core* core, bool inactive);

/* Releases all contacts and buttons. */
void alps_core_release_input(struct alps_core* core, uint64_t timestamp);

/* Drops queued snapshots when nothing can deliver any more (partial start, free) */
void alps_core_discard_deliveries(struct alps_core* core);

/* Forwards a printf-style message to ops.log (AlpsCoreLog.c). Used by the Rust implementation of this
 * header (AlpsCoreRust), which cannot build a va_list; AlpsCore.c has its own static logger. */
void alps_core_log(struct alps_core* core, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

#ifdef __cplusplus
}
#endif

#endif /* AlpsCore_h */
