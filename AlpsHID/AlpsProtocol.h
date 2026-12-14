/* ALPS T4/U1 HID protocol: report layouts, register packets and decoding.
 *
 * Everything here is plain data processing with no IOKit dependency, so the same code runs in the kext
 * and in the host unit tests and fuzzers under Tests/. Keep it that way: no kernel calls, no allocation,
 * every input is treated as untrusted device data. Adapted from the Linux hid-alps driver.
 *
 * This is C11. The kext (C++) includes it as well, so it must stay valid in both languages: static inline
 * functions, pointers instead of references, no C-only syntax such as array parameters with "static". */

#ifndef AlpsProtocol_h
#define AlpsProtocol_h

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#define ALPS_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define ALPS_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

#define T4_INPUT_REPORT_LEN sizeof(struct t4_input_report)
#define T4_FEATURE_REPORT_LEN T4_INPUT_REPORT_LEN
#define T4_FEATURE_REPORT_ID 0x07
#define T4_CMD_REGISTER_READ 0x08
#define T4_CMD_REGISTER_WRITE 0x07
#define T4_INPUT_REPORT_ID 0x09

#define T4_ADDRESS_BASE 0xC2C0
#define PRM_SYS_CONFIG_1 (T4_ADDRESS_BASE + 0x0002)
#define T4_PRM_FEED_CONFIG_1 (T4_ADDRESS_BASE + 0x0004)
#define T4_PRM_FEED_CONFIG_4 (T4_ADDRESS_BASE + 0x001A)
#define T4_PRM_ID_CONFIG_3 (T4_ADDRESS_BASE + 0x00B0)
#define T4_GPIO_PINS (T4_ADDRESS_BASE + 0x000C)

#define T4_FEEDCFG4_ADVANCED_ABS_ENABLE 0x01
#define T4_I2C_ABS 0x78
#define T4_COUNT_PER_ELECTRODE 256

/* Number of touches the driver reports to VoodooInput */
#define MAX_TOUCHES 5

/* Number of contact slots in the T4/U1 absolute reports as they come over the wire.
 * This is fixed by the hardware report layout (see the packed structs below) and is deliberately NOT
 * tied to MAX_TOUCHES. Code indexing contact[] must stay below it. The core always decodes all MAX_TOUCHES slots; empty slots are recognised by their contents. */
#define ALPS_REPORT_MAX_CONTACTS 5

#define U1_MOUSE_REPORT_ID 0x01 /* Mouse data ReportID */
#define U1_ABSOLUTE_REPORT_ID 0x03 /* Absolute data ReportID */
#define U1_ABSOLUTE_REPORT_ID_SECD 0x02 /* FW-PTP Absolute data ReportID */
#define U1_FEATURE_REPORT_ID 0x05 /* Feature ReportID */
#define U1_SP_ABSOLUTE_REPORT_ID 0x06 /* SP (trackstick) absolute data ReportID */

#define U1_FEATURE_REPORT_LEN 0x08 /* Feature Report Length */
#define U1_FEATURE_REPORT_LEN_ALL 0x0A
#define U1_CMD_REGISTER_READ 0xD1
#define U1_CMD_REGISTER_WRITE 0xD2

#define U1_DEVTYPE_SP_SUPPORT 0x10 /* SP Support */
#define U1_DISABLE_DEV 0x01
#define U1_TP_ABS_MODE 0x02
#define U1_SP_ABS_MODE 0x80

#define ADDRESS_U1_DEV_CTRL_1 0x00800040
#define ADDRESS_U1_DEVICE_TYP 0x00800043
#define ADDRESS_U1_NUM_SENS_X 0x00800047
#define ADDRESS_U1_NUM_SENS_Y 0x00800048
#define ADDRESS_U1_PITCH_SENS_X 0x00800049
#define ADDRESS_U1_PITCH_SENS_Y 0x0080004A
#define ADDRESS_U1_RESO_DWN_ABS 0x0080004E
#define ADDRESS_U1_PAD_BTN 0x00800052
#define ADDRESS_U1_SP_BTN 0x0080009F

ALPS_STATIC_ASSERT(MAX_TOUCHES <= ALPS_REPORT_MAX_CONTACTS, "MAX_TOUCHES cannot exceed the contact slots of the device reports");

