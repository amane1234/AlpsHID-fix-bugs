//! The pure functions of AlpsHID/AlpsProtocol.h that the core uses, on byte slices. The kext's C++ glue and the
//! host tests keep using the header; with the "test-exports" feature the functions are also exported as
//! alps_rs_* so that the tests can compare them with the header.

pub const T4_INPUT_REPORT_LEN: usize = 51;
pub const T4_FEATURE_REPORT_LEN: usize = T4_INPUT_REPORT_LEN;
pub const T4_FEATURE_REPORT_ID: u8 = 0x07;
pub const T4_CMD_REGISTER_READ: u8 = 0x08;
pub const T4_CMD_REGISTER_WRITE: u8 = 0x07;
pub const T4_INPUT_REPORT_ID: u32 = 0x09;

const T4_ADDRESS_BASE: u32 = 0xC2C0;
pub const PRM_SYS_CONFIG_1: u32 = T4_ADDRESS_BASE + 0x0002;
pub const T4_PRM_FEED_CONFIG_1: u32 = T4_ADDRESS_BASE + 0x0004;
pub const T4_PRM_FEED_CONFIG_4: u32 = T4_ADDRESS_BASE + 0x001A;
pub const T4_PRM_ID_CONFIG_3: u32 = T4_ADDRESS_BASE + 0x00B0;

pub const T4_FEEDCFG4_ADVANCED_ABS_ENABLE: u8 = 0x01;
pub const T4_I2C_ABS: u8 = 0x78;
pub const T4_COUNT_PER_ELECTRODE: u32 = 256;

/// Number of touches the driver reports to VoodooInput
pub const MAX_TOUCHES: usize = 5;
/// Contact slots of the T4/U1 reports on the wire
pub const ALPS_REPORT_MAX_CONTACTS: usize = 5;

pub const U1_ABSOLUTE_REPORT_ID: u32 = 0x03;
pub const U1_ABSOLUTE_REPORT_ID_SECD: u32 = 0x02;
pub const U1_FEATURE_REPORT_ID: u8 = 0x05;
pub const U1_SP_ABSOLUTE_REPORT_ID: u32 = 0x06;

pub const U1_FEATURE_REPORT_LEN: usize = 0x08;
const U1_FEATURE_REPORT_LEN_ALL: u8 = 0x0A;
const U1_CMD_REGISTER_READ: u8 = 0xD1;
const U1_CMD_REGISTER_WRITE: u8 = 0xD2;

pub const U1_DEVTYPE_SP_SUPPORT: u8 = 0x10;
pub const U1_DISABLE_DEV: u8 = 0x01;
pub const U1_TP_ABS_MODE: u8 = 0x02;
pub const U1_SP_ABS_MODE: u8 = 0x80;

pub const ADDRESS_U1_DEV_CTRL_1: u32 = 0x0080_0040;
pub const ADDRESS_U1_DEVICE_TYP: u32 = 0x0080_0043;
pub const ADDRESS_U1_NUM_SENS_X: u32 = 0x0080_0047;
pub const ADDRESS_U1_NUM_SENS_Y: u32 = 0x0080_0048;
pub const ADDRESS_U1_PITCH_SENS_X: u32 = 0x0080_0049;
pub const ADDRESS_U1_PITCH_SENS_Y: u32 = 0x0080_004A;
pub const ADDRESS_U1_RESO_DWN_ABS: u32 = 0x0080_004E;
pub const ADDRESS_U1_PAD_BTN: u32 = 0x0080_0052;
pub const ADDRESS_U1_SP_BTN: u32 = 0x0080_009F;

/// Byte offsets in the reports (struct t4_input_report: id, numContacts, contact[5] of 5 bytes, button, ...;
/// struct u1_input_report: id, buttons, numContacts, contact[5] of 5 bytes)
pub const T4_CONTACT_OFFSET: usize = 2;
pub const T4_BUTTON_OFFSET: usize = 2 + 5 * ALPS_REPORT_MAX_CONTACTS;
pub const U1_CONTACT_OFFSET: usize = 3;
const U1_INPUT_REPORT_LEN: usize = 3 + 5 * ALPS_REPORT_MAX_CONTACTS;
/// A stick report ends before z (offsetof(struct u1_sp_input_report, z))
const U1_STICK_REPORT_LEN: usize = 6;

const _: () = assert!(T4_BUTTON_OFFSET == 27 && U1_INPUT_REPORT_LEN == 28 && MAX_TOUCHES <= ALPS_REPORT_MAX_CONTACTS);

fn le16(b: &[u8]) -> u16 {
    b[0] as u16 | (b[1] as u16) << 8
}

