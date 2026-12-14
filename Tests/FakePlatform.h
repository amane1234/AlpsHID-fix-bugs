/* Simulated platform for AlpsCore: a touchpad with a register file, a recording lock/timer/client layer and
 * checks that the core honours its contract (callbacks without the lock, balanced retain/release and
 * allocations). Shared by the unit tests and the fuzzer. */

#ifndef FakePlatform_h
#define FakePlatform_h

#include "AlpsCore.h"

/* A shared helper header: not every includer uses every function */
#ifdef __clang__
#pragma clang diagnostic ignored "-Wunused-function"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAKE_REGS 64
#define FAKE_SLEEPS 64

struct fake {
    struct alps_core core;

    /* simulated register file */
    uint32_t reg_addr[FAKE_REGS];
    uint8_t reg_val[FAKE_REGS];
    unsigned reg_count;
    uint32_t write_log[FAKE_REGS * 4];
    unsigned write_count;
    int fail_exchanges;          /* fail this many upcoming exchanges */
    bool fail_always;
    bool corrupt_t4_reply;
    bool fail_begin;             /* feature_begin fails (no memory) */
    bool fail_receive;           /* reading a reply fails */
    bool wrong_reply_id;         /* replies carry the wrong report ID */
    unsigned reply_written;      /* 0: direct-mapped transport; n: only n reply bytes written, tracked */
    unsigned reply_length;       /* when set, the descriptor length after a reply */
    bool lid_query_result;
    unsigned lid_queries;
    unsigned begins, begin_replies, receives, buffer_replacements;
    uint32_t fail_addr;          /* U1 register reads/writes of this address fail */
    unsigned exchanges;

    /* the platform's one feature buffer and the pending request */
    uint8_t fbuf[64];
    size_t fbuf_len, fbuf_capacity;
    uint32_t cov_bits;
    uint8_t req[64];
    size_t req_size;
    uint8_t req_id;

    /* platform recording */
    int lock_depth;
    bool contract_violation;
    int retains, releases, allocs, frees;
    uint32_t sleep_log[FAKE_SLEEPS];
    unsigned sleeps;
    uint32_t sched_log[FAKE_SLEEPS];
    unsigned schedules;
    int schedule_result;
    int cancels, closes;
    uint32_t geo[4];
    unsigned geo_calls;
    unsigned logs;

    /* deliveries */
    struct alps_touch_event touches[64];
    unsigned touch_count;
    struct alps_pointer_event pointers[64];
    unsigned pointer_count;
    int send_depth, max_send_depth;
    void (*on_send)(struct fake*);   /* may re-enter the core */
};

static void fake_violation(struct fake* f, const char* what) {
    f->contract_violation = true;
    fprintf(stderr, "contract violation: %s\n", what);
}

static uint8_t* fake_reg(struct fake* f, uint32_t addr, bool create) {
    for (unsigned i = 0; i < f->reg_count; ++i)
        if (f->reg_addr[i] == addr)
            return &f->reg_val[i];
    if (!create || f->reg_count == FAKE_REGS)
        return NULL;
    f->reg_addr[f->reg_count] = addr;
    f->reg_val[f->reg_count] = 0;
    return &f->reg_val[f->reg_count++];
}

static void fake_set_reg(struct fake* f, uint32_t addr, uint8_t value) {
    *fake_reg(f, addr, true) = value;
}

static uint8_t fake_get_reg(struct fake* f, uint32_t addr) {
    uint8_t* r = fake_reg(f, addr, false);
    return r ? *r : 0;
}

static void f_lock(void* ctx) {
    struct fake* f = ctx;
    if (f->lock_depth != 0)
        fake_violation(f, "lock taken while held");
    ++f->lock_depth;
}

static void f_unlock(void* ctx) {
    struct fake* f = ctx;
    if (f->lock_depth != 1)
        fake_violation(f, "unlock without lock");
    --f->lock_depth;
}

static void* f_alloc(void* ctx, size_t size) {
    struct fake* f = ctx;
    ++f->allocs;
    return malloc(size);
}

static void f_release_memory(void* ctx, void* p, size_t size) {
    struct fake* f = ctx;
    (void)size;
    ++f->frees;
    free(p);
}

static void f_client_retain(void* ctx, void* client) {
    struct fake* f = ctx;
    if (!client)
        fake_violation(f, "retain NULL");
    ++f->retains;
}

static void f_client_release(void* ctx, void* client) {
    struct fake* f = ctx;
    if (!client)
        fake_violation(f, "release NULL");
    ++f->releases;
}

static void f_enter_send(struct fake* f) {
    if (f->lock_depth != 0)
        fake_violation(f, "client callback with lock held");
    ++f->send_depth;
    if (f->send_depth > f->max_send_depth)
        f->max_send_depth = f->send_depth;
    if (f->on_send)
        f->on_send(f);
    --f->send_depth;
}

