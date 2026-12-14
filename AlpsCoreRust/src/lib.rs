//! AlpsCore in Rust.
//!
//! The functions of AlpsHID/AlpsCore.c with the same C ABI (AlpsCore.h): device setup and retry, power and wake
//! recovery, the input state, the lid and touchpad switches and the delivery queue. The structs mirror the C ones
//! (the layout is asserted below). no_std, no allocation of its own (delivery records come from ops.alloc),
//! no globals.
//!
//! Re-entrancy: client callbacks may call back into the core, so no Rust reference to the core or to any of its
//! fields is kept across a call into the platform; everything goes through the raw pointer. C bool fields are
//! bytes here, tested against 0: another value in a Rust bool would be undefined behaviour.
//!
//! The only thing the core needs from C besides the platform ops is alps_core_log() (AlpsCoreLog.c): ops.log takes
//! a va_list, which Rust cannot build.
#![cfg_attr(not(test), no_std)]
#![allow(non_camel_case_types, clippy::missing_safety_doc)]

use core::ffi::{c_char, c_int, c_uint, c_void};
use core::mem::{offset_of, size_of};
use core::ptr::{self, addr_of, addr_of_mut, null_mut};
use core::sync::atomic::{AtomicPtr, AtomicU32, AtomicU64, AtomicU8, Ordering};

mod protocol;
pub use protocol::*;

extern "C" {
    /// AlpsCoreLog.c: forwards to ops.log (when set) with a va_list
    fn alps_core_log(core: *mut alps_core, fmt: *const c_char, ...);
}

macro_rules! log {
    ($core:expr, $fmt:literal $(, $arg:expr)*) => {
        alps_core_log($core, $fmt.as_ptr() $(, $arg)*)
    };
}

pub const ALPS_VENDOR: u32 = 0x44e;
pub const CIRQUE_VENDOR: u32 = 0x0488;

pub const ALPS_OK: c_int = 0;
pub const ALPS_E_BADARG: c_int = -1;
pub const ALPS_E_IO: c_int = -2;
pub const ALPS_E_GENERIC: c_int = -3;

pub const ALPS_DEV_U1: u32 = 0;
pub const ALPS_DEV_T4: u32 = 1;
pub const ALPS_DEV_UNSUPPORTED: u32 = 2;

pub const ALPS_LID_OPEN: u32 = 0;
pub const ALPS_LID_CLOSED: u32 = 1;
pub const ALPS_LID_UNKNOWN: u32 = 2;

pub const ALPS_ACTION_INITIAL_START: u32 = 0;
pub const ALPS_ACTION_POWER_ON: u32 = 1;
pub const ALPS_ACTION_POWER_OFF: u32 = 2;
pub const ALPS_ACTION_STOP: u32 = 3;

const HID_PRODUCT_ID_U1_DUAL: u32 = 0x120B;
const HID_PRODUCT_ID_T4_BTNLESS: u32 = 0x120C;
const HID_PRODUCT_ID_G1: u32 = 0x120D;
const HID_PRODUCT_ID_U1: u32 = 0x1209;
const HID_PRODUCT_ID_U1_UNICORN_LEGACY: u32 = 0x121E;
const HID_PRODUCT_ID_U1_OLDMAN: u32 = 0x1215;
const HID_PRODUCT_ID_T4_USB: u32 = 0x1216;
const HID_PRODUCT_ID_T4_USB_2: u32 = 0x1217;
const HID_PRODUCT_ID_T4_USB_3: u32 = 0x120f;
const HID_PRODUCT_ID_T4_USB_4: u32 = 0x1218;
const HID_PRODUCT_ID_U1_PTP_1: u32 = 0x1207;
const HID_PRODUCT_ID_U1_PTP_2: u32 = 0x120A;
const HID_PRODUCT_ID_U1_DUAL_PTP: u32 = 0x121F;
const HID_PRODUCT_ID_U1_DUAL_3BTN_PTP: u32 = 0x1220;
const HID_PRODUCT_ID_U1_1222: u32 = 0x1222;

// ---- the C structs ----