fn le32(b: &[u8]) -> u32 {
    b[0] as u32 | (b[1] as u32) << 8 | (b[2] as u32) << 16 | (b[3] as u32) << 24
}

fn put_le32(value: u32, b: &mut [u8]) {
    b[0] = value as u8;
    b[1] = (value >> 8) as u8;
    b[2] = (value >> 16) as u8;
    b[3] = (value >> 24) as u8;
}

/// T4 register packet checksum (two running sums, as in hid-alps). Longer inputs than 20 bytes give 0.
pub fn alps_t4_checksum(bytes: &[u8]) -> u16 {
    if bytes.len() > 20 {
        return 0;
    }
    let (mut a, mut b) = (255u16, 255u16);
    for &byte in bytes {
        a = a.wrapping_add(byte as u16);
        b = b.wrapping_add(a);
    }
    a = (a & 255) + (a >> 8);
    b = (b & 255) + (b >> 8);
    a = (a & 255) + (a >> 8);
    b = (b & 255) + (b >> 8);
    (b << 8) | a
}

/// Input reports the driver decodes
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum ReportKind {
    T4Touch,
    U1Touch,
    U1Stick,
}

/// The kind of an input report and how many bytes it needs; None for reports the driver ignores
pub fn alps_classify_input(is_t4: bool, report_id: u32) -> Option<(ReportKind, usize)> {
    if is_t4 && report_id == T4_INPUT_REPORT_ID {
        Some((ReportKind::T4Touch, T4_INPUT_REPORT_LEN))
    } else if !is_t4 && (report_id == U1_ABSOLUTE_REPORT_ID || report_id == U1_ABSOLUTE_REPORT_ID_SECD) {
        Some((ReportKind::U1Touch, U1_INPUT_REPORT_LEN))
    } else if !is_t4 && report_id == U1_SP_ABSOLUTE_REPORT_ID {
        // z is not used, a report may end before it
        Some((ReportKind::U1Stick, U1_STICK_REPORT_LEN))
    } else {
        None
    }
}

/// One T4 contact slot (palm, x_lo, x_hi, y_lo, y_hi). None for an empty or palm slot. y is clamped to
/// [y_min, y_max] and inverted within that range, which needs y_min <= y_max (the probed geometry guarantees it).
pub fn alps_t4_decode_contact(slot: &[u8], y_min: u32, y_max: u32) -> Option<(u32, u32)> {
    let x = (slot[2] as u32) << 8 | slot[1] as u32;
    // 0xffff denotes an empty contact in the T4 report format
    if slot[0] == 0 || slot[0] >= 0x80 || x == 0xffff {
        return None;
    }
    let mut y = (slot[4] as u32) << 8 | slot[3] as u32;
    y = if y < y_min { y_min } else if y > y_max { y_max } else { y };
    Some((x, y_max.wrapping_add(y_min).wrapping_sub(y)))
}

/// One U1 contact slot (x_lo, x_hi, y_lo, y_hi, z). None when the slot has no pressure.
pub fn alps_u1_decode_contact(slot: &[u8]) -> Option<(u32, u32)> {
    if slot[4] & 0x7f == 0 {
        return None;
    }
    Some(((slot[1] as u32) << 8 | slot[0] as u32, (slot[3] as u32) << 8 | slot[2] as u32))
}

/// U1 pad buttons sent on the relative-pointer path. A one-button pad clicks through the multitouch path
/// (bit 0), so only the other bits are kept for it.
pub fn alps_u1_pad_buttons(buttons: u8, clickpad: bool) -> u8 {
    buttons & if clickpad { 6 } else { 7 }
}

pub fn alps_u1_click(buttons: u8, clickpad: bool) -> bool {
    clickpad && buttons & 1 != 0
}

/// Trackstick report: signed little-endian deltas in eighths, as in hid-alps
pub fn alps_stick_delta(report: &[u8]) -> (i32, i32) {
    (le16(&report[2..]) as i16 as i32 / 8, le16(&report[4..]) as i16 as i32 / 8)
}

pub fn alps_stick_buttons(report: &[u8]) -> u8 {
    report[1] & 7
}

pub fn alps_build_u1_request(address: u32, read: bool, value: u8, out: &mut [u8; U1_FEATURE_REPORT_LEN]) {
    *out = [0; U1_FEATURE_REPORT_LEN];
    out[0] = U1_FEATURE_REPORT_ID;
    out[1] = if read { U1_CMD_REGISTER_READ } else { U1_CMD_REGISTER_WRITE };
    put_le32(address, &mut out[2..]);
    out[6] = if read { 0 } else { value };
    let mut sum = U1_FEATURE_REPORT_LEN_ALL;
    for &byte in &out[..U1_FEATURE_REPORT_LEN - 1] {
        sum = sum.wrapping_add(byte);
    }
    out[7] = sum;
}