struct __attribute__((__packed__)) t4_contact_data {
    uint8_t palm;
    uint8_t x_lo;
    uint8_t x_hi;
    uint8_t y_lo;
    uint8_t y_hi;
};

struct __attribute__((__packed__)) t4_input_report {
    uint8_t reportID;
    uint8_t numContacts;
    struct t4_contact_data contact[ALPS_REPORT_MAX_CONTACTS];
    uint8_t button;
    uint8_t track[ALPS_REPORT_MAX_CONTACTS];
    uint8_t zx[ALPS_REPORT_MAX_CONTACTS], zy[ALPS_REPORT_MAX_CONTACTS];
    uint8_t palmTime[ALPS_REPORT_MAX_CONTACTS];
    uint8_t kilroy;
    uint16_t timeStamp;
};

struct __attribute__((__packed__)) u1_contact_data {
    uint8_t x_lo;
    uint8_t x_hi;
    uint8_t y_lo;
    uint8_t y_hi;
    uint8_t z;
};

struct __attribute__((__packed__)) u1_input_report {
    uint8_t reportID;
    uint8_t buttons;
    uint8_t numContacts;
    struct u1_contact_data contact[ALPS_REPORT_MAX_CONTACTS];
};

struct __attribute__((__packed__)) u1_sp_input_report {
    uint8_t reportID;
    uint8_t buttons;
    int16_t x;
    int16_t y;
    uint16_t z;
};

/* These structs are overlaid on raw device reports, so their size is part of the hardware protocol.
 * A changed packing/field type would silently shift every field after it; fail the build instead. */
ALPS_STATIC_ASSERT(sizeof(struct t4_contact_data) == 5, "t4_contact_data must be 5 bytes");
ALPS_STATIC_ASSERT(sizeof(struct t4_input_report) == 51, "t4_input_report must be 51 bytes");
ALPS_STATIC_ASSERT(sizeof(struct u1_contact_data) == 5, "u1_contact_data must be 5 bytes");
ALPS_STATIC_ASSERT(sizeof(struct u1_input_report) == 28, "u1_input_report must be 28 bytes");
ALPS_STATIC_ASSERT(sizeof(struct u1_sp_input_report) == 8, "u1_sp_input_report must be 8 bytes");

static inline uint16_t alps_le16(const void* p) {
    const uint8_t* b = (const uint8_t*)p;
    return (uint16_t)(b[0] | (b[1] << 8));
}

static inline uint32_t alps_le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void alps_put_le32(uint32_t value, uint8_t* p) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

/* T4 register packet checksum (two running sums, as in hid-alps). Register packets cover seven or eight
 * bytes; at eight 0xff bytes the second accumulator stays below 12000, so no intermediate fold is needed.
 * Longer inputs are rejected with 0 like the original, which only accepted offset + length < 50. */
static inline uint16_t alps_t4_checksum(const uint8_t* bytes, unsigned length) {
    if (length > 20)
        return 0;
    uint16_t a = 255, b = 255;
    for (unsigned i = 0; i < length; ++i) {
        a = (uint16_t)(a + bytes[i]);
        b = (uint16_t)(b + a);
    }
    a = (uint16_t)((a & 255) + (a >> 8));
    b = (uint16_t)((b & 255) + (b >> 8));
    a = (uint16_t)((a & 255) + (a >> 8));
    b = (uint16_t)((b & 255) + (b >> 8));
    return (uint16_t)((b << 8) | a);
}

/* Input reports the driver decodes, and how many bytes each needs */
enum alps_report_kind { ALPS_REPORT_NONE, ALPS_REPORT_T4_TOUCH, ALPS_REPORT_U1_TOUCH, ALPS_REPORT_U1_STICK };

static inline enum alps_report_kind alps_classify_input(bool isT4, uint32_t reportId, unsigned* size) {
    if (isT4 && reportId == T4_INPUT_REPORT_ID) {
        *size = sizeof(struct t4_input_report);
        return ALPS_REPORT_T4_TOUCH;
    }
    if (!isT4 && (reportId == U1_ABSOLUTE_REPORT_ID || reportId == U1_ABSOLUTE_REPORT_ID_SECD)) {
        *size = sizeof(struct u1_input_report);
        return ALPS_REPORT_U1_TOUCH;
    }
    if (!isT4 && reportId == U1_SP_ABSOLUTE_REPORT_ID) {
        /* z is not used, a report may end before it */
        *size = offsetof(struct u1_sp_input_report, z);
        return ALPS_REPORT_U1_STICK;
    }
    *size = 0;
    return ALPS_REPORT_NONE;
}