#[repr(C)]
#[derive(Clone, Copy)]
pub struct alps_contact {
    pub timestamp: u64,
    pub valid: u8,
    pub button_down: u8,
    pub active: u8,
    pub thumb: u8,
    pub x: u32,
    pub y: u32,
    pub prev_x: u32,
    pub prev_y: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct alps_touch_event {
    pub timestamp: u64,
    pub contacts: [alps_contact; MAX_TOUCHES],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct alps_pointer_event {
    pub timestamp: u64,
    pub dx: i32,
    pub dy: i32,
    pub buttons: i32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct alps_delivery {
    pub next: *mut alps_delivery,
    pub client: *mut c_void,
    pub touch: u8,
    pub pointer: u8,
    pub contacts: alps_touch_event,
    pub relative: alps_pointer_event,
}

type Ctx = *mut c_void;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct alps_core_ops {
    pub ctx: Ctx,
    pub lock: Option<unsafe extern "C" fn(Ctx)>,
    pub unlock: Option<unsafe extern "C" fn(Ctx)>,
    pub alloc: Option<unsafe extern "C" fn(Ctx, usize) -> *mut c_void>,
    pub release_memory: Option<unsafe extern "C" fn(Ctx, *mut c_void, usize)>,
    pub client_retain: Option<unsafe extern "C" fn(Ctx, *mut c_void)>,
    pub client_release: Option<unsafe extern "C" fn(Ctx, *mut c_void)>,
    pub send_touch: Option<unsafe extern "C" fn(Ctx, *mut c_void, *const alps_touch_event)>,
    pub send_pointer: Option<unsafe extern "C" fn(Ctx, *mut c_void, *const alps_pointer_event)>,
    pub feature_begin: Option<unsafe extern "C" fn(Ctx, usize) -> c_int>,
    pub feature_data: Option<unsafe extern "C" fn(Ctx) -> *mut u8>,
    pub feature_send: Option<unsafe extern "C" fn(Ctx, u8) -> c_int>,
    pub feature_begin_reply: Option<unsafe extern "C" fn(Ctx, usize)>,
    pub feature_receive: Option<unsafe extern "C" fn(Ctx, u8) -> c_int>,
    pub feature_covers: Option<unsafe extern "C" fn(Ctx, c_uint) -> bool>,
    pub lid_query: Option<unsafe extern "C" fn(Ctx) -> bool>,
    pub sleep_ms: Option<unsafe extern "C" fn(Ctx, u32)>,
    pub schedule_wake: Option<unsafe extern "C" fn(Ctx, u32) -> c_int>,
    pub cancel_wake: Option<unsafe extern "C" fn(Ctx)>,
    pub close_interface: Option<unsafe extern "C" fn(Ctx)>,
    pub set_geometry: Option<unsafe extern "C" fn(Ctx, u32, u32, u32, u32)>,
    /// takes a va_list: only AlpsCoreLog.c calls it
    pub log: Option<unsafe extern "C" fn()>,
}

#[repr(C)]
pub struct alps_core {
    pub ops: alps_core_ops,

    // Set once by the platform before alps_core_start_device()
    pub dev_type: u32,
    pub product_id: u32,
    pub has_interface: u8,
    pub max_after_typing: u64,

    // Recovery context only
    pub power_state: u32,
    pub wake_attempt: c_uint,
    pub geometry_valid: u8,
    pub t4_y_max: u32,
    pub t4_y_min: u32,
    pub u1_button_count: u32,
    pub has_stick: u8,

    // Atomic
    pub lid_state: c_uint,
    pub ready: u8,
    pub touchpad_disabled: u8,
    pub key_time: u64,

    // Guarded by the lock
    pub client: *mut c_void,
    pub contacts: [alps_contact; MAX_TOUCHES],
    pub input_timestamp: u64,
    pub previous_thumb: c_int,
    pub pad_buttons: u8,
    pub stick_buttons: u8,
    pub sent_buttons: u8,
    pub lid_released: u8,
    pub touchpad_released: u8,
    pub first_delivery: alps_delivery,
    pub release_delivery: alps_delivery,
    pub delivery_head: *mut alps_delivery,
    pub delivery_tail: *mut alps_delivery,
    pub delivering: u8,
}

// The layout of AlpsCore.h on LP64 (numbers from a C compiler)
const _: () = {
    assert!(size_of::<alps_contact>() == 32 && offset_of!(alps_contact, valid) == 8);
    assert!(offset_of!(alps_contact, x) == 12 && offset_of!(alps_contact, prev_y) == 24);
    assert!(size_of::<alps_touch_event>() == 168 && offset_of!(alps_touch_event, contacts) == 8);
    assert!(size_of::<alps_pointer_event>() == 24 && offset_of!(alps_pointer_event, buttons) == 16);
    assert!(size_of::<alps_delivery>() == 216);
    assert!(offset_of!(alps_delivery, client) == 8 && offset_of!(alps_delivery, touch) == 16);
    assert!(offset_of!(alps_delivery, contacts) == 24 && offset_of!(alps_delivery, relative) == 192);
    assert!(size_of::<alps_core_ops>() == 176);
    assert!(offset_of!(alps_core_ops, lock) == 8 && offset_of!(alps_core_ops, alloc) == 24);
    assert!(offset_of!(alps_core_ops, send_touch) == 56 && offset_of!(alps_core_ops, feature_begin) == 72);
    assert!(offset_of!(alps_core_ops, lid_query) == 120 && offset_of!(alps_core_ops, log) == 168);
    assert!(size_of::<alps_core>() == 896);
    assert!(offset_of!(alps_core, dev_type) == 176 && offset_of!(alps_core, product_id) == 180);
    assert!(offset_of!(alps_core, has_interface) == 184 && offset_of!(alps_core, max_after_typing) == 192);
    assert!(offset_of!(alps_core, power_state) == 200 && offset_of!(alps_core, wake_attempt) == 204);
    assert!(offset_of!(alps_core, geometry_valid) == 208 && offset_of!(alps_core, t4_y_max) == 212);
    assert!(offset_of!(alps_core, t4_y_min) == 216 && offset_of!(alps_core, u1_button_count) == 220);
    assert!(offset_of!(alps_core, has_stick) == 224 && offset_of!(alps_core, lid_state) == 228);
    assert!(offset_of!(alps_core, ready) == 232 && offset_of!(alps_core, touchpad_disabled) == 233);
    assert!(offset_of!(alps_core, key_time) == 240 && offset_of!(alps_core, client) == 248);
    assert!(offset_of!(alps_core, contacts) == 256 && offset_of!(alps_core, input_timestamp) == 416);
    assert!(offset_of!(alps_core, previous_thumb) == 424 && offset_of!(alps_core, pad_buttons) == 428);
    assert!(offset_of!(alps_core, stick_buttons) == 429 && offset_of!(alps_core, sent_buttons) == 430);
    assert!(offset_of!(alps_core, lid_released) == 431 && offset_of!(alps_core, touchpad_released) == 432);
    assert!(offset_of!(alps_core, first_delivery) == 440 && offset_of!(alps_core, release_delivery) == 656);
    assert!(offset_of!(alps_core, delivery_head) == 872 && offset_of!(alps_core, delivery_tail) == 880);
    assert!(offset_of!(alps_core, delivering) == 888);
    assert!(cfg!(target_pointer_width = "64") && cfg!(target_endian = "little"));
};

// ---- field access without references ----

macro_rules! f {
    ($core:expr, $($field:tt)+) => { (*$core).$($field)+ };
}

unsafe fn atomic_u8<'a>(p: *mut u8) -> &'a AtomicU8 {
    unsafe { AtomicU8::from_ptr(p) }
}

unsafe fn set_ready(core: *mut alps_core, value: bool) {
    unsafe { atomic_u8(addr_of_mut!((*core).ready)).store(value as u8, Ordering::Release) }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_is_ready(core: *const alps_core) -> bool {
    unsafe { atomic_u8(addr_of!((*core).ready) as *mut u8).load(Ordering::Acquire) != 0 }
}

unsafe fn lock(core: *mut alps_core) {
    unsafe {
        if let Some(op) = f!(core, ops.lock) {
            op(f!(core, ops.ctx));
        }
    }
}

unsafe fn unlock(core: *mut alps_core) {
    unsafe {
        if let Some(op) = f!(core, ops.unlock) {
            op(f!(core, ops.ctx));
        }
    }
}

#[no_mangle]
pub extern "C" fn alps_vendor_supported(vendor: u32) -> bool {
    vendor == ALPS_VENDOR || vendor == CIRQUE_VENDOR
}

#[no_mangle]
pub extern "C" fn alps_dev_type_for_product(product: u32) -> u32 {
    match product {
        HID_PRODUCT_ID_T4_USB
        | HID_PRODUCT_ID_T4_USB_2
        | HID_PRODUCT_ID_T4_USB_3
        | HID_PRODUCT_ID_T4_USB_4
        | HID_PRODUCT_ID_G1
        | HID_PRODUCT_ID_T4_BTNLESS => ALPS_DEV_T4,
        HID_PRODUCT_ID_U1
        | HID_PRODUCT_ID_U1_OLDMAN
        | HID_PRODUCT_ID_U1_UNICORN_LEGACY
        | HID_PRODUCT_ID_U1_DUAL
        | HID_PRODUCT_ID_U1_DUAL_PTP
        | HID_PRODUCT_ID_U1_PTP_1
        | HID_PRODUCT_ID_U1_PTP_2
        | HID_PRODUCT_ID_U1_DUAL_3BTN_PTP
        | HID_PRODUCT_ID_U1_1222 => ALPS_DEV_U1,
        _ => ALPS_DEV_UNSUPPORTED,
    }
}

/// Resets all state. ops must be complete.
#[no_mangle]
pub unsafe extern "C" fn alps_core_init(core: *mut alps_core, ops: *const alps_core_ops) {
    if core.is_null() || ops.is_null() {
        return;
    }
    unsafe {
        ptr::write_bytes(core as *mut u8, 0, size_of::<alps_core>());
        ptr::copy_nonoverlapping(ops, addr_of_mut!((*core).ops), 1);
        f!(core, dev_type) = ALPS_DEV_U1;
        f!(core, power_state) = ALPS_ACTION_INITIAL_START;
        f!(core, t4_y_min) = T4_COUNT_PER_ELECTRODE;
        f!(core, previous_thumb) = -1;
        f!(core, lid_state) = ALPS_LID_UNKNOWN;
    }
}

// ---- feature report exchange ----

/// Writes the request (and for a read fetches and validates the reply into bytes). The order matters:
/// the reply area is cleared before it is requested, so an empty or short reply cannot be mistaken for
/// stale data, and only the bytes the transport proved to have written are used.
unsafe fn exchange_feature(core: *mut alps_core, id: u8, bytes: *mut u8, size: usize, read: bool) -> c_int {
    unsafe {
        if f!(core, has_interface) == 0 || bytes.is_null() || size == 0 {
            return ALPS_E_BADARG;
        }
        let ctx = f!(core, ops.ctx);
        let (Some(begin), Some(data_of), Some(send), Some(begin_reply), Some(receive), Some(covers)) = (
            f!(core, ops.feature_begin),
            f!(core, ops.feature_data),
            f!(core, ops.feature_send),
            f!(core, ops.feature_begin_reply),
            f!(core, ops.feature_receive),
            f!(core, ops.feature_covers),
        ) else {
            return ALPS_E_GENERIC;
        };

        let mut ret = begin(ctx, size);
        if ret != ALPS_OK {
            return ret;
        }
        let mut data = data_of(ctx);
        if data.is_null() {
            return ALPS_E_GENERIC;
        }
        ptr::copy_nonoverlapping(bytes, data, size);
        ret = send(ctx, id);
        if ret != ALPS_OK || !read {
            return ret;
        }

        begin_reply(ctx, size);
        ret = receive(ctx, id);
        if ret != ALPS_OK {
            return ret;
        }
        // Some transports leave the descriptor length at capacity: coverage tells what was really written
        let needed = alps_reply_length(id);
        // Fetch the bytes again: the platform may have replaced its buffer while preparing the reply
        data = data_of(ctx);
        if data.is_null() {
            return ALPS_E_GENERIC;
        }
        if needed as usize > size || !covers(ctx, needed) || *data != id {
            return ALPS_E_IO;
        }
        ptr::copy_nonoverlapping(data, bytes, needed as usize);
        ALPS_OK
    }
}

// ---- register I/O ----

unsafe fn u1_read_write_register(core: *mut alps_core, address: u32, read_val: *mut u8, write_val: u8, read: bool) -> c_int {
    unsafe {
        if f!(core, has_interface) == 0 || (read && read_val.is_null()) {
            return ALPS_E_BADARG;
        }
        let mut input = [0u8; U1_FEATURE_REPORT_LEN];
        alps_build_u1_request(address, read, write_val, &mut input);
        let ret = exchange_feature(core, U1_FEATURE_REPORT_ID, input.as_mut_ptr(), input.len(), read);
        if ret == ALPS_OK && read {
            *read_val = input[6];
        }
        ret
    }
}

unsafe fn t4_read_write_register(core: *mut alps_core, address: u32, read_val: *mut u8, write_val: u8, read: bool) -> c_int {
    unsafe {
        if f!(core, has_interface) == 0 || (read && read_val.is_null()) {
            return ALPS_E_BADARG;
        }
        let mut input = [0u8; T4_FEATURE_REPORT_LEN];
        alps_build_t4_request(address, read, write_val, &mut input);
        let ret = exchange_feature(core, T4_FEATURE_REPORT_ID, input.as_mut_ptr(), input.len(), read);
        if ret != ALPS_OK || !read {
            return ret;
        }
        match alps_parse_t4_reply(&input, address) {
            Some(value) => {
                *read_val = value;
                ALPS_OK
            }
            None => {
                log!(core, c"invalid T4 reply for register %x\n", address as c_uint);
                ALPS_E_IO
            }
        }
    }
}

// ---- device setup ----

#[derive(Default)]
struct AlpsDev {
    has_sp: u8,
    sp_btn_info: u8,
    x_active_len_mm: u32,
    y_active_len_mm: u32,
    x_max: u32,
    y_max: u32,
    x_min: u32,
    y_min: u32,
    btn_cnt: u32,
}

/// The register accesses of the T4 setup; returns the first failing status
unsafe fn t4_probe(core: *mut alps_core, pri: &mut AlpsDev) -> c_int {
    unsafe {
        let mut tmp = 0u8;
        if f!(core, geometry_valid) == 0 {
            let buttonless = f!(core, product_id) == HID_PRODUCT_ID_T4_BTNLESS;
            if buttonless {
                let ret = t4_read_write_register(core, T4_PRM_ID_CONFIG_3, &mut tmp, 0, true);
                if ret != ALPS_OK {
                    log!(core, c"failed T4_PRM_ID_CONFIG_3 (%d)\n", ret);
                    return ret;
                }
            }
            let g = alps_t4_geometry(buttonless, tmp);
            pri.x_max = g.x_max;
            pri.x_min = g.x_min;
            pri.y_max = g.y_max;
            pri.y_min = g.y_min;
            pri.x_active_len_mm = g.x_active_len_mm;
            pri.y_active_len_mm = g.y_active_len_mm;
            pri.btn_cnt = 1;
        }

        // Preserve unrelated configuration bits on every T4 variant, not only BTNLESS.
        let mut ret = t4_read_write_register(core, PRM_SYS_CONFIG_1, &mut tmp, 0, true);
        if ret != ALPS_OK {
            log!(core, c"failed PRM_SYS_CONFIG_1 (%d)\n", ret);
            return ret;
        }
        tmp |= 0x02;

        ret = t4_read_write_register(core, PRM_SYS_CONFIG_1, null_mut(), tmp, false);
        if ret != ALPS_OK {
            log!(core, c"failed PRM_SYS_CONFIG_1 (%d)\n", ret);
            return ret;
        }

        ret = t4_read_write_register(core, T4_PRM_FEED_CONFIG_1, null_mut(), T4_I2C_ABS, false);
        if ret != ALPS_OK {
            log!(core, c"failed T4_PRM_FEED_CONFIG_1 (%d)\n", ret);
            return ret;
        }

        ret = t4_read_write_register(core, T4_PRM_FEED_CONFIG_4, null_mut(), T4_FEEDCFG4_ADVANCED_ABS_ENABLE, false);
        if ret != ALPS_OK {
            log!(core, c"failed T4_PRM_FEED_CONFIG_4 (%d)\n", ret);
            return ret;
        }
        ALPS_OK
    }
}

unsafe fn set_geometry(core: *mut alps_core, lx: u32, ly: u32, px: u32, py: u32) {
    unsafe {
        if let Some(op) = f!(core, ops.set_geometry) {
            op(f!(core, ops.ctx), lx, ly, px, py);
        }
    }
}

unsafe fn t4_device_init(core: *mut alps_core) -> bool {
    unsafe {
        set_ready(core, false);

        let mut pri = AlpsDev::default();

        // has_interface is cleared on stop; this is also called from the wake-up path
        if f!(core, has_interface) == 0 {
            log!(core, c"HID interface not found\n");
            return false;
        }
        if t4_probe(core, &mut pri) != ALPS_OK {
            f!(core, geometry_valid) = 0;
            set_ready(core, false);
            return false;
        }
        if f!(core, geometry_valid) == 0 {
            // The Y range differs between T4 variants; use the probed geometry for inversion.
            f!(core, t4_y_max) = pri.y_max;
            f!(core, t4_y_min) = pri.y_min;
            set_geometry(core, pri.x_max, pri.y_max, 10240, 6140);
        }

        f!(core, geometry_valid) = 1;
        set_ready(core, true);
        true
    }
}

/// The register accesses of the U1 setup; returns the first failing status. Trackpoint setup is optional and
/// never fails the setup.
unsafe fn u1_probe(core: *mut alps_core, pri: &mut AlpsDev) -> c_int {
    unsafe {
        let mut tmp = 0u8;
        let mut dev_ctrl = 0u8;

        // Read device control register.
        let mut ret = u1_read_write_register(core, ADDRESS_U1_DEV_CTRL_1, &mut dev_ctrl, 0, true);
        if ret != ALPS_OK {
            return ret;
        }

        dev_ctrl &= !U1_DISABLE_DEV;
        dev_ctrl |= U1_TP_ABS_MODE;

        ret = u1_read_write_register(core, ADDRESS_U1_DEV_CTRL_1, null_mut(), dev_ctrl, false);
        if ret != ALPS_OK {
            return ret;
        }

        if f!(core, geometry_valid) == 0 {
            // Read sensor geometry.
            let (mut lines_x, mut lines_y, mut pitch_x, mut pitch_y, mut resolution) = (0u8, 0u8, 0u8, 0u8, 0u8);
            for (address, value) in [
                (ADDRESS_U1_NUM_SENS_X, &mut lines_x),
                (ADDRESS_U1_NUM_SENS_Y, &mut lines_y),
                (ADDRESS_U1_PITCH_SENS_X, &mut pitch_x),
                (ADDRESS_U1_PITCH_SENS_Y, &mut pitch_y),
                (ADDRESS_U1_RESO_DWN_ABS, &mut resolution),
            ] {
                ret = u1_read_write_register(core, address, value, 0, true);
                if ret != ALPS_OK {
                    return ret;
                }
            }

            // Reject invalid geometry before calculating coordinate ranges.
            let Some(g) = alps_u1_geometry(lines_x, lines_y, pitch_x, pitch_y, resolution) else {
                log!(
                    core,
                    c"Invalid U1 geometry: sensors=%u,%u pitch=%u,%u resolution=%u\n",
                    lines_x as c_uint,
                    lines_y as c_uint,
                    pitch_x as c_uint,
                    pitch_y as c_uint,
                    resolution as c_uint
                );
                return ALPS_E_GENERIC;
            };

            pri.x_active_len_mm = g.x_active_len_mm;
            pri.y_active_len_mm = g.y_active_len_mm;
            pri.x_max = g.x_max;
            pri.x_min = g.x_min;
            pri.y_max = g.y_max;
            pri.y_min = g.y_min;
        }

        // Read button configuration.
        ret = u1_read_write_register(core, ADDRESS_U1_PAD_BTN, &mut tmp, 0, true);
        if ret != ALPS_OK {
            return ret;
        }
        pri.btn_cnt = alps_u1_button_count(tmp);

        // Detect optional trackpoint support.
        ret = u1_read_write_register(core, ADDRESS_U1_DEVICE_TYP, &mut tmp, 0, true);
        if ret != ALPS_OK {
            return ret;
        }

        if tmp & U1_DEVTYPE_SP_SUPPORT != 0 {
            dev_ctrl |= U1_SP_ABS_MODE;

            ret = u1_read_write_register(core, ADDRESS_U1_DEV_CTRL_1, null_mut(), dev_ctrl, false);
            if ret == ALPS_OK {
                ret = u1_read_write_register(core, ADDRESS_U1_SP_BTN, &mut pri.sp_btn_info, 0, true);
            }

            if ret == ALPS_OK {
                pri.has_sp = 1;
            } else {
                // Trackpoint initialization is optional.
                log!(core, c"Trackpoint initialization failed: %d\n", ret);
                pri.has_sp = 0;
            }
        }
        ALPS_OK
    }
}

unsafe fn u1_device_init(core: *mut alps_core) -> bool {
    unsafe {
        set_ready(core, false);

        let mut pri = AlpsDev::default();

        if f!(core, has_interface) == 0 {
            return false;
        }

        let ret = u1_probe(core, &mut pri);
        if ret != ALPS_OK {
            f!(core, geometry_valid) = 0;
            log!(core, c"U1 initialization failed: %d\n", ret);
            set_ready(core, false);
            return false;
        }

        if f!(core, geometry_valid) == 0 {
            set_geometry(core, pri.x_max, pri.y_max, pri.x_active_len_mm.wrapping_mul(10), pri.y_active_len_mm.wrapping_mul(10));
        }

        // the geometry was read fine; only the optional trackpoint setup can have failed
        f!(core, geometry_valid) = 1;
        f!(core, u1_button_count) = pri.btn_cnt;
        f!(core, has_stick) = (pri.has_sp != 0) as u8;
        set_ready(core, true);
        true
    }
}

unsafe fn initialise_device(core: *mut alps_core) -> bool {
    unsafe {
        // The interface can disappear while a wake-up is pending
        if f!(core, has_interface) == 0 {
            set_ready(core, false);
            return false;
        }
        match f!(core, dev_type) {
            ALPS_DEV_T4 => return t4_device_init(core),
            ALPS_DEV_U1 => return u1_device_init(core),
            _ => {}
        }
        set_ready(core, false);
        false
    }
}

/// initialise_device() with back-off: the touchpad needs time to answer after a power loss (S4).
/// first_delay_ms is the settle time before the first attempt.
unsafe fn initialise_device_with_retry(core: *mut alps_core, first_delay_ms: u32) -> bool {
    // Delay (ms) before every further attempt: the firmware needs time to come back after a power loss
    const RETRY_DELAYS_MS: [u32; 5] = [50, 100, 250, 500, 1000];
    const ATTEMPTS: c_int = 1 + RETRY_DELAYS_MS.len() as c_int;

    unsafe {
        for attempt in 0..ATTEMPTS {
            let delay_ms = if attempt == 0 { first_delay_ms } else { RETRY_DELAYS_MS[attempt as usize - 1] };

            if delay_ms != 0 {
                if let Some(sleep) = f!(core, ops.sleep_ms) {
                    sleep(f!(core, ops.ctx), delay_ms);
                }
            }

            // The device may have been terminated while we were waiting
            if f!(core, has_interface) == 0 {
                break;
            }

            if initialise_device(core) {
                log!(core, c"Initialization succeeded (attempt %d/%d)\n", attempt + 1, ATTEMPTS);
                return true;
            }

            log!(core, c"Initialization failed (attempt %d/%d)\n", attempt + 1, ATTEMPTS);
        }
        false
    }
}

// ---- power and start/stop recovery ----

/// The initial six delays match the previous wake policy. Leave time between attempts
/// for the transport to finish resuming; a failed device must not poll indefinitely.
const WAKE_DELAYS_MS: [u32; 10] = [10, 50, 100, 250, 500, 1000, 2000, 4000, 8000, 8000];
const WAKE_ATTEMPT_COUNT: c_uint = WAKE_DELAYS_MS.len() as c_uint;

unsafe fn schedule_wake(core: *mut alps_core) -> c_int {
    unsafe {
        let attempt = f!(core, wake_attempt) as usize;
        let delay = WAKE_DELAYS_MS.get(attempt).copied().unwrap_or(WAKE_DELAYS_MS[WAKE_DELAYS_MS.len() - 1]);
        match f!(core, ops.schedule_wake) {
            Some(op) => op(f!(core, ops.ctx), delay),
            None => ALPS_E_GENERIC,
        }
    }
}

unsafe fn schedule_wake_attempt(core: *mut alps_core) {
    unsafe {
        let mut ret = schedule_wake(core);
        if ret != ALPS_OK {
            // Without a timer the device stays dead until the next sleep/wake cycle: try once more
            log!(core, c"Cannot schedule wake attempt %u: 0x%x, trying again\n", f!(core, wake_attempt).wrapping_add(1), ret as c_uint);
            ret = schedule_wake(core);
            if ret != ALPS_OK {
                log!(core, c"Cannot schedule wake attempt %u: 0x%x\n", f!(core, wake_attempt).wrapping_add(1), ret as c_uint);
            }
        }
    }
}

unsafe fn cancel_wake(core: *mut alps_core) {
    unsafe {
        if let Some(op) = f!(core, ops.cancel_wake) {
            op(f!(core, ops.ctx));
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_recovery(core: *mut alps_core, action: u32, timestamp: u64) {
    unsafe {
        if core.is_null() || f!(core, power_state) == ALPS_ACTION_STOP {
            return;
        }
        match action {
            ALPS_ACTION_INITIAL_START => {
                if f!(core, power_state) == ALPS_ACTION_INITIAL_START {
                    // set_geometry() publishes the geometry and makes the driver visible to VoodooInput, which needs
                    // it when it starts. Synchronous so that in the normal case everything is ready when start()
                    // returns; if this attempt fails, the background retry publishes it later.
                    f!(core, power_state) = ALPS_ACTION_POWER_ON;
                    if !initialise_device_with_retry(core, 0) {
                        // Keep trying with the wake back-off instead of leaving the touchpad dead until
                        // the next sleep/wake cycle (POWER_ON is only acted on after a POWER_OFF)
                        log!(core, c"Initial device setup failed, retrying in the background\n");
                        f!(core, wake_attempt) = 0;
                        schedule_wake_attempt(core);
                    }
                }
            }
            ALPS_ACTION_POWER_ON => {
                if f!(core, power_state) == ALPS_ACTION_POWER_OFF {
                    f!(core, power_state) = action;
                    f!(core, wake_attempt) = 0;
                    schedule_wake_attempt(core);
                }
            }
            ALPS_ACTION_POWER_OFF => {
                f!(core, power_state) = action;
                cancel_wake(core);
                f!(core, wake_attempt) = 0;
                set_ready(core, false);
                alps_core_release_input(core, timestamp);
                log!(core, c"Going to sleep\n");
            }
            ALPS_ACTION_STOP => {
                f!(core, power_state) = action;
                cancel_wake(core);
                set_ready(core, false);
                if f!(core, has_interface) != 0 {
                    if let Some(op) = f!(core, ops.close_interface) {
                        op(f!(core, ops.ctx));
                    }
                    f!(core, has_interface) = 0;
                }
            }
            _ => {}
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_wake_timer_fired(core: *mut alps_core, inactive: bool) {
    unsafe {
        if core.is_null()
            || f!(core, power_state) != ALPS_ACTION_POWER_ON
            || inactive
            || f!(core, has_interface) == 0
            || alps_core_is_ready(core)
        {
            return;
        }

        f!(core, wake_attempt) = f!(core, wake_attempt).wrapping_add(1);
        let attempt = f!(core, wake_attempt);
        if initialise_device(core) {
            log!(core, c"Wake initialization succeeded (attempt %u/%u)\n", attempt, WAKE_ATTEMPT_COUNT);
            return;
        }

        log!(core, c"Wake initialization failed (attempt %u/%u)\n", attempt, WAKE_ATTEMPT_COUNT);
        if attempt < WAKE_ATTEMPT_COUNT {
            schedule_wake_attempt(core);
        }
    }
}

// ---- delivery queue ----

unsafe fn client_retain(core: *mut alps_core, client: *mut c_void) {
    unsafe {
        if let Some(op) = f!(core, ops.client_retain) {
            op(f!(core, ops.ctx), client);
        }
    }
}

unsafe fn client_release(core: *mut alps_core, client: *mut c_void) {
    unsafe {
        if let Some(op) = f!(core, ops.client_release) {
            op(f!(core, ops.ctx), client);
        }
    }
}

unsafe fn release_memory(core: *mut alps_core, p: *mut alps_delivery) {
    unsafe {
        if let Some(op) = f!(core, ops.release_memory) {
            op(f!(core, ops.ctx), p as *mut c_void, size_of::<alps_delivery>());
        }
    }
}

/// Called with the lock held. Returns NULL without a client or when no memory is left.
unsafe fn reserve_delivery_locked(core: *mut alps_core, release: bool) -> *mut alps_delivery {
    unsafe {
        if f!(core, client).is_null() {
            return null_mut();
        }
        let mut event = addr_of_mut!((*core).first_delivery);
        if !f!(event, client).is_null() {
            if release && f!(core, release_delivery.client).is_null() {
                event = addr_of_mut!((*core).release_delivery);
            } else {
                event = match f!(core, ops.alloc) {
                    Some(alloc) => alloc(f!(core, ops.ctx), size_of::<alps_delivery>()) as *mut alps_delivery,
                    None => null_mut(),
                };
            }
        }
        if event.is_null() {
            return null_mut();
        }
        f!(event, client) = f!(core, client);
        client_retain(core, f!(event, client));
        f!(event, next) = null_mut();
        f!(event, touch) = 0;
        f!(event, pointer) = 0;
        if !f!(core, delivery_tail).is_null() {
            f!(f!(core, delivery_tail), next) = event;
        } else {
            f!(core, delivery_head) = event;
        }
        f!(core, delivery_tail) = event;
        event
    }
}

/// Called with the lock held. Reentrant reports append behind the current
/// delivery, including releases, without recursing into the client.
unsafe fn unlock_and_deliver(core: *mut alps_core) {
    unsafe {
        if f!(core, delivering) != 0 || f!(core, delivery_head).is_null() {
            unlock(core);
            return;
        }
        f!(core, delivering) = 1;
        while !f!(core, delivery_head).is_null() {
            let event = f!(core, delivery_head);
            f!(core, delivery_head) = f!(event, next);
            if f!(core, delivery_head).is_null() {
                f!(core, delivery_tail) = null_mut();
            }
            let client = f!(event, client);
            let mut current = client == f!(core, client);
            unlock(core);
            let ctx = f!(core, ops.ctx);
            if current && f!(event, touch) != 0 {
                if let Some(op) = f!(core, ops.send_touch) {
                    op(ctx, client, addr_of!((*event).contacts));
                }
            }
            if current && f!(event, touch) != 0 && f!(event, pointer) != 0 {
                lock(core);
                current = client == f!(core, client);
                unlock(core);
            }
            if current && f!(event, pointer) != 0 {
                if let Some(op) = f!(core, ops.send_pointer) {
                    op(ctx, client, addr_of!((*event).relative));
                }
            }
            client_release(core, client);
            let embedded = event == addr_of_mut!((*core).first_delivery) || event == addr_of_mut!((*core).release_delivery);
            if !embedded {
                release_memory(core, event);
            }
            lock(core);
            if embedded {
                f!(event, client) = null_mut();
            }
        }
        f!(core, delivering) = 0;
        unlock(core);
    }
}

/// Nothing can deliver any more: drop queued snapshots and their client references. Every queued
/// event is normally delivered by the caller that queued it, so this only covers a partial start.
#[no_mangle]
pub unsafe extern "C" fn alps_core_discard_deliveries(core: *mut alps_core) {
    unsafe {
        if core.is_null() {
            return;
        }
        while !f!(core, delivery_head).is_null() {
            let event = f!(core, delivery_head);
            f!(core, delivery_head) = f!(event, next);
            if !f!(event, client).is_null() {
                client_release(core, f!(event, client));
                f!(event, client) = null_mut();
            }
            if event != addr_of_mut!((*core).first_delivery) && event != addr_of_mut!((*core).release_delivery) {
                release_memory(core, event);
            }
        }
        f!(core, delivery_tail) = null_mut();
    }
}

// ---- input state ----

unsafe fn set_pointer_locked(core: *mut alps_core, event: *mut alps_delivery, timestamp: u64, dx: i32, dy: i32) {
    unsafe {
        let buttons = f!(core, pad_buttons) | f!(core, stick_buttons);
        if dx == 0 && dy == 0 && buttons == f!(core, sent_buttons) {
            return;
        }
        f!(core, sent_buttons) = buttons;
        f!(event, pointer) = 1;
        let relative = addr_of_mut!((*event).relative);
        ptr::write_bytes(relative as *mut u8, 0, size_of::<alps_pointer_event>());
        f!(event, relative.dx) = dx;
        f!(event, relative.dy) = dy;
        f!(event, relative.buttons) = buttons as i32;
        f!(event, relative.timestamp) = timestamp;
    }
}

unsafe fn snapshot_contacts(core: *mut alps_core, event: *mut alps_delivery) {
    unsafe {
        f!(event, touch) = 1;
        f!(event, contacts.timestamp) = f!(core, input_timestamp);
        ptr::copy_nonoverlapping(addr_of!((*core).contacts), addr_of_mut!((*event).contacts.contacts), 1);
    }
}

/// Release both endpoints before input is disabled. Clear cached source state
/// even if the VoodooInput client has already disconnected.
unsafe fn release_input_locked(core: *mut alps_core, timestamp: u64, release_stick: bool) -> bool {
    unsafe {
        let event = reserve_delivery_locked(core, true);
        if !f!(core, client).is_null() && event.is_null() {
            return false;
        }
        f!(core, pad_buttons) = 0;
        if release_stick {
            f!(core, stick_buttons) = 0;
        }
        for i in 0..MAX_TOUCHES {
            let contact = addr_of_mut!((*core).contacts[i]);
            f!(contact, valid) = (f!(contact, active) != 0 || (f!(contact, valid) != 0 && f!(contact, button_down) != 0)) as u8;
            f!(contact, active) = 0;
            f!(contact, button_down) = 0;
            f!(contact, timestamp) = timestamp;
        }
        f!(core, input_timestamp) = timestamp;
        if !event.is_null() {
            snapshot_contacts(core, event);
            set_pointer_locked(core, event, timestamp, 0, 0);
        }
        true
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_release_input(core: *mut alps_core, timestamp: u64) {
    unsafe {
        if core.is_null() {
            return;
        }
        lock(core);
        release_input_locked(core, timestamp, true);
        unlock_and_deliver(core);
    }
}

unsafe fn suppress_contacts(core: *const alps_core, timestamp: u64) -> bool {
    unsafe {
        let key = AtomicU64::from_ptr(addr_of!((*core).key_time) as *mut u64).load(Ordering::Acquire);
        key != 0 && timestamp >= key && timestamp - key < f!(core, max_after_typing)
    }
}

unsafe fn stick_event_locked(core: *mut alps_core, timestamp: u64, report: &[u8]) {
    unsafe {
        let (dx, dy) = alps_stick_delta(report);
        f!(core, stick_buttons) = alps_stick_buttons(report);
        if dx == 0 && dy == 0 && (f!(core, pad_buttons) | f!(core, stick_buttons)) == f!(core, sent_buttons) {
            return;
        }
        let event = reserve_delivery_locked(core, false);
        if !event.is_null() {
            set_pointer_locked(core, event, timestamp, dx, dy);
        }
    }
}

/// The decoder supplies device-specific contact decoding. Slot history stays at the
/// hardware index, including sparse slots and the first inactive lift frame.
unsafe fn decode_slot(core: *const alps_core, t4: bool, report: &[u8], i: usize) -> Option<(u32, u32)> {
    unsafe {
        if t4 {
            alps_t4_decode_contact(&report[T4_CONTACT_OFFSET + 5 * i..][..5], f!(core, t4_y_min), f!(core, t4_y_max))
        } else {
            alps_u1_decode_contact(&report[U1_CONTACT_OFFSET + 5 * i..][..5])
        }
    }
}

unsafe fn touch_event_locked(core: *mut alps_core, timestamp: u64, click: bool, t4: bool, report: &[u8]) {
    unsafe {
        let event = reserve_delivery_locked(core, false);
        if event.is_null() {
            return;
        }
        if f!(core, previous_thumb) >= 0 {
            let index = f!(core, previous_thumb) as usize;
            if index < MAX_TOUCHES {
                f!(core, contacts[index].thumb) = 0;
            }
        }
        f!(core, previous_thumb) = -1;
        let suppress = suppress_contacts(core, timestamp);
        let mut count = 0u32;
        let mut lowest_y = 0u32;
        let mut lowest: i32 = -1;
        for i in 0..MAX_TOUCHES {
            let slot = addr_of_mut!((*core).contacts[i]);
            let decoded = if suppress { None } else { decode_slot(core, t4, report, i) };
            let active = decoded.is_some();
            f!(slot, valid) = (active || f!(slot, active) != 0 || (f!(slot, valid) != 0 && f!(slot, button_down) != 0)) as u8;
            f!(slot, active) = active as u8;
            f!(slot, button_down) = click as u8;
            f!(slot, prev_x) = f!(slot, x);
            f!(slot, prev_y) = f!(slot, y);
            f!(slot, timestamp) = timestamp;
            if let Some((x, y)) = decoded {
                f!(slot, x) = x;
                f!(slot, y) = y;
                count += 1;
                if y >= lowest_y {
                    lowest_y = y;
                    lowest = i as i32;
                }
            }
        }
        if lowest >= 0 && (count >= 4 || click) {
            f!(core, contacts[lowest as usize].thumb) = 1;
            f!(core, previous_thumb) = lowest;
        }
        f!(core, input_timestamp) = timestamp;
        snapshot_contacts(core, event);
        set_pointer_locked(core, event, timestamp, 0, 0);
    }
}

/// Called with the lock held for every touchpad report: drops it while the touchpad is switched off,
/// releasing the contacts once.
unsafe fn drop_touchpad_report_locked(core: *mut alps_core, timestamp: u64) -> bool {
    unsafe {
        if atomic_u8(addr_of_mut!((*core).touchpad_disabled)).load(Ordering::Relaxed) == 0 {
            f!(core, touchpad_released) = 0;
            return false;
        }
        if f!(core, touchpad_released) == 0 {
            f!(core, touchpad_released) = release_input_locked(core, timestamp, false) as u8;
        }
        true
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_handle_report(core: *mut alps_core, timestamp: u64, report_id: u32, data: *const u8, len: usize) {
    unsafe {
        if core.is_null() || !alps_core_is_ready(core) || data.is_null() {
            return;
        }

        let Some((kind, size)) = alps_classify_input(f!(core, dev_type) == ALPS_DEV_T4, report_id) else {
            return;
        };
        if len < size {
            return;
        }
        let lid_closed = alps_core_lid_closed(core);

        // The report length is device-controlled: only the bytes this report kind needs are copied
        let mut frame = [0u8; T4_INPUT_REPORT_LEN];
        ptr::copy_nonoverlapping(data, frame.as_mut_ptr(), size);
        let stick = kind == ReportKind::U1Stick;

        lock(core);
        if alps_core_is_ready(core) && !f!(core, client).is_null() {
            if lid_closed {
                if f!(core, lid_released) == 0 {
                    f!(core, lid_released) = release_input_locked(core, timestamp, true) as u8;
                }
            } else {
                f!(core, lid_released) = 0;
                if stick {
                    if f!(core, has_stick) != 0 {
                        stick_event_locked(core, timestamp, &frame);
                    }
                } else if !drop_touchpad_report_locked(core, timestamp) {
                    if f!(core, dev_type) == ALPS_DEV_T4 {
                        touch_event_locked(core, timestamp, frame[T4_BUTTON_OFFSET] != 0, true, &frame);
                    } else {
                        let clickpad = f!(core, u1_button_count) == 1;
                        f!(core, pad_buttons) = alps_u1_pad_buttons(frame[1], clickpad);
                        touch_event_locked(core, timestamp, alps_u1_click(frame[1], clickpad), false, &frame);
                    }
                }
            }
        }
        unlock_and_deliver(core);
    }
}

// ---- lid state ----

unsafe fn lid_cell<'a>(core: *const alps_core) -> &'a AtomicU32 {
    unsafe { AtomicU32::from_ptr(addr_of!((*core).lid_state) as *mut u32) }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_lid_notification(core: *mut alps_core, closed: bool) {
    unsafe {
        if core.is_null() {
            return;
        }
        lid_cell(core).store(if closed { ALPS_LID_CLOSED } else { ALPS_LID_OPEN }, Ordering::Release);
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_lid_snapshot(core: *mut alps_core, closed: bool) {
    unsafe {
        if core.is_null() {
            return;
        }
        // A notification during registration takes precedence over this snapshot.
        let _ = lid_cell(core).compare_exchange(
            ALPS_LID_UNKNOWN,
            if closed { ALPS_LID_CLOSED } else { ALPS_LID_OPEN },
            Ordering::Release,
            Ordering::Relaxed,
        );
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_lid_closed(core: *const alps_core) -> bool {
    unsafe {
        let state = lid_cell(core).load(Ordering::Acquire);
        if state == ALPS_LID_UNKNOWN {
            return match f!(core, ops.lid_query) {
                Some(query) => query(f!(core, ops.ctx)),
                None => false,
            };
        }
        state != ALPS_LID_OPEN
    }
}

// ---- client and keyboard interaction ----

unsafe fn client_cell<'a>(core: *const alps_core) -> &'a AtomicPtr<c_void> {
    unsafe { AtomicPtr::from_ptr(addr_of!((*core).client) as *mut *mut c_void) }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_open_client(core: *mut alps_core, client: *mut c_void) {
    unsafe {
        if core.is_null() || client.is_null() {
            return;
        }
        client_retain(core, client);
        lock(core);
        // A second open must not leak the first retain
        let previous = f!(core, client);
        if previous != client {
            f!(core, sent_buttons) = 0;
        }
        client_cell(core).store(client, Ordering::Release);
        unlock(core);
        if !previous.is_null() {
            client_release(core, previous);
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_close_client(core: *mut alps_core, client: *mut c_void) -> bool {
    unsafe {
        if core.is_null() {
            return false;
        }
        lock(core);
        let mut previous: *mut c_void = null_mut();
        if !client.is_null() && f!(core, client) == client {
            previous = f!(core, client);
            client_cell(core).store(null_mut(), Ordering::Release);
        }
        unlock(core);
        if previous.is_null() {
            return false;
        }
        client_release(core, previous);
        true
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_release_client(core: *mut alps_core) {
    unsafe {
        if core.is_null() {
            return;
        }
        lock(core);
        let previous = f!(core, client);
        client_cell(core).store(null_mut(), Ordering::Release);
        unlock(core);
        if !previous.is_null() {
            client_release(core, previous);
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_client(core: *const alps_core) -> *mut c_void {
    // No lock: open-state queries may come from contexts that hold it. The pointer is only compared.
    unsafe { client_cell(core).load(Ordering::Acquire) }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_set_touchpad_enabled(core: *mut alps_core, enable: bool, timestamp: u64) {
    unsafe {
        if core.is_null() {
            return;
        }
        lock(core);
        atomic_u8(addr_of_mut!((*core).touchpad_disabled)).store(!enable as u8, Ordering::Relaxed);
        // Lift the fingers right away instead of waiting for the next report
        if !enable && f!(core, touchpad_released) == 0 {
            f!(core, touchpad_released) = release_input_locked(core, timestamp, false) as u8;
        }
        if enable {
            f!(core, touchpad_released) = 0;
        }
        unlock_and_deliver(core);
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_touchpad_enabled(core: *const alps_core) -> bool {
    unsafe { atomic_u8(addr_of!((*core).touchpad_disabled) as *mut u8).load(Ordering::Relaxed) == 0 }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_key_pressed(core: *mut alps_core, absolute_time: u64) {
    unsafe {
        if core.is_null() {
            return;
        }
        AtomicU64::from_ptr(addr_of_mut!((*core).key_time)).store(absolute_time, Ordering::Release);
    }
}

#[cfg(not(test))]
#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    // Nothing above should panic. Should one slip in, trap (a kernel panic with a fault address) instead of hanging.
    #[cfg(target_arch = "x86_64")]
    unsafe {
        core::arch::asm!("ud2", options(noreturn))
    }
    #[cfg(not(target_arch = "x86_64"))]
    loop {}
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn product_ids() {
        assert_eq!(alps_dev_type_for_product(0x1216), ALPS_DEV_T4);
        assert_eq!(alps_dev_type_for_product(0x1209), ALPS_DEV_U1);
        assert_eq!(alps_dev_type_for_product(0xD0C0), ALPS_DEV_UNSUPPORTED);
        assert!(alps_vendor_supported(0x44e) && alps_vendor_supported(0x488) && !alps_vendor_supported(0x1234));
    }

    #[test]
    fn t4_checksum_and_request() {
        assert_eq!(alps_t4_checksum(&[0; 21]), 0);
        let mut out = [0xAAu8; T4_FEATURE_REPORT_LEN];
        alps_build_t4_request(T4_PRM_ID_CONFIG_3, true, 0, &mut out);
        assert_eq!(out[0], T4_FEATURE_REPORT_ID);
        assert_eq!(out[1], T4_CMD_REGISTER_READ);
        assert_eq!(out[2..6], T4_PRM_ID_CONFIG_3.to_le_bytes());
        let sum = alps_t4_checksum(&out[1..9]);
        assert_eq!(out[9], sum as u8);
        assert_eq!(out[10], (sum >> 8) as u8);
    }

    #[test]
    fn t4_contact_inverts_y() {
        // palm 1, x 0x0102, y 0x0300 inside [256, 3072]
        assert_eq!(alps_t4_decode_contact(&[1, 2, 1, 0, 3], 256, 3072), Some((0x102, 3072 + 256 - 0x300)));
        assert_eq!(alps_t4_decode_contact(&[0x80, 2, 1, 0, 3], 256, 3072), None);
        assert_eq!(alps_t4_decode_contact(&[1, 0xff, 0xff, 0, 3], 256, 3072), None);
        // a reversed range wraps instead of panicking
        let _ = alps_t4_decode_contact(&[1, 2, 1, 0, 3], 3072, 256);
    }

    #[test]
    fn u1_geometry_and_buttons() {
        assert!(alps_u1_geometry(1, 13, 52, 51, 25).is_none());
        let g = alps_u1_geometry(21, 13, 52, 51, 25).unwrap();
        assert_eq!((g.x_max, g.y_max, g.x_active_len_mm), (100 * 20, 100 * 12, 52 * 20));
        assert_eq!(alps_u1_button_count(0x11), 1);
        assert_eq!(alps_u1_button_count(0x32), 1);
        assert_eq!(alps_u1_button_count(0x33), 3);
    }

    #[test]
    fn classify() {
        assert_eq!(alps_classify_input(true, 9), Some((ReportKind::T4Touch, 51)));
        assert_eq!(alps_classify_input(false, 6), Some((ReportKind::U1Stick, 6)));
        assert_eq!(alps_classify_input(true, 3), None);
    }

    #[test]
    fn stick_delta_is_signed_eighths() {
        assert_eq!(alps_stick_delta(&[6, 7, 0xF8, 0xFF, 16, 0, 0, 0]), (-1, 2));
        assert_eq!(alps_stick_buttons(&[6, 0xFF, 0, 0, 0, 0]), 7);
    }
}
