/* Unit tests for AlpsHID/AlpsCore.c (the driver logic) against a simulated touchpad and platform.
 * Build and run with "make test" in this directory. */

#include "FakePlatform.h"

static int failures = 0;
static int checks = 0;

#define CHECK(cond) do { \
    ++checks; \
    if (!(cond)) { \
        ++failures; \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

#define CHECK_EQ(a, b) do { \
    ++checks; \
    const long long va = (long long)(a), vb = (long long)(b); \
    if (va != vb) { \
        ++failures; \
        fprintf(stderr, "%s:%d: CHECK_EQ failed: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, va, vb); \
    } \
} while (0)

static char token_a, token_b;
static uint8_t scratch[64];

/* ---- report builders ---- */

static void t4_contact(struct t4_input_report* r, int slot, uint8_t palm, uint16_t x, uint16_t y) {
    r->contact[slot].palm = palm;
    r->contact[slot].x_lo = (uint8_t)x; r->contact[slot].x_hi = (uint8_t)(x >> 8);
    r->contact[slot].y_lo = (uint8_t)y; r->contact[slot].y_hi = (uint8_t)(y >> 8);
}

static void t4_empty(struct t4_input_report* r) {
    memset(r, 0, sizeof(*r));
    r->reportID = T4_INPUT_REPORT_ID;
    for (int i = 0; i < ALPS_REPORT_MAX_CONTACTS; ++i)
        t4_contact(r, i, 0, 0xffff, 0);
}

static void send_t4(struct fake* f, uint64_t ts, const struct t4_input_report* r, bool lid) {
    memcpy(scratch, r, sizeof(*r));
    alps_core_lid_notification(&f->core, lid);
    alps_core_handle_report(&f->core, ts, T4_INPUT_REPORT_ID, scratch, sizeof(*r));
}

static void send_u1(struct fake* f, uint64_t ts, const struct u1_input_report* r) {
    memcpy(scratch, r, sizeof(*r));
    alps_core_handle_report(&f->core, ts, r->reportID, scratch, sizeof(*r));
}

static void send_stick(struct fake* f, uint64_t ts, uint8_t buttons, int16_t x, int16_t y) {
    struct u1_sp_input_report s;
    memset(&s, 0, sizeof(s));
    s.reportID = U1_SP_ABSOLUTE_REPORT_ID;
    s.buttons = buttons;
    s.x = x;
    s.y = y;
    memcpy(scratch, &s, sizeof(s));
    alps_core_handle_report(&f->core, ts, s.reportID, scratch, offsetof(struct u1_sp_input_report, z));
}

static void start_t4(struct fake* f, uint32_t product) {
    fake_setup(f, ALPS_DEV_T4, product);
    alps_core_recovery(&f->core, ALPS_ACTION_INITIAL_START, 1);
}

static void start_u1(struct fake* f) {
    fake_setup(f, ALPS_DEV_U1, HID_PRODUCT_ID_U1);
    alps_core_recovery(&f->core, ALPS_ACTION_INITIAL_START, 1);
}

/* ---- tests ---- */

static void test_product_mapping(void) {
    CHECK(alps_vendor_supported(ALPS_VENDOR));
    CHECK(alps_vendor_supported(CIRQUE_VENDOR));
    CHECK(!alps_vendor_supported(0x1234));
    CHECK(alps_dev_type_for_product(HID_PRODUCT_ID_T4_BTNLESS) == ALPS_DEV_T4);
    CHECK(alps_dev_type_for_product(HID_PRODUCT_ID_G1) == ALPS_DEV_T4);
    CHECK(alps_dev_type_for_product(HID_PRODUCT_ID_U1) == ALPS_DEV_U1);
    CHECK(alps_dev_type_for_product(HID_PRODUCT_ID_U1_1222) == ALPS_DEV_U1);
    CHECK(alps_dev_type_for_product(HID_PRODUCT_ID_T3_BTNLESS) == ALPS_DEV_UNSUPPORTED);
    CHECK(alps_dev_type_for_product(HID_PRODUCT_ID_COSMO) == ALPS_DEV_UNSUPPORTED);
    CHECK(alps_dev_type_for_product(0) == ALPS_DEV_UNSUPPORTED);
}

static void test_t4_init(void) {
    struct fake f;
    start_t4(&f, HID_PRODUCT_ID_T4_USB);
    CHECK(alps_core_is_ready(&f.core));
    CHECK_EQ(f.sleeps, 0);
    CHECK_EQ(f.geo[0], 5120); CHECK_EQ(f.geo[1], 3072); CHECK_EQ(f.geo[2], 10240); CHECK_EQ(f.geo[3], 6140);
    CHECK_EQ(fake_get_reg(&f, PRM_SYS_CONFIG_1), 0x03);          /* other bits kept, bit 1 set */
    CHECK_EQ(fake_get_reg(&f, T4_PRM_FEED_CONFIG_1), T4_I2C_ABS);
    CHECK_EQ(fake_get_reg(&f, T4_PRM_FEED_CONFIG_4), T4_FEEDCFG4_ADVANCED_ABS_ENABLE);
    CHECK_EQ(f.write_count, 3);
    CHECK(fake_balanced(&f));

    /* button-less variant reads its sensor lines from CONFIG_3 */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_BTNLESS);
    fake_set_reg(&f, T4_PRM_ID_CONFIG_3, 0x21);
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(alps_core_is_ready(&f.core));
    CHECK_EQ(f.geo[0], (16 + 1) * 256);
    CHECK_EQ(f.geo[1], (12 + 2) * 256);

    /* a corrupted reply is rejected */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.corrupt_t4_reply = true;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(!alps_core_is_ready(&f.core));
    CHECK_EQ(f.geo_calls, 0);

    /* a second init after wake keeps the probed geometry and does not publish it again */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK_EQ(f.geo_calls, 1);
    alps_core_recovery(&f.core, ALPS_ACTION_POWER_OFF, 2);
    alps_core_recovery(&f.core, ALPS_ACTION_POWER_ON, 3);
    alps_core_wake_timer_fired(&f.core, false);
    CHECK(alps_core_is_ready(&f.core));
    CHECK_EQ(f.geo_calls, 1);
    CHECK_EQ(f.core.t4_y_max, 3072);
}

static void test_u1_init(void) {
    struct fake f;
    start_u1(&f);
    CHECK(alps_core_is_ready(&f.core));
    CHECK(f.core.has_stick);
    CHECK_EQ(f.core.u1_button_count, 1);
    CHECK_EQ(f.geo[0], (25u << 2) * 20); CHECK_EQ(f.geo[1], (25u << 2) * 12);
    CHECK_EQ(f.geo[2], 52u * 20 * 10);   CHECK_EQ(f.geo[3], 51u * 12 * 10);
    CHECK_EQ(fake_get_reg(&f, ADDRESS_U1_DEV_CTRL_1), U1_TP_ABS_MODE | U1_SP_ABS_MODE);

    /* invalid geometry */
    fake_setup(&f, ALPS_DEV_U1, HID_PRODUCT_ID_U1);
    fake_set_reg(&f, ADDRESS_U1_NUM_SENS_X, 1);
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(!alps_core_is_ready(&f.core));
    CHECK_EQ(f.geo_calls, 0);

    /* the trackpoint is optional */
    fake_setup(&f, ALPS_DEV_U1, HID_PRODUCT_ID_U1);
    f.fail_addr = ADDRESS_U1_SP_BTN;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(alps_core_is_ready(&f.core));
    CHECK(!f.core.has_stick);

    /* no trackpoint, multi-button pad */
    fake_setup(&f, ALPS_DEV_U1, HID_PRODUCT_ID_U1);
    fake_set_reg(&f, ADDRESS_U1_DEVICE_TYP, 0);
    fake_set_reg(&f, ADDRESS_U1_PAD_BTN, 0x33);
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(alps_core_is_ready(&f.core));
    CHECK(!f.core.has_stick);
    CHECK_EQ(f.core.u1_button_count, 3);
}

static void test_retry_and_wake_backoff(void) {
    struct fake f;
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.fail_always = true;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(!alps_core_is_ready(&f.core));
    static const uint32_t retry[] = { 50, 100, 250, 500, 1000 };
    CHECK_EQ(f.sleeps, 5);
    for (unsigned i = 0; i < 5; ++i)
        CHECK_EQ(f.sleep_log[i], retry[i]);
    CHECK_EQ(f.schedules, 1);
    CHECK_EQ(f.sched_log[0], 10);

    /* background retries use the wake back-off and stop after ten attempts */
    static const uint32_t wake[] = { 10, 50, 100, 250, 500, 1000, 2000, 4000, 8000, 8000 };
    for (unsigned i = 0; i < 10; ++i)
        alps_core_wake_timer_fired(&f.core, false);
    CHECK_EQ(f.schedules, 10);
    for (unsigned i = 0; i < 10; ++i)
        CHECK_EQ(f.sched_log[i], wake[i]);
    CHECK(!alps_core_is_ready(&f.core));

    /* success on the way ends the retries */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.fail_always = true;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    alps_core_wake_timer_fired(&f.core, false);
    f.fail_always = false;
    alps_core_wake_timer_fired(&f.core, false);
    CHECK(alps_core_is_ready(&f.core));
    const unsigned scheduled = f.schedules;
    alps_core_wake_timer_fired(&f.core, false);
    CHECK_EQ(f.schedules, scheduled);

    /* a few failed reads, then the firmware answers within the first round */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.fail_exchanges = 3;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(alps_core_is_ready(&f.core));
    CHECK_EQ(f.sleeps, 3);
    CHECK_EQ(f.schedules, 0);

    /* an inactive service or a missing interface is left alone */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.fail_always = true;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    const unsigned ex = f.exchanges;
    alps_core_wake_timer_fired(&f.core, true);
    CHECK_EQ(f.exchanges, ex);
    f.core.has_interface = false;
    alps_core_wake_timer_fired(&f.core, false);
    CHECK_EQ(f.exchanges, ex);

    /* a scheduling failure is tried once more, then only logged */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.fail_always = true;
    f.schedule_result = ALPS_E_GENERIC;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK_EQ(f.schedules, 2);
    CHECK_EQ(f.sched_log[0], f.sched_log[1]);
}

static void test_power_and_stop(void) {
    struct fake f;
    start_t4(&f, HID_PRODUCT_ID_T4_USB);
    alps_core_open_client(&f.core, &token_a);

    /* POWER_ON while on does nothing */
    alps_core_recovery(&f.core, ALPS_ACTION_POWER_ON, 2);
    CHECK_EQ(f.schedules, 0);

    alps_core_recovery(&f.core, ALPS_ACTION_POWER_OFF, 3);
    CHECK(!alps_core_is_ready(&f.core));
    CHECK_EQ(f.cancels, 1);
    CHECK_EQ(f.touch_count, 1);                    /* contacts released */
    for (int i = 0; i < MAX_TOUCHES; ++i) {
        CHECK(!f.touches[0].contacts[i].active);
        CHECK(!f.touches[0].contacts[i].button_down);
    }

    /* reports are dropped while asleep */
    struct t4_input_report r;
    t4_empty(&r);
    t4_contact(&r, 0, 0x10, 1000, 1000);
    send_t4(&f, 4, &r, false);
    CHECK_EQ(f.touch_count, 1);

    alps_core_recovery(&f.core, ALPS_ACTION_POWER_ON, 5);
    CHECK_EQ(f.schedules, 1);
    CHECK_EQ(f.sched_log[0], 10);
    alps_core_wake_timer_fired(&f.core, false);
    CHECK(alps_core_is_ready(&f.core));

    alps_core_recovery(&f.core, ALPS_ACTION_STOP, 6);
    CHECK_EQ(f.closes, 1);
    CHECK(!f.core.has_interface);
    CHECK(!alps_core_is_ready(&f.core));
    alps_core_recovery(&f.core, ALPS_ACTION_POWER_ON, 7);
    alps_core_recovery(&f.core, ALPS_ACTION_POWER_OFF, 8);
    alps_core_recovery(&f.core, ALPS_ACTION_STOP, 9);
    alps_core_wake_timer_fired(&f.core, false);
    CHECK_EQ(f.closes, 1);
    CHECK(!alps_core_is_ready(&f.core));
    alps_core_release_client(&f.core);
    CHECK(fake_balanced(&f));

    /* stop during a failed start also closes the interface once */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.fail_always = true;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    alps_core_recovery(&f.core, ALPS_ACTION_STOP, 2);
    CHECK_EQ(f.closes, 1);
    CHECK_EQ(f.cancels, 1);
}

static void test_t4_touch(void) {
    struct fake f;
    start_t4(&f, HID_PRODUCT_ID_T4_USB);
    alps_core_open_client(&f.core, &token_a);

    struct t4_input_report r;
    t4_empty(&r);
    t4_contact(&r, 0, 0x10, 1000, 1000);
    send_t4(&f, 1000, &r, false);
    CHECK_EQ(f.touch_count, 1);
    CHECK_EQ(f.pointer_count, 0);
    struct alps_contact c = f.touches[0].contacts[0];
    CHECK(c.valid && c.active && !c.button_down && !c.thumb);
    CHECK_EQ(c.x, 1000);
    CHECK_EQ(c.y, 3072 + 256 - 1000);               /* Y is inverted within the probed range */
    CHECK_EQ(f.touches[0].timestamp, 1000);
    for (int i = 1; i < MAX_TOUCHES; ++i)
        CHECK(!f.touches[0].contacts[i].active && !f.touches[0].contacts[i].valid);

    /* moving keeps the previous coordinates */
    t4_contact(&r, 0, 0x10, 1100, 1200);
    send_t4(&f, 1010, &r, false);
    c = f.touches[1].contacts[0];
    CHECK_EQ(c.prev_x, 1000); CHECK_EQ(c.prev_y, 3072 + 256 - 1000);
    CHECK_EQ(c.x, 1100);

    /* lift: one frame stays valid and inactive, the next frame clears it */
    t4_empty(&r);
    send_t4(&f, 1020, &r, false);
    CHECK(f.touches[2].contacts[0].valid && !f.touches[2].contacts[0].active);
    send_t4(&f, 1030, &r, false);
    CHECK(!f.touches[3].contacts[0].valid);

    /* a palm slot is not a contact */
    t4_contact(&r, 1, 0x90, 500, 500);
    send_t4(&f, 1040, &r, false);
    CHECK(!f.touches[4].contacts[1].active);

    /* button down marks every slot */
    t4_empty(&r);
    r.button = 1;
    t4_contact(&r, 0, 0x10, 800, 800);
    send_t4(&f, 1050, &r, false);
    CHECK(f.touches[5].contacts[0].button_down && f.touches[5].contacts[0].thumb);
    CHECK_EQ(f.pointer_count, 0);
    t4_empty(&r);
    send_t4(&f, 1060, &r, false);

    /* four fingers: the lowest (largest decoded y) is the thumb, and only until the next frame */
    t4_empty(&r);
    t4_contact(&r, 0, 0x10, 600, 400);
    t4_contact(&r, 1, 0x10, 700, 300);              /* decoded y 3028: lowest */
    t4_contact(&r, 2, 0x10, 800, 500);
    t4_contact(&r, 3, 0x10, 900, 600);
    send_t4(&f, 1070, &r, false);
    const struct alps_touch_event* e = &f.touches[f.touch_count - 1];
    CHECK(e->contacts[1].thumb);
    CHECK(!e->contacts[0].thumb && !e->contacts[2].thumb && !e->contacts[3].thumb);
    t4_contact(&r, 1, 0x10, 700, 2000);
    t4_contact(&r, 3, 0xff & 0, 0xffff, 0);         /* three fingers now */
    send_t4(&f, 1080, &r, false);
    e = &f.touches[f.touch_count - 1];
    CHECK(!e->contacts[1].thumb);

    /* truncated and unknown reports change nothing */
    const unsigned before = f.touch_count;
    alps_core_handle_report(&f.core, 2000, T4_INPUT_REPORT_ID, scratch, sizeof(r) - 1);
    alps_core_handle_report(&f.core, 2000, 0x42, scratch, sizeof(r));
    alps_core_handle_report(&f.core, 2000, T4_INPUT_REPORT_ID, NULL, sizeof(r));
    CHECK_EQ(f.touch_count, before);

    alps_core_release_client(&f.core);
    CHECK(fake_balanced(&f));
}

static void test_typing_suppression(void) {
    struct fake f;
    start_t4(&f, HID_PRODUCT_ID_T4_USB);
    alps_core_open_client(&f.core, &token_a);
    struct t4_input_report r;
    t4_empty(&r);
    t4_contact(&r, 0, 0x10, 1000, 1000);

    alps_core_key_pressed(&f.core, 900);
    send_t4(&f, 1000, &r, false);                    /* 100 < 500: suppressed */
    CHECK(!f.touches[0].contacts[0].active);
    send_t4(&f, 1399, &r, false);
    CHECK(!f.touches[1].contacts[0].active);
    send_t4(&f, 1400, &r, false);                    /* exactly max_after_typing */
    CHECK(f.touches[2].contacts[0].active);
    send_t4(&f, 800, &r, false);                     /* a timestamp before the key press is not suppressed */
    CHECK(f.touches[3].contacts[0].active);
    alps_core_release_client(&f.core);
    CHECK(fake_balanced(&f));
}

static void test_lid_and_touchpad_switch(void) {
    struct fake f;
    start_t4(&f, HID_PRODUCT_ID_T4_USB);
    alps_core_open_client(&f.core, &token_a);
    struct t4_input_report r;
    t4_empty(&r);
    t4_contact(&r, 0, 0x10, 1000, 1000);
    send_t4(&f, 1, &r, false);
    CHECK_EQ(f.touch_count, 1);

    /* closed lid: contacts are released once, further reports are ignored */
    send_t4(&f, 2, &r, true);
    CHECK_EQ(f.touch_count, 2);
    CHECK(!f.touches[1].contacts[0].active);
    send_t4(&f, 3, &r, true);
    CHECK_EQ(f.touch_count, 2);
    send_t4(&f, 4, &r, false);
    CHECK_EQ(f.touch_count, 3);
    CHECK(f.touches[2].contacts[0].active);
    send_t4(&f, 5, &r, true);
    CHECK_EQ(f.touch_count, 4);                      /* released again after reopening */

    /* keyboard touchpad key */
    CHECK(alps_core_touchpad_enabled(&f.core));
    send_t4(&f, 6, &r, false);
    CHECK_EQ(f.touch_count, 5);
    alps_core_set_touchpad_enabled(&f.core, false, 7);
    CHECK(!alps_core_touchpad_enabled(&f.core));
    CHECK_EQ(f.touch_count, 6);                      /* fingers lifted immediately */
    CHECK(!f.touches[5].contacts[0].active);
    send_t4(&f, 8, &r, false);
    send_t4(&f, 9, &r, false);
    CHECK_EQ(f.touch_count, 6);                      /* dropped */
    alps_core_set_touchpad_enabled(&f.core, false, 10);
    CHECK_EQ(f.touch_count, 6);                      /* already released */
    alps_core_set_touchpad_enabled(&f.core, true, 11);
    send_t4(&f, 12, &r, false);
    CHECK_EQ(f.touch_count, 7);
    CHECK(f.touches[6].contacts[0].active);

    alps_core_release_client(&f.core);
    CHECK(fake_balanced(&f));
}

static void test_u1_input_and_stick(void) {
    struct fake f;
    start_u1(&f);
    alps_core_open_client(&f.core, &token_a);

    struct u1_input_report r;
    memset(&r, 0, sizeof(r));
    r.reportID = U1_ABSOLUTE_REPORT_ID;
    r.buttons = 3;                                   /* clickpad: bit 0 clicks, bit 1 goes to the pointer path */
    r.contact[0] = (struct u1_contact_data){ 100, 0, 200, 0, 0x10 };
    send_u1(&f, 10, &r);
    CHECK_EQ(f.touch_count, 1);
    CHECK(f.touches[0].contacts[0].active && f.touches[0].contacts[0].button_down);
    CHECK_EQ(f.touches[0].contacts[0].x, 100);
    CHECK_EQ(f.touches[0].contacts[0].y, 200);
    CHECK_EQ(f.pointer_count, 1);
    CHECK_EQ(f.pointers[0].buttons, 2);
    CHECK_EQ(f.pointers[0].dx, 0);

    /* same buttons again: no pointer event */
    send_u1(&f, 11, &r);
    CHECK_EQ(f.pointer_count, 1);

    /* trackstick: signed deltas in eighths, buttons combine with the pad's */
    send_stick(&f, 12, 0x04, 80, -16);
    CHECK_EQ(f.touch_count, 2);
    CHECK_EQ(f.pointer_count, 2);
    CHECK_EQ(f.pointers[1].dx, 10);
    CHECK_EQ(f.pointers[1].dy, -2);
    CHECK_EQ(f.pointers[1].buttons, 2 | 4);
    send_stick(&f, 13, 0x04, 0, 0);                   /* nothing changed */
    CHECK_EQ(f.pointer_count, 2);
    send_stick(&f, 14, 0x00, 0, 0);                   /* button released */
    CHECK_EQ(f.pointer_count, 3);
    CHECK_EQ(f.pointers[2].buttons, 2);

    /* power off releases the pad and stick buttons */
    alps_core_recovery(&f.core, ALPS_ACTION_POWER_OFF, 20);
    CHECK_EQ(f.pointers[f.pointer_count - 1].buttons, 0);
    alps_core_release_client(&f.core);
    CHECK(fake_balanced(&f));

    /* a device without a trackstick ignores its reports */
    fake_setup(&f, ALPS_DEV_U1, HID_PRODUCT_ID_U1);
    fake_set_reg(&f, ADDRESS_U1_DEVICE_TYP, 0);
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    alps_core_open_client(&f.core, &token_a);
    send_stick(&f, 1, 0x01, 80, 80);
    CHECK_EQ(f.pointer_count, 0);
    alps_core_release_client(&f.core);

    /* multi-button pad: bit 0 is a pad button, no click */
    fake_setup(&f, ALPS_DEV_U1, HID_PRODUCT_ID_U1);
    fake_set_reg(&f, ADDRESS_U1_PAD_BTN, 0x22);
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    alps_core_open_client(&f.core, &token_a);
    memset(&r, 0, sizeof(r));
    r.reportID = U1_ABSOLUTE_REPORT_ID_SECD;
    r.buttons = 1;
    r.contact[0] = (struct u1_contact_data){ 1, 0, 2, 0, 0x7f };
    send_u1(&f, 1, &r);
    CHECK(!f.touches[0].contacts[0].button_down);
    CHECK_EQ(f.pointers[0].buttons, 1);
    alps_core_release_client(&f.core);
    CHECK(fake_balanced(&f));
}

/* ---- delivery queue ---- */

static unsigned reenter_budget;
static struct t4_input_report reenter_report;

static void reenter(struct fake* f) {
    if (reenter_budget) {
        --reenter_budget;
        send_t4(f, 5000 + reenter_budget, &reenter_report, false);
    }
}

static void test_reentrant_delivery(void) {
    struct fake f;
    start_t4(&f, HID_PRODUCT_ID_T4_USB);
    alps_core_open_client(&f.core, &token_a);
    t4_empty(&reenter_report);
    t4_contact(&reenter_report, 0, 0x10, 700, 700);

    /* the client sends reports back from its callback: they queue behind the current one in order and
     * never recurse; more than the embedded entries need heap entries, all freed again */
    f.on_send = reenter;
    reenter_budget = 6;
    send_t4(&f, 1, &reenter_report, false);
    CHECK_EQ(f.touch_count, 7);
    CHECK_EQ(f.max_send_depth, 1);
    CHECK(f.allocs > 0);
    CHECK_EQ(f.touches[0].timestamp, 1);
    for (unsigned i = 1; i < 7; ++i)
        CHECK_EQ(f.touches[i].timestamp, 5000 + (6 - i));     /* reports nested in order of arrival */
    alps_core_release_client(&f.core);
    CHECK(fake_balanced(&f));
}

static struct fake* gf;
static void drop_client(struct fake* f) {
    (void)f;
    send_t4(gf, 2, &reenter_report, false);          /* queued behind the current delivery */
    alps_core_close_client(&gf->core, &token_a);     /* VoodooInput closes meanwhile */
}

static void test_client_closes_during_delivery(void) {
    struct fake f;
    gf = &f;
    start_t4(&f, HID_PRODUCT_ID_T4_USB);
    alps_core_open_client(&f.core, &token_a);
    t4_empty(&reenter_report);
    t4_contact(&reenter_report, 0, 0x10, 700, 700);
    f.on_send = drop_client;
    send_t4(&f, 1, &reenter_report, false);
    f.on_send = NULL;
    CHECK_EQ(f.touch_count, 1);                      /* the queued snapshot for the closed client is dropped */
    CHECK(alps_core_client(&f.core) == NULL);
    CHECK(fake_balanced(&f));

    /* a different client opens: it starts from clean button state */
    alps_core_open_client(&f.core, &token_a);
    CHECK_EQ(f.retains - f.releases, 1);
    alps_core_open_client(&f.core, &token_b);                     /* replaces and releases the first */
    CHECK_EQ(f.retains - f.releases, 1);
    CHECK(!alps_core_close_client(&f.core, &token_a));             /* not the current client */
    CHECK(alps_core_client(&f.core) == &token_b);
    CHECK(!alps_core_close_client(&f.core, NULL));
    CHECK_EQ(f.retains - f.releases, 1);
    alps_core_open_client(&f.core, &token_b);                     /* opening the current client again */
    CHECK_EQ(f.retains - f.releases, 1);
    alps_core_open_client(&f.core, NULL);
    CHECK(alps_core_client(&f.core) == &token_b);
    alps_core_release_client(&f.core);
    CHECK(alps_core_client(&f.core) == NULL);
    CHECK_EQ(f.retains - f.releases, 0);
    alps_core_release_client(&f.core);                            /* nothing left to release */
    CHECK_EQ(f.retains - f.releases, 0);
    CHECK(!alps_core_close_client(&f.core, &token_b));

    /* no client: input is ignored and nothing is queued */
    send_t4(&f, 3, &reenter_report, false);
    CHECK_EQ(f.touch_count, 1);
    CHECK(fake_balanced(&f));
}

static void test_discard(void) {
    struct fake f;
    start_t4(&f, HID_PRODUCT_ID_T4_USB);
    alps_core_open_client(&f.core, &token_a);
    t4_empty(&reenter_report);
    t4_contact(&reenter_report, 0, 0x10, 700, 700);
    /* queue snapshots by hand the way an abandoned start could leave them */
    f.core.delivering = true;
    send_t4(&f, 1, &reenter_report, false);
    send_t4(&f, 2, &reenter_report, false);
    send_t4(&f, 3, &reenter_report, false);
    CHECK_EQ(f.touch_count, 0);
    CHECK(f.core.delivery_head != NULL);
    alps_core_discard_deliveries(&f.core);
    CHECK(f.core.delivery_head == NULL && f.core.delivery_tail == NULL);
    f.core.delivering = false;
    alps_core_release_client(&f.core);
    CHECK(fake_balanced(&f));
}

/* ---- feature report exchange ---- */

static void test_feature_exchange(void) {
    struct fake f;

    /* the sequence for a T4 init: every write is begin + send, every read adds begin_reply + receive */
    start_t4(&f, HID_PRODUCT_ID_T4_USB);
    CHECK(alps_core_is_ready(&f.core));
    CHECK_EQ(f.begins, 4);
    CHECK_EQ(f.begin_replies, 1);
    CHECK_EQ(f.receives, 1);
    CHECK_EQ(f.exchanges, 4);

    /* the platform buffer is created once, sized by the first request (U1 requests are 8 bytes) */
    fake_setup(&f, ALPS_DEV_U1, HID_PRODUCT_ID_U1);
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK_EQ(f.buffer_replacements, 1);
    CHECK_EQ(f.fbuf_capacity, U1_FEATURE_REPORT_LEN);

    /* writeBytes() transport that writes the whole reply */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.reply_written = T4_FEATURE_REPORT_LEN;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(alps_core_is_ready(&f.core));

    /* ... exactly the 15 bytes the driver needs */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.reply_written = ALPS_T4_REPLY_LENGTH;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(alps_core_is_ready(&f.core));

    /* ... one byte short: the unwritten byte is not mistaken for data */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.reply_written = ALPS_T4_REPLY_LENGTH - 1;
    f.fail_always = false;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(!alps_core_is_ready(&f.core));

    /* U1: 8 bytes are needed */
    fake_setup(&f, ALPS_DEV_U1, HID_PRODUCT_ID_U1);
    f.reply_written = ALPS_U1_REPLY_LENGTH;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(alps_core_is_ready(&f.core));
    fake_setup(&f, ALPS_DEV_U1, HID_PRODUCT_ID_U1);
    f.reply_written = ALPS_U1_REPLY_LENGTH - 1;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(!alps_core_is_ready(&f.core));

    /* direct-mapped transport that reports a descriptor length shorter than the reply needs */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.reply_length = ALPS_T4_REPLY_LENGTH - 1;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(!alps_core_is_ready(&f.core));
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.reply_length = ALPS_T4_REPLY_LENGTH;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(alps_core_is_ready(&f.core));

    /* reply for another report, a failing read, a failing buffer */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.wrong_reply_id = true;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(!alps_core_is_ready(&f.core));
    fake_setup(&f, ALPS_DEV_U1, HID_PRODUCT_ID_U1);
    f.fail_receive = true;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(!alps_core_is_ready(&f.core));
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.fail_begin = true;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK(!alps_core_is_ready(&f.core));
    CHECK_EQ(f.exchanges, 0);                        /* nothing was sent without a buffer */

    /* no interface: nothing is exchanged at all */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.core.has_interface = false;
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    CHECK_EQ(f.begins, 0);
    CHECK(!alps_core_is_ready(&f.core));
}

/* ---- lid state ---- */

static void test_lid_state(void) {
    struct fake f;
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);

    /* nothing known yet: the platform is asked every time */
    f.lid_query_result = false;
    CHECK(!alps_core_lid_closed(&f.core));
    f.lid_query_result = true;
    CHECK(alps_core_lid_closed(&f.core));
    CHECK_EQ(f.lid_queries, 2);

    /* the snapshot only fills in an unknown state, after which nobody is asked */
    alps_core_lid_snapshot(&f.core, false);
    CHECK(!alps_core_lid_closed(&f.core));
    CHECK_EQ(f.lid_queries, 2);
    alps_core_lid_snapshot(&f.core, true);                /* already known: ignored */
    CHECK(!alps_core_lid_closed(&f.core));

    /* a notification always wins */
    alps_core_lid_notification(&f.core, true);
    CHECK(alps_core_lid_closed(&f.core));
    alps_core_lid_notification(&f.core, false);
    CHECK(!alps_core_lid_closed(&f.core));

    /* a notification delivered during registration is not overwritten by the older snapshot */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    alps_core_lid_notification(&f.core, true);
    alps_core_lid_snapshot(&f.core, false);
    CHECK(alps_core_lid_closed(&f.core));
    CHECK_EQ(f.lid_queries, 0);

    /* without a query callback an unknown lid counts as open */
    fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_USB);
    f.core.ops.lid_query = NULL;
    CHECK(!alps_core_lid_closed(&f.core));

    /* input follows the state: a snapshot that says closed releases the contacts once */
    start_t4(&f, HID_PRODUCT_ID_T4_USB);
    alps_core_open_client(&f.core, &token_a);
    alps_core_lid_snapshot(&f.core, true);
    struct t4_input_report r;
    t4_empty(&r);
    t4_contact(&r, 0, 0x10, 1000, 1000);
    memcpy(scratch, &r, sizeof(r));
    alps_core_handle_report(&f.core, 1, T4_INPUT_REPORT_ID, scratch, sizeof(r));
    alps_core_handle_report(&f.core, 2, T4_INPUT_REPORT_ID, scratch, sizeof(r));
    CHECK_EQ(f.touch_count, 1);
    CHECK(!f.touches[0].contacts[0].active);
    alps_core_lid_notification(&f.core, false);
    alps_core_handle_report(&f.core, 3, T4_INPUT_REPORT_ID, scratch, sizeof(r));
    CHECK_EQ(f.touch_count, 2);
    CHECK(f.touches[1].contacts[0].active);
    alps_core_release_client(&f.core);
    CHECK(fake_balanced(&f));
}