static void f_send_touch(void* ctx, void* client, const struct alps_touch_event* event) {
    struct fake* f = ctx;
    (void)client;
    if (f->touch_count < sizeof(f->touches) / sizeof(f->touches[0]))
        f->touches[f->touch_count] = *event;
    ++f->touch_count;
    f_enter_send(f);
}

static void f_send_pointer(void* ctx, void* client, const struct alps_pointer_event* event) {
    struct fake* f = ctx;
    (void)client;
    if (f->pointer_count < sizeof(f->pointers) / sizeof(f->pointers[0]))
        f->pointers[f->pointer_count] = *event;
    ++f->pointer_count;
    f_enter_send(f);
}

/* The simulated feature report transport: one reusable buffer like the platform's. A request is applied
 * when it is sent (register writes, failure injection); the reply to a read is produced when it is
 * received, written either the way direct-mapped transports do (whole buffer, coverage untracked) or
 * the way writeBytes() transports do (only reply_written bytes, tracked in the coverage bits). */

static int f_feature_begin(void* ctx, size_t size) {
    struct fake* f = ctx;
    ++f->begins;
    if (f->fail_begin)
        return ALPS_E_GENERIC;
    if (size > sizeof(f->fbuf))
        return ALPS_E_BADARG;
    if (size > f->fbuf_capacity) {
        f->fbuf_capacity = size;
        ++f->buffer_replacements;
    }
    f->fbuf_len = size;
    return ALPS_OK;
}

static uint8_t* f_feature_data(void* ctx) {
    return ((struct fake*)ctx)->fbuf;
}

static int f_feature_send(void* ctx, uint8_t id) {
    struct fake* f = ctx;
    ++f->exchanges;
    if (f->lock_depth != 0)
        fake_violation(f, "register I/O with lock held");
    if (f->fail_always)
        return ALPS_E_IO;
    if (f->fail_exchanges > 0) {
        --f->fail_exchanges;
        return ALPS_E_IO;
    }
    uint8_t* bytes = f->fbuf;
    const size_t size = f->fbuf_len;
    f->req_id = id;
    f->req_size = size;
    memcpy(f->req, bytes, size);
    if (id == U1_FEATURE_REPORT_ID) {
        if (size < U1_FEATURE_REPORT_LEN)
            return ALPS_E_BADARG;
        const uint32_t address = alps_le32(bytes + 2);
        if (f->fail_addr && address == f->fail_addr)
            return ALPS_E_IO;
        if (bytes[1] == U1_CMD_REGISTER_WRITE) {
            fake_set_reg(f, address, bytes[6]);
            if (f->write_count < FAKE_REGS * 4)
                f->write_log[f->write_count++] = address;
        }
        return ALPS_OK;
    }
    if (id == T4_FEATURE_REPORT_ID) {
        if (size < T4_FEATURE_REPORT_LEN)
            return ALPS_E_BADARG;
        const uint32_t address = alps_le32(bytes + 2);
        if (bytes[1] == T4_CMD_REGISTER_WRITE) {
            fake_set_reg(f, address, bytes[8]);
            if (f->write_count < FAKE_REGS * 4)
                f->write_log[f->write_count++] = address;
        }
        return ALPS_OK;
    }
    return ALPS_E_BADARG;
}

static void f_feature_begin_reply(void* ctx, size_t size) {
    struct fake* f = ctx;
    ++f->begin_replies;
    f->fbuf_len = size;
    memset(f->fbuf, 0, size);
    f->cov_bits = 0;
}

static int f_feature_receive(void* ctx, uint8_t id) {
    struct fake* f = ctx;
    ++f->receives;
    if (f->lock_depth != 0)
        fake_violation(f, "register I/O with lock held");
    if (f->fail_receive)
        return ALPS_E_IO;
    uint8_t reply[sizeof(f->fbuf)];
    const size_t size = f->fbuf_len;
    memset(reply, 0, sizeof(reply));
    if (id != f->req_id)
        return ALPS_E_BADARG;
    if (id == U1_FEATURE_REPORT_ID) {
        memcpy(reply, f->req, f->req_size < size ? f->req_size : size);
        const uint32_t address = alps_le32(f->req + 2);
        reply[6] = fake_get_reg(f, address);
    } else {
        reply[0] = T4_FEATURE_REPORT_ID;
        const uint32_t address = alps_le32(f->req + 2);
        alps_put_le32(address, reply + 6);
        reply[10] = 1;
        reply[12] = fake_get_reg(f, address);
        uint16_t sum = alps_t4_checksum(reply + 6, 7);
        if (f->corrupt_t4_reply)
            sum ^= 1;
        reply[13] = (uint8_t)sum;
        reply[14] = (uint8_t)(sum >> 8);
    }
    if (f->wrong_reply_id)
        reply[0] ^= 0x40;
    if (f->reply_written) {
        const size_t n = f->reply_written < size ? f->reply_written : size;
        memcpy(f->fbuf, reply, n);
        f->cov_bits = alps_coverage_mask(0, n);
    } else {
        memcpy(f->fbuf, reply, size);
    }
    if (f->reply_length)
        f->fbuf_len = f->reply_length;
    return ALPS_OK;
}