/* One T4 contact slot. Returns false for an empty or palm slot. y is clamped to [yMin, yMax] and inverted
 * within that range, which needs yMin <= yMax (the probed geometry guarantees it). */
static inline bool alps_t4_decode_contact(const struct t4_contact_data* slot, uint32_t yMin, uint32_t yMax,
                                          uint32_t* x, uint32_t* y) {
    *x = (uint32_t)((slot->x_hi << 8) | slot->x_lo);
    /* 0xffff denotes an empty contact in the T4 report format */
    if (!slot->palm || slot->palm >= 0x80 || *x == 0xffff)
        return false;
    uint32_t yy = (uint32_t)((slot->y_hi << 8) | slot->y_lo);
    yy = yy < yMin ? yMin : (yy > yMax ? yMax : yy);
    *y = yMax + yMin - yy;
    return true;
}

/* One U1 contact slot. Returns false when the slot has no pressure. */
static inline bool alps_u1_decode_contact(const struct u1_contact_data* slot, uint32_t* x, uint32_t* y) {
    if (!(slot->z & 0x7f))
        return false;
    *x = (uint32_t)((slot->x_hi << 8) | slot->x_lo);
    *y = (uint32_t)((slot->y_hi << 8) | slot->y_lo);
    return true;
}

/* U1 pad buttons sent on the relative-pointer path. A one-button pad clicks through the multitouch path
 * (bit 0), so only the other bits are kept for it. */
static inline uint8_t alps_u1_pad_buttons(uint8_t buttons, bool clickpad) {
    return (uint8_t)(buttons & (clickpad ? 6 : 7));
}

static inline bool alps_u1_click(uint8_t buttons, bool clickpad) {
    return clickpad && (buttons & 1);
}

/* Trackstick report: signed little-endian deltas in eighths, as in hid-alps */
static inline void alps_stick_delta(const struct u1_sp_input_report* report, int32_t* dx, int32_t* dy) {
    *dx = (int16_t)alps_le16(&report->x) / 8;
    *dy = (int16_t)alps_le16(&report->y) / 8;
}

static inline uint8_t alps_stick_buttons(const struct u1_sp_input_report* report) {
    return (uint8_t)(report->buttons & 7);
}

/* Register request packets */
static inline void alps_build_u1_request(uint32_t address, bool read, uint8_t value, uint8_t out[U1_FEATURE_REPORT_LEN]) {
    for (unsigned i = 0; i < U1_FEATURE_REPORT_LEN; ++i)
        out[i] = 0;
    out[0] = U1_FEATURE_REPORT_ID;
    out[1] = read ? U1_CMD_REGISTER_READ : U1_CMD_REGISTER_WRITE;
    alps_put_le32(address, out + 2);
    out[6] = read ? 0 : value;
    uint8_t sum = U1_FEATURE_REPORT_LEN_ALL;
    for (unsigned i = 0; i < U1_FEATURE_REPORT_LEN - 1; ++i)
        sum = (uint8_t)(sum + out[i]);
    out[7] = sum;
}

static inline void alps_build_t4_request(uint32_t address, bool read, uint8_t value, uint8_t out[T4_FEATURE_REPORT_LEN]) {
    for (unsigned i = 0; i < T4_FEATURE_REPORT_LEN; ++i)
        out[i] = 0;
    out[0] = T4_FEATURE_REPORT_ID;
    out[1] = read ? T4_CMD_REGISTER_READ : T4_CMD_REGISTER_WRITE;
    alps_put_le32(address, out + 2);
    out[6] = 1;
    out[7] = 0;
    out[8] = read ? 0 : value;
    const uint16_t sum = alps_t4_checksum(out + 1, 8);
    out[9] = (uint8_t)sum;
    out[10] = (uint8_t)(sum >> 8);
    out[11] = 0;
}

/* Bytes of a feature reply the driver validates: T4 replies carry address, size, value and checksum. */
#define ALPS_T4_REPLY_LENGTH 15u
#define ALPS_U1_REPLY_LENGTH ((unsigned)U1_FEATURE_REPORT_LEN)