pub fn alps_build_t4_request(address: u32, read: bool, value: u8, out: &mut [u8; T4_FEATURE_REPORT_LEN]) {
    *out = [0; T4_FEATURE_REPORT_LEN];
    out[0] = T4_FEATURE_REPORT_ID;
    out[1] = if read { T4_CMD_REGISTER_READ } else { T4_CMD_REGISTER_WRITE };
    put_le32(address, &mut out[2..]);
    out[6] = 1;
    out[7] = 0;
    out[8] = if read { 0 } else { value };
    let sum = alps_t4_checksum(&out[1..9]);
    out[9] = sum as u8;
    out[10] = (sum >> 8) as u8;
    out[11] = 0;
}

/// Bytes of a feature reply the driver validates: T4 replies carry address, size, value and checksum.
pub const ALPS_T4_REPLY_LENGTH: u32 = 15;
pub const ALPS_U1_REPLY_LENGTH: u32 = U1_FEATURE_REPORT_LEN as u32;

pub fn alps_reply_length(report_id: u8) -> u32 {
    if report_id == T4_FEATURE_REPORT_ID {
        ALPS_T4_REPLY_LENGTH
    } else {
        ALPS_U1_REPLY_LENGTH
    }
}

/// Validate a T4 register read reply of at least ALPS_T4_REPLY_LENGTH bytes; returns the value
pub fn alps_parse_t4_reply(reply: &[u8], address: u32) -> Option<u8> {
    if le32(&reply[6..]) != address || le16(&reply[10..]) != 1 || le16(&reply[13..]) != alps_t4_checksum(&reply[6..13]) {
        return None;
    }
    Some(reply[12])
}

/// Sensor geometry
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
#[repr(C)]
pub struct alps_geometry {
    pub x_min: u32,
    pub x_max: u32,
    pub y_min: u32,
    pub y_max: u32,
    pub x_active_len_mm: u32,
    pub y_active_len_mm: u32,
}

/// T4: the button-less variant encodes sensor-line offsets as signed nibbles in T4_PRM_ID_CONFIG_3
pub fn alps_t4_geometry(buttonless: bool, config3: u8) -> alps_geometry {
    let (mut lines_x, mut lines_y) = (20u8, 12u8);
    if buttonless {
        let c = config3 as u32;
        lines_x = (16 + ((c & 0x0F) | if c & 0x08 != 0 { 0xF0 } else { 0 })) as u8;
        lines_y = (12 + (((c & 0xF0) >> 4) | if c & 0x80 != 0 { 0xF0 } else { 0 })) as u8;
    }
    alps_geometry {
        x_max: lines_x as u32 * T4_COUNT_PER_ELECTRODE,
        x_min: T4_COUNT_PER_ELECTRODE,
        y_max: lines_y as u32 * T4_COUNT_PER_ELECTRODE,
        y_min: T4_COUNT_PER_ELECTRODE,
        x_active_len_mm: 0,
        y_active_len_mm: 0,
    }
}

/// U1: None for geometry the coordinate ranges cannot be derived from
pub fn alps_u1_geometry(lines_x: u8, lines_y: u8, pitch_x: u8, pitch_y: u8, resolution: u8) -> Option<alps_geometry> {
    if lines_x < 2 || lines_y < 2 || pitch_x == 0 || pitch_y == 0 || resolution == 0 {
        return None;
    }
    let (lx, ly) = (lines_x as u32 - 1, lines_y as u32 - 1);
    Some(alps_geometry {
        x_active_len_mm: pitch_x as u32 * lx,
        y_active_len_mm: pitch_y as u32 * ly,
        x_max: ((resolution as u32) << 2) * lx,
        x_min: 1,
        y_max: ((resolution as u32) << 2) * ly,
        y_min: 1,
    })
}

/// U1 pad button count from ADDRESS_U1_PAD_BTN: both nibbles must agree, else assume a clickpad
pub fn alps_u1_button_count(pad_buttons: u8) -> u32 {
    if pad_buttons & 0x0F == (pad_buttons & 0xF0) >> 4 {
        (pad_buttons & 0x0F) as u32
    } else {
        1
    }
}

#[cfg(feature = "test-exports")]
mod exports {
    use super::*;
    use core::slice;

    #[no_mangle]
    pub unsafe extern "C" fn alps_rs_t4_checksum(bytes: *const u8, length: u32) -> u16 {
        if length > 20 {
            return 0;
        }
        alps_t4_checksum(unsafe { slice::from_raw_parts(bytes, length as usize) })
    }

