/* Differential test: the protocol helpers of the Rust core (alps_rs_*, built with the test-exports feature) against
 * AlpsProtocol.h, which the kext's C++ glue and the other host tests use. */
#include "AlpsProtocol.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint16_t alps_rs_t4_checksum(const uint8_t* bytes, uint32_t length);
bool alps_rs_t4_decode_contact(const uint8_t* slot, uint32_t y_min, uint32_t y_max, uint32_t* x, uint32_t* y);
bool alps_rs_u1_decode_contact(const uint8_t* slot, uint32_t* x, uint32_t* y);
uint8_t alps_rs_u1_pad_buttons(uint8_t buttons, bool clickpad);
bool alps_rs_u1_click(uint8_t buttons, bool clickpad);
void alps_rs_stick(const uint8_t* report, int32_t* dx, int32_t* dy, uint8_t* buttons);
void alps_rs_build_u1_request(uint32_t address, bool read, uint8_t value, uint8_t* out);
void alps_rs_build_t4_request(uint32_t address, bool read, uint8_t value, uint8_t* out);
uint32_t alps_rs_reply_length(uint8_t report_id);
bool alps_rs_parse_t4_reply(const uint8_t* reply, uint32_t address, uint8_t* value);
void alps_rs_t4_geometry(bool buttonless, uint8_t config3, struct alps_geometry* g);
bool alps_rs_u1_geometry(uint8_t lx, uint8_t ly, uint8_t px, uint8_t py, uint8_t resolution, struct alps_geometry* g);
uint32_t alps_rs_u1_button_count(uint8_t pad_buttons);
uint32_t alps_rs_classify(bool is_t4, uint32_t report_id, uint32_t* size);

static unsigned long checks, failures;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; if (failures < 20) printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static uint64_t state = 0x9E3779B97F4A7C15ULL;
static uint32_t rnd(void) {
    state ^= state << 13; state ^= state >> 7; state ^= state << 17;
    return (uint32_t)(state >> 16);
}