/* ---- client ownership ---- */

static void test_client_ownership(void) {
    struct fake f;
    start_t4(&f, HID_PRODUCT_ID_T4_USB);

    alps_core_open_client(&f.core, &token_a);
    CHECK(alps_core_client(&f.core) == &token_a);
    CHECK_EQ(f.retains, 1);
    CHECK_EQ(f.releases, 0);

    /* the retain happens before the client becomes current, the old one is released after */
    alps_core_open_client(&f.core, &token_a);
    CHECK_EQ(f.retains, 2);
    CHECK_EQ(f.releases, 1);

    /* a close from another client is not ours */
    CHECK(!alps_core_close_client(&f.core, &token_b));
    CHECK(alps_core_client(&f.core) == &token_a);
    CHECK_EQ(f.releases, 1);

    CHECK(alps_core_close_client(&f.core, &token_a));
    CHECK(alps_core_client(&f.core) == NULL);
    CHECK_EQ(f.retains, f.releases);

    /* a client that left no longer gets input */
    struct t4_input_report r;
    t4_empty(&r);
    t4_contact(&r, 0, 0x10, 1000, 1000);
    send_t4(&f, 1, &r, false);
    CHECK_EQ(f.touch_count, 0);

    /* a new client starts without remembered pointer buttons: the first report resends them */
    struct u1_input_report u;
    fake_setup(&f, ALPS_DEV_U1, HID_PRODUCT_ID_U1);
    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, 1);
    alps_core_open_client(&f.core, &token_a);
    memset(&u, 0, sizeof(u));
    u.reportID = U1_ABSOLUTE_REPORT_ID;
    u.buttons = 2;
    u.contact[0] = (struct u1_contact_data){ 1, 0, 2, 0, 0x10 };
    send_u1(&f, 1, &u);
    CHECK_EQ(f.pointer_count, 1);
    send_u1(&f, 2, &u);
    CHECK_EQ(f.pointer_count, 1);
    alps_core_open_client(&f.core, &token_b);
    send_u1(&f, 3, &u);
    CHECK_EQ(f.pointer_count, 2);
    alps_core_release_client(&f.core);
    CHECK(fake_balanced(&f));
}