    #[no_mangle]
    pub unsafe extern "C" fn alps_rs_t4_decode_contact(slot: *const u8, y_min: u32, y_max: u32, x: *mut u32, y: *mut u32) -> bool {
        match alps_t4_decode_contact(unsafe { slice::from_raw_parts(slot, 5) }, y_min, y_max) {
            Some((px, py)) => {
                // SAFETY: the test passes two writable u32
                unsafe {
                    *x = px;
                    *y = py;
                }
                true
            }
            None => false,
        }
    }

    #[no_mangle]
    pub unsafe extern "C" fn alps_rs_u1_decode_contact(slot: *const u8, x: *mut u32, y: *mut u32) -> bool {
        match alps_u1_decode_contact(unsafe { slice::from_raw_parts(slot, 5) }) {
            Some((px, py)) => {
                // SAFETY: the test passes two writable u32
                unsafe {
                    *x = px;
                    *y = py;
                }
                true
            }
            None => false,
        }
    }

    #[no_mangle]
    pub extern "C" fn alps_rs_u1_pad_buttons(buttons: u8, clickpad: bool) -> u8 {
        alps_u1_pad_buttons(buttons, clickpad)
    }

    #[no_mangle]
    pub extern "C" fn alps_rs_u1_click(buttons: u8, clickpad: bool) -> bool {
        alps_u1_click(buttons, clickpad)
    }

    #[no_mangle]
    pub unsafe extern "C" fn alps_rs_stick(report: *const u8, dx: *mut i32, dy: *mut i32, buttons: *mut u8) {
        let report = unsafe { slice::from_raw_parts(report, 6) };
        let (x, y) = alps_stick_delta(report);
        unsafe {
            *dx = x;
            *dy = y;
            *buttons = alps_stick_buttons(report);
        }
    }

    #[no_mangle]
    pub unsafe extern "C" fn alps_rs_build_u1_request(address: u32, read: bool, value: u8, out: *mut u8) {
        alps_build_u1_request(address, read, value, unsafe { &mut *(out as *mut [u8; U1_FEATURE_REPORT_LEN]) });
    }

    #[no_mangle]
    pub unsafe extern "C" fn alps_rs_build_t4_request(address: u32, read: bool, value: u8, out: *mut u8) {
        alps_build_t4_request(address, read, value, unsafe { &mut *(out as *mut [u8; T4_FEATURE_REPORT_LEN]) });
    }

    #[no_mangle]
    pub extern "C" fn alps_rs_reply_length(report_id: u8) -> u32 {
        alps_reply_length(report_id)
    }

    #[no_mangle]
    pub unsafe extern "C" fn alps_rs_parse_t4_reply(reply: *const u8, address: u32, value: *mut u8) -> bool {
        match alps_parse_t4_reply(unsafe { slice::from_raw_parts(reply, T4_FEATURE_REPORT_LEN) }, address) {
            Some(v) => {
                // SAFETY: the test passes a writable byte
                unsafe { *value = v };
                true
            }
            None => false,
        }
    }

    #[no_mangle]
    pub unsafe extern "C" fn alps_rs_t4_geometry(buttonless: bool, config3: u8, g: *mut alps_geometry) {
        unsafe { *g = alps_t4_geometry(buttonless, config3) };
    }

    #[no_mangle]
    pub unsafe extern "C" fn alps_rs_u1_geometry(lx: u8, ly: u8, px: u8, py: u8, resolution: u8, g: *mut alps_geometry) -> bool {
        match alps_u1_geometry(lx, ly, px, py, resolution) {
            Some(v) => {
                // SAFETY: the test passes a writable alps_geometry
                unsafe { *g = v };
                true
            }
            None => false,
        }
    }

    #[no_mangle]
    pub extern "C" fn alps_rs_u1_button_count(pad_buttons: u8) -> u32 {
        alps_u1_button_count(pad_buttons)
    }

    /// 0 none, 1 T4 touch, 2 U1 touch, 3 U1 stick
    #[no_mangle]
    pub unsafe extern "C" fn alps_rs_classify(is_t4: bool, report_id: u32, size: *mut u32) -> u32 {
        let (code, n) = match alps_classify_input(is_t4, report_id) {
            Some((ReportKind::T4Touch, n)) => (1, n as u32),
            Some((ReportKind::U1Touch, n)) => (2, n as u32),
            Some((ReportKind::U1Stick, n)) => (3, n as u32),
            None => (0, 0),
        };
        // SAFETY: the test passes a writable u32
        unsafe { *size = n };
        code
    }
}