int main(void) {
    /* every checksum input of up to two bytes, then random ones up to and beyond the 20 byte limit */
    for (unsigned a = 0; a < 256; a++) {
        uint8_t one[1] = {(uint8_t)a};
        CHECK(alps_rs_t4_checksum(one, 1) == alps_t4_checksum(one, 1));
        for (unsigned b = 0; b < 256; b++) {
            uint8_t two[2] = {(uint8_t)a, (uint8_t)b};
            CHECK(alps_rs_t4_checksum(two, 2) == alps_t4_checksum(two, 2));
        }
    }
    for (int i = 0; i < 200000; i++) {
        uint8_t bytes[24];
        for (unsigned j = 0; j < sizeof(bytes); j++) bytes[j] = (uint8_t)(rnd() % 4 ? rnd() : 0xff);
        unsigned length = rnd() % 25;
        CHECK(alps_rs_t4_checksum(bytes, length) == alps_t4_checksum(bytes, length));
    }

    /* contact decoding: random slots with edge values, random Y ranges including min > max */
    for (int i = 0; i < 2000000; i++) {
        uint8_t slot[5];
        for (int j = 0; j < 5; j++) slot[j] = (uint8_t)(rnd() % 3 ? rnd() : (rnd() % 2 ? 0xff : 0));
        uint32_t y_min = rnd() % 3 ? rnd() % 5000 : rnd(), y_max = rnd() % 3 ? rnd() % 5000 : rnd();
        uint32_t cx = 1, cy = 2, rx = 3, ry = 4;
        bool c = alps_t4_decode_contact((const struct t4_contact_data*)slot, y_min, y_max, &cx, &cy);
        bool r = alps_rs_t4_decode_contact(slot, y_min, y_max, &rx, &ry);
        CHECK(c == r);
        if (c && r) CHECK(cx == rx && cy == ry);
        c = alps_u1_decode_contact((const struct u1_contact_data*)slot, &cx, &cy);
        r = alps_rs_u1_decode_contact(slot, &rx, &ry);
        CHECK(c == r);
        if (c && r) CHECK(cx == rx && cy == ry);
    }

    /* buttons, trackstick */
    for (unsigned b = 0; b < 256; b++)
        for (int clickpad = 0; clickpad < 2; clickpad++) {
            CHECK(alps_rs_u1_pad_buttons((uint8_t)b, clickpad) == alps_u1_pad_buttons((uint8_t)b, clickpad));
            CHECK(alps_rs_u1_click((uint8_t)b, clickpad) == alps_u1_click((uint8_t)b, clickpad));
        }
    for (int i = 0; i < 1000000; i++) {
        uint8_t report[8];
        for (int j = 0; j < 8; j++) report[j] = (uint8_t)(rnd() % 3 ? rnd() : (rnd() % 2 ? 0xff : 0x80));
        int32_t dx, dy, rdx, rdy;
        uint8_t rb;
        alps_stick_delta((const struct u1_sp_input_report*)report, &dx, &dy);
        alps_rs_stick(report, &rdx, &rdy, &rb);
        CHECK(dx == rdx && dy == rdy && rb == alps_stick_buttons((const struct u1_sp_input_report*)report));
    }

    /* requests and replies */
    for (int i = 0; i < 500000; i++) {
        uint32_t address = rnd();
        uint8_t value = (uint8_t)rnd();
        bool read = rnd() & 1;
        uint8_t c1[U1_FEATURE_REPORT_LEN], r1[U1_FEATURE_REPORT_LEN];
        alps_build_u1_request(address, read, value, c1);
        alps_rs_build_u1_request(address, read, value, r1);
        CHECK(!memcmp(c1, r1, sizeof(c1)));
        uint8_t c4[T4_FEATURE_REPORT_LEN], r4[T4_FEATURE_REPORT_LEN];
        memset(c4, 0xAA, sizeof(c4)); memset(r4, 0x55, sizeof(r4));
        alps_build_t4_request(address, read, value, c4);
        alps_rs_build_t4_request(address, read, value, r4);
        CHECK(!memcmp(c4, r4, sizeof(c4)));
        /* a reply made from the request, sometimes corrupted */
        uint8_t reply[T4_FEATURE_REPORT_LEN];
        memcpy(reply, c4, sizeof(reply));
        alps_put_le32(address, reply + 6);
        reply[10] = rnd() % 8 ? 1 : (uint8_t)rnd(); reply[11] = rnd() % 8 ? 0 : (uint8_t)rnd();
        reply[12] = (uint8_t)rnd();
        uint16_t sum = alps_t4_checksum(reply + 6, 7);
        if (rnd() % 8) { reply[13] = (uint8_t)sum; reply[14] = (uint8_t)(sum >> 8); } else { reply[13] = (uint8_t)rnd(); reply[14] = (uint8_t)rnd(); }
        uint32_t asked = rnd() % 8 ? address : rnd();
        uint8_t cv = 0, rv = 0;
        bool c = alps_parse_t4_reply(reply, asked, &cv);
        bool r = alps_rs_parse_t4_reply(reply, asked, &rv);
        CHECK(c == r);
        if (c && r) CHECK(cv == rv);
    }
    for (unsigned id = 0; id < 256; id++) CHECK(alps_rs_reply_length((uint8_t)id) == alps_reply_length((uint8_t)id));

    /* geometry: every CONFIG_3 value, and U1 geometry over small and edge values */
    for (unsigned c3 = 0; c3 < 256; c3++)
        for (int bl = 0; bl < 2; bl++) {
            struct alps_geometry c, r;
            memset(&c, 0, sizeof(c)); memset(&r, 0xff, sizeof(r));
            alps_t4_geometry(bl, (uint8_t)c3, &c);
            alps_rs_t4_geometry(bl, (uint8_t)c3, &r);
            CHECK(!memcmp(&c, &r, sizeof(c)));
        }
    static const uint8_t edge[] = {0, 1, 2, 3, 20, 100, 127, 128, 254, 255};
    for (unsigned a = 0; a < sizeof(edge); a++)
        for (unsigned b = 0; b < sizeof(edge); b++)
            for (unsigned c = 0; c < sizeof(edge); c++)
                for (unsigned d = 0; d < sizeof(edge); d++)
                    for (unsigned e = 0; e < sizeof(edge); e++) {
                        struct alps_geometry g1, g2;
                        memset(&g1, 0, sizeof(g1)); memset(&g2, 0, sizeof(g2));
                        bool c1 = alps_u1_geometry(edge[a], edge[b], edge[c], edge[d], edge[e], &g1);
                        bool c2 = alps_rs_u1_geometry(edge[a], edge[b], edge[c], edge[d], edge[e], &g2);
                        CHECK(c1 == c2);
                        if (c1 && c2) CHECK(!memcmp(&g1, &g2, sizeof(g1)));
                    }
    for (unsigned b = 0; b < 256; b++) CHECK(alps_rs_u1_button_count((uint8_t)b) == alps_u1_button_count((uint8_t)b));

    /* report classification */
    for (int t4 = 0; t4 < 2; t4++)
        for (uint32_t id = 0; id < 300; id++) {
            unsigned csize = 99;
            uint32_t rsize = 99;
            enum alps_report_kind kind = alps_classify_input(t4, id, &csize);
            uint32_t rkind = alps_rs_classify(t4, id, &rsize);
            CHECK((uint32_t)kind == rkind && csize == rsize);
        }

    printf("rust protocol: %lu checks, %lu failures\n", checks, failures);
    return failures != 0;
}