static bool f_feature_covers(void* ctx, unsigned length) {
    struct fake* f = ctx;
    return alps_covers(f->cov_bits, f->fbuf_len, length);
}

static bool f_lid_query(void* ctx) {
    struct fake* f = ctx;
    ++f->lid_queries;
    return f->lid_query_result;
}

static void f_sleep_ms(void* ctx, uint32_t ms) {
    struct fake* f = ctx;
    if (f->sleeps < FAKE_SLEEPS)
        f->sleep_log[f->sleeps] = ms;
    ++f->sleeps;
}

static int f_schedule_wake(void* ctx, uint32_t ms) {
    struct fake* f = ctx;
    if (f->schedules < FAKE_SLEEPS)
        f->sched_log[f->schedules] = ms;
    ++f->schedules;
    return f->schedule_result;
}

static void f_cancel_wake(void* ctx) {
    ++((struct fake*)ctx)->cancels;
}

static void f_close_interface(void* ctx) {
    ++((struct fake*)ctx)->closes;
}

static void f_set_geometry(void* ctx, uint32_t lx, uint32_t ly, uint32_t px, uint32_t py) {
    struct fake* f = ctx;
    f->geo[0] = lx; f->geo[1] = ly; f->geo[2] = px; f->geo[3] = py;
    ++f->geo_calls;
}

static void f_log(void* ctx, const char* fmt, va_list args) {
    struct fake* f = ctx;
    (void)fmt; (void)args;
    ++f->logs;
}

static void fake_setup(struct fake* f, enum alps_dev_type type, uint32_t product) {
    memset(f, 0, sizeof(*f));
    struct alps_core_ops ops;
    memset(&ops, 0, sizeof(ops));
    ops.ctx = f;
    ops.lock = f_lock;
    ops.unlock = f_unlock;
    ops.alloc = f_alloc;
    ops.release_memory = f_release_memory;
    ops.client_retain = f_client_retain;
    ops.client_release = f_client_release;
    ops.send_touch = f_send_touch;
    ops.send_pointer = f_send_pointer;
    ops.feature_begin = f_feature_begin;
    ops.feature_data = f_feature_data;
    ops.feature_send = f_feature_send;
    ops.feature_begin_reply = f_feature_begin_reply;
    ops.feature_receive = f_feature_receive;
    ops.feature_covers = f_feature_covers;
    ops.lid_query = f_lid_query;
    ops.sleep_ms = f_sleep_ms;
    ops.schedule_wake = f_schedule_wake;
    ops.cancel_wake = f_cancel_wake;
    ops.close_interface = f_close_interface;
    ops.set_geometry = f_set_geometry;
    ops.log = f_log;
    alps_core_init(&f->core, &ops);
    f->core.dev_type = type;
    f->core.product_id = product;
    f->core.has_interface = true;
    f->core.max_after_typing = 500;

    /* sane register defaults for both families */
    fake_set_reg(f, PRM_SYS_CONFIG_1, 0x01);
    fake_set_reg(f, T4_PRM_ID_CONFIG_3, 0x00);
    fake_set_reg(f, ADDRESS_U1_DEV_CTRL_1, 0x01);
    fake_set_reg(f, ADDRESS_U1_NUM_SENS_X, 21);
    fake_set_reg(f, ADDRESS_U1_NUM_SENS_Y, 13);
    fake_set_reg(f, ADDRESS_U1_PITCH_SENS_X, 52);
    fake_set_reg(f, ADDRESS_U1_PITCH_SENS_Y, 51);
    fake_set_reg(f, ADDRESS_U1_RESO_DWN_ABS, 25);
    fake_set_reg(f, ADDRESS_U1_PAD_BTN, 0x11);
    fake_set_reg(f, ADDRESS_U1_DEVICE_TYP, 0x10);
    fake_set_reg(f, ADDRESS_U1_SP_BTN, 0x07);
    f->write_count = 0;
}

/* The contract at the end of a run: nothing queued, nothing leaked, lock free */
static bool fake_balanced(struct fake* f) {
    return !f->contract_violation && f->lock_depth == 0 && f->retains == f->releases && f->allocs == f->frees;
}

#endif /* FakePlatform_h */