/* ---- randomized model run ---- */

static uint32_t rng_state = 0x2545F491u;
static uint32_t rnd(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static void random_report(struct fake* f, uint64_t ts) {
    uint8_t buf[sizeof(struct t4_input_report)];
    for (unsigned i = 0; i < sizeof(buf); ++i)
        buf[i] = (uint8_t)rnd();
    static const uint8_t ids[] = { T4_INPUT_REPORT_ID, U1_ABSOLUTE_REPORT_ID, U1_ABSOLUTE_REPORT_ID_SECD, U1_SP_ABSOLUTE_REPORT_ID, 0x55 };
    const uint8_t id = ids[rnd() % sizeof(ids)];
    buf[0] = id;
    alps_core_lid_notification(&f->core, (rnd() % 8) == 0);
    alps_core_handle_report(&f->core, ts, id, buf, rnd() % (sizeof(buf) + 1));
}

static struct fake* rf;
static uint64_t rts;
static void random_on_send(struct fake* f) {
    (void)f;
    switch (rnd() % 8) {
        case 0: random_report(rf, rts++); break;
        case 1: random_report(rf, rts++); random_report(rf, rts++); break;
        case 2: alps_core_close_client(&rf->core, &token_a); break;
        case 3: alps_core_open_client(&rf->core, &token_a); break;
        case 4: alps_core_set_touchpad_enabled(&rf->core, rnd() & 1, rts++); break;
        default: break;
    }
}

static void test_random_model(void) {
    for (int variant = 0; variant < 4; ++variant) {
        struct fake f;
        rf = &f;
        rts = 1;
        if (variant & 1)
            fake_setup(&f, ALPS_DEV_U1, HID_PRODUCT_ID_U1);
        else
            fake_setup(&f, ALPS_DEV_T4, HID_PRODUCT_ID_T4_BTNLESS);
        fake_set_reg(&f, T4_PRM_ID_CONFIG_3, (uint8_t)rnd());
        if (variant & 2)
            fake_set_reg(&f, ADDRESS_U1_PAD_BTN, 0x33);
        f.on_send = random_on_send;
        alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, rts++);
        for (int step = 0; step < 100000; ++step) {
            switch (rnd() % 12) {
                case 0: alps_core_open_client(&f.core, &token_a); break;
                case 1: alps_core_close_client(&f.core, &token_a); break;
                case 2: alps_core_recovery(&f.core, ALPS_ACTION_POWER_OFF, rts++); break;
                case 3: alps_core_recovery(&f.core, ALPS_ACTION_POWER_ON, rts++); break;
                case 4: alps_core_wake_timer_fired(&f.core, (rnd() % 16) == 0); break;
                case 5: alps_core_set_touchpad_enabled(&f.core, rnd() & 1, rts++); break;
                case 6: alps_core_key_pressed(&f.core, rts); break;
                case 7: f.fail_exchanges = (int)(rnd() % 3); break;
                default: random_report(&f, rts++); break;
            }
            if (f.contract_violation)
                break;
        }
        f.on_send = NULL;
        alps_core_recovery(&f.core, ALPS_ACTION_STOP, rts++);
        alps_core_release_client(&f.core);
        alps_core_discard_deliveries(&f.core);
        CHECK(f.core.delivery_head == NULL);
        CHECK(!f.contract_violation);
        CHECK_EQ(f.lock_depth, 0);
        CHECK_EQ(f.retains, f.releases);
        CHECK_EQ(f.allocs, f.frees);
        CHECK(f.max_send_depth <= 1);
    }
}

int main(void) {
    test_product_mapping();
    test_t4_init();
    test_u1_init();
    test_retry_and_wake_backoff();
    test_power_and_stop();
    test_t4_touch();
    test_typing_suppression();
    test_lid_and_touchpad_switch();
    test_u1_input_and_stick();
    test_reentrant_delivery();
    test_client_closes_during_delivery();
    test_discard();
    test_feature_exchange();
    test_lid_state();
    test_client_ownership();
    test_random_model();
    if (failures) {
        fprintf(stderr, "%d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("All %d checks passed\n", checks);
    return 0;
}