static inline unsigned alps_reply_length(uint8_t reportId) {
    return reportId == T4_FEATURE_REPORT_ID ? ALPS_T4_REPLY_LENGTH : ALPS_U1_REPLY_LENGTH;
}

/* Validate a T4 register read reply of at least ALPS_T4_REPLY_LENGTH bytes */
static inline bool alps_parse_t4_reply(const uint8_t* reply, uint32_t address, uint8_t* value) {
    if (alps_le32(reply + 6) != address || alps_le16(reply + 10) != 1 || alps_le16(reply + 13) != alps_t4_checksum(reply + 6, 7))
        return false;
    *value = reply[12];
    return true;
}

/* Reply coverage for transports that fill the descriptor with writeBytes() but leave its length at
 * capacity. Bit 31 marks that writeBytes() ran at all; bits 0..14 mark the protocol prefix bytes written. */
#define ALPS_COVERAGE_WRITTEN (1U << 31)
#define ALPS_COVERAGE_BYTES 15u

static inline uint32_t alps_coverage_mask(uint64_t offset, uint64_t written) {
    uint32_t mask = ALPS_COVERAGE_WRITTEN;
    if (offset < ALPS_COVERAGE_BYTES) {
        const uint64_t limit = ALPS_COVERAGE_BYTES - offset;
        const unsigned count = (unsigned)(written < limit ? written : limit);
        mask |= ((1U << count) - 1) << offset;
    }
    return mask;
}

/* Whether a reply covers its first length bytes. Direct-mapped transports never call writeBytes() (bits
 * stays 0), then only the descriptor length counts. */
static inline bool alps_covers(uint32_t bits, uint64_t descriptorLength, unsigned length) {
    if (length > ALPS_COVERAGE_BYTES || descriptorLength < length)
        return false;
    const uint32_t prefix = (1U << length) - 1;
    return !bits || (bits & prefix) == prefix;
}

/* Sensor geometry */
struct alps_geometry {
    uint32_t xMin, xMax, yMin, yMax;
    uint32_t xActiveLenMm, yActiveLenMm;
};

/* T4: the button-less variant encodes sensor-line offsets as signed nibbles in T4_PRM_ID_CONFIG_3 */
static inline void alps_t4_geometry(bool buttonless, uint8_t config3, struct alps_geometry* g) {
    uint8_t lines_x = 20, lines_y = 12;
    if (buttonless) {
        lines_x = (uint8_t)(16 + ((config3 & 0x0F) | (config3 & 0x08 ? 0xF0 : 0)));
        lines_y = (uint8_t)(12 + (((config3 & 0xF0) >> 4) | (config3 & 0x80 ? 0xF0 : 0)));
    }
    g->xMax = lines_x * T4_COUNT_PER_ELECTRODE;
    g->xMin = T4_COUNT_PER_ELECTRODE;
    g->yMax = lines_y * T4_COUNT_PER_ELECTRODE;
    g->yMin = T4_COUNT_PER_ELECTRODE;
    g->xActiveLenMm = g->yActiveLenMm = 0;
}

/* U1: returns false for geometry the coordinate ranges cannot be derived from */
static inline bool alps_u1_geometry(uint8_t lines_x, uint8_t lines_y, uint8_t pitch_x, uint8_t pitch_y,
                                    uint8_t resolution, struct alps_geometry* g) {
    if (lines_x < 2 || lines_y < 2 || !pitch_x || !pitch_y || !resolution)
        return false;
    g->xActiveLenMm = pitch_x * (lines_x - 1U);
    g->yActiveLenMm = pitch_y * (lines_y - 1U);
    g->xMax = (uint32_t)(resolution << 2) * (lines_x - 1U);
    g->xMin = 1;
    g->yMax = (uint32_t)(resolution << 2) * (lines_y - 1U);
    g->yMin = 1;
    return true;
}

/* U1 pad button count from ADDRESS_U1_PAD_BTN: both nibbles must agree, else assume a clickpad */
static inline uint32_t alps_u1_button_count(uint8_t padButtons) {
    return (padButtons & 0x0F) == ((padButtons & 0xF0) >> 4) ? (padButtons & 0x0FU) : 1U;
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* AlpsProtocol_h */
