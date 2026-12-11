/* libFuzzer target: the whole driver core (AlpsCore.c) driven by an arbitrary sequence of reports, power
 * transitions, timer firings, client changes, keyboard events and register failures, with the client
 * callbacks re-entering the core. After every run nothing may leak, the lock must be free and the core
 * must never have called a client with the lock held or recursed into a client callback.
 *
 * Input layout: byte 0 chooses the device (bit 0: T4, bit 1: multi-button U1 pad, bit 2: button-less T4),
 * the rest is a stream of operations: an opcode byte followed by its arguments. */

#include "FakePlatform.h"

#define REQUIRE(cond) do { if (!(cond)) abort(); } while (0)

static char token;
static const uint8_t* in;
static size_t in_len;
static size_t in_pos;
static uint64_t ts;

static uint8_t next_byte(void) {
    return in_pos < in_len ? in[in_pos++] : 0;
}

static void do_report(struct fake* f) {
    static const uint8_t ids[] = { T4_INPUT_REPORT_ID, U1_ABSOLUTE_REPORT_ID, U1_ABSOLUTE_REPORT_ID_SECD, U1_SP_ABSOLUTE_REPORT_ID, 0x00, 0xff };
    const uint8_t id = ids[next_byte() % sizeof(ids)];
    const unsigned len = next_byte() % (sizeof(struct t4_input_report) + 1);
    alps_core_lid_notification(&f->core, next_byte() & 1);
    /* exact-size copy: ASan flags any read beyond len */
    uint8_t* exact = (uint8_t*)malloc(len ? len : 1);
    REQUIRE(exact);
    for (unsigned i = 0; i < len; ++i)
        exact[i] = i == 0 ? id : next_byte();
    alps_core_handle_report(&f->core, ts += next_byte() + 1, id, exact, len);
    free(exact);
}

static void step(struct fake* f);

static void on_send(struct fake* f) {
    /* the client may do anything while it handles a message, but only a few steps to keep runs short */
    for (int i = 0; i < 2 && in_pos < in_len; ++i)
        step(f);
}

static void step(struct fake* f) {
    switch (next_byte() % 13) {
        case 0: alps_core_open_client(&f->core, &token); break;
        case 1: alps_core_close_client(&f->core, &token); break;
        case 2: alps_core_recovery(&f->core, ALPS_ACTION_POWER_OFF, ts += 1); break;
        case 3: alps_core_recovery(&f->core, ALPS_ACTION_POWER_ON, ts += 1); break;
        case 4: alps_core_wake_timer_fired(&f->core, next_byte() & 1); break;
        case 5: alps_core_set_touchpad_enabled(&f->core, next_byte() & 1, ts += 1); break;
        case 6: alps_core_key_pressed(&f->core, ts + next_byte()); break;
        case 7: f->fail_exchanges = next_byte() % 4; f->corrupt_t4_reply = next_byte() & 1; break;
        case 8: f->fail_addr = next_byte() & 1 ? ADDRESS_U1_SP_BTN : 0;
                f->reply_written = next_byte() % 20; f->wrong_reply_id = (next_byte() % 8) == 0;
                f->fail_receive = (next_byte() % 8) == 0; f->fail_begin = (next_byte() % 16) == 0; break;
        case 10: alps_core_lid_snapshot(&f->core, next_byte() & 1); break;
        case 9: alps_core_release_input(&f->core, ts += 1); break;
        default: do_report(f); break;
    }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1)
        return 0;
    struct fake f;
    const uint8_t cfg = data[0];
    if (cfg & 1)
        fake_setup(&f, ALPS_DEV_T4, (cfg & 4) ? HID_PRODUCT_ID_T4_BTNLESS : HID_PRODUCT_ID_T4_USB);
    else
        fake_setup(&f, ALPS_DEV_U1, HID_PRODUCT_ID_U1);
    if (cfg & 2)
        fake_set_reg(&f, ADDRESS_U1_PAD_BTN, 0x33);
    fake_set_reg(&f, T4_PRM_ID_CONFIG_3, cfg);
    in = data + 1;
    in_len = size - 1;
    in_pos = 0;
    ts = 1;
    f.on_send = on_send;

    alps_core_recovery(&f.core, ALPS_ACTION_INITIAL_START, ts);
    while (in_pos < in_len)
        step(&f);

    f.on_send = NULL;
    alps_core_recovery(&f.core, ALPS_ACTION_STOP, ts += 1);
    alps_core_release_client(&f.core);
    alps_core_discard_deliveries(&f.core);
    REQUIRE(!f.contract_violation);
    REQUIRE(f.lock_depth == 0);
    REQUIRE(f.core.delivery_head == NULL);
    REQUIRE(f.retains == f.releases);
    REQUIRE(f.allocs == f.frees);
    REQUIRE(f.max_send_depth <= 1);
    return 0;
}
