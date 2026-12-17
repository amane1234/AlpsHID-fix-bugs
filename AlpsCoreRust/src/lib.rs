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
#![deny(unsafe_op_in_unsafe_fn)]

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


// ---- the only place that touches the C memory ----

/// Access to the C side of the core: the `alps_core` fields, its ops, the delivery records and the platform's
/// feature report buffer.
///
/// Everything unsafe in the core is in this module. A field is read or written on its own through the raw pointer
/// and no Rust reference to the core or to a delivery is created, because client callbacks re-enter the core (see
/// the crate documentation); the fields other threads read go through atomics, as before. The handles can only be
/// made from pointers that come from C (`CoreRef::new`) or from the core itself (its embedded deliveries, its queue,
/// `ops.alloc`), so their safe methods rely on the contract of `CoreRef::new`.
mod access {
    use super::*;

    #[derive(Clone, Copy)]
    pub(super) struct CoreRef(*mut alps_core);

    /// A delivery record: one of the two embedded in the core, or one from `ops.alloc`
    #[derive(Clone, Copy, PartialEq, Eq)]
    pub(super) struct Delivery(*mut alps_delivery);

    /// The six feature report ops, taken from the core at once (as the C did); None if one is missing
    #[derive(Clone, Copy)]
    pub(super) struct FeatureOps {
        ctx: Ctx,
        begin: unsafe extern "C" fn(Ctx, usize) -> c_int,
        data: unsafe extern "C" fn(Ctx) -> *mut u8,
        send: unsafe extern "C" fn(Ctx, u8) -> c_int,
        begin_reply: unsafe extern "C" fn(Ctx, usize),
        receive: unsafe extern "C" fn(Ctx, u8) -> c_int,
        covers: unsafe extern "C" fn(Ctx, c_uint) -> bool,
    }

    /// The platform's feature report buffer, as `feature_data` returns it after `feature_begin(size)` or
    /// `feature_begin_reply(size)`: `size` bytes
    pub(super) struct FeatureBuffer(*mut u8, usize);

    impl CoreRef {
        /// # Safety
        /// `core` points to an `alps_core` initialised by `alps_core_init()` with ops that follow AlpsCore.h, and stays
        /// valid for the call. Its deliveries are the embedded ones or blocks of `size_of::<alps_delivery>()` bytes from
        /// `ops.alloc`; client callbacks may re-enter the core; other threads touch only the atomic fields.
        #[inline(always)]
        pub(super) unsafe fn new(core: *mut alps_core) -> Self {
            CoreRef(core)
        }

        // ops (each read from the core when it is used, as in C)

        fn ctx(self) -> Ctx {
            // SAFETY: CoreRef::new
            unsafe { addr_of!((*self.0).ops.ctx).read() }
        }

        pub(super) fn lock(self) {
            // SAFETY: CoreRef::new
            if let Some(op) = unsafe { addr_of!((*self.0).ops.lock).read() } {
                // SAFETY: the platform's op with its context
                unsafe { op(self.ctx()) }
            }
        }

        pub(super) fn unlock(self) {
            // SAFETY: CoreRef::new
            if let Some(op) = unsafe { addr_of!((*self.0).ops.unlock).read() } {
                // SAFETY: as above
                unsafe { op(self.ctx()) }
            }
        }

        /// A new delivery record from ops.alloc, or None
        pub(super) fn alloc_delivery(self) -> Option<Delivery> {
            // SAFETY: CoreRef::new
            let op = unsafe { addr_of!((*self.0).ops.alloc).read() }?;
            // SAFETY: as above; a non-null result is a block of that size
            let p = unsafe { op(self.ctx(), size_of::<alps_delivery>()) } as *mut alps_delivery;
            if p.is_null() { None } else { Some(Delivery(p)) }
        }

        pub(super) fn release_memory(self, event: Delivery) {
            // SAFETY: CoreRef::new
            if let Some(op) = unsafe { addr_of!((*self.0).ops.release_memory).read() } {
                // SAFETY: an allocated record goes back with its size
                unsafe { op(self.ctx(), event.0 as *mut c_void, size_of::<alps_delivery>()) }
            }
        }

        pub(super) fn client_retain(self, client: *mut c_void) {
            // SAFETY: CoreRef::new
            if let Some(op) = unsafe { addr_of!((*self.0).ops.client_retain).read() } {
                // SAFETY: the platform's op; the client is opaque to the core
                unsafe { op(self.ctx(), client) }
            }
        }

        pub(super) fn client_release(self, client: *mut c_void) {
            // SAFETY: CoreRef::new
            if let Some(op) = unsafe { addr_of!((*self.0).ops.client_release).read() } {
                // SAFETY: as above
                unsafe { op(self.ctx(), client) }
            }
        }

        /// Sends the delivery's touch event to the client
        pub(super) fn send_touch(self, client: *mut c_void, event: Delivery) {
            // SAFETY: CoreRef::new
            if let Some(op) = unsafe { addr_of!((*self.0).ops.send_touch).read() } {
                // SAFETY: the record is valid until it is released, after this call
                unsafe { op(self.ctx(), client, addr_of!((*event.0).contacts)) }
            }
        }

        /// Sends the delivery's pointer event to the client
        pub(super) fn send_pointer(self, client: *mut c_void, event: Delivery) {
            // SAFETY: CoreRef::new
            if let Some(op) = unsafe { addr_of!((*self.0).ops.send_pointer).read() } {
                // SAFETY: as above
                unsafe { op(self.ctx(), client, addr_of!((*event.0).relative)) }
            }
        }

        pub(super) fn feature_ops(self) -> Option<FeatureOps> {
            // SAFETY: CoreRef::new
            let ops = unsafe { addr_of!((*self.0).ops).read() };
            Some(FeatureOps {
                ctx: ops.ctx,
                begin: ops.feature_begin?,
                data: ops.feature_data?,
                send: ops.feature_send?,
                begin_reply: ops.feature_begin_reply?,
                receive: ops.feature_receive?,
                covers: ops.feature_covers?,
            })
        }

        pub(super) fn lid_query(self) -> Option<bool> {
            // SAFETY: CoreRef::new
            let op = unsafe { addr_of!((*self.0).ops.lid_query).read() }?;
            // SAFETY: the platform's op
            Some(unsafe { op(self.ctx()) })
        }

        pub(super) fn sleep_ms(self, ms: u32) {
            // SAFETY: CoreRef::new
            if let Some(op) = unsafe { addr_of!((*self.0).ops.sleep_ms).read() } {
                // SAFETY: the platform's op
                unsafe { op(self.ctx(), ms) }
            }
        }

        pub(super) fn schedule_wake(self, delay_ms: u32) -> Option<c_int> {
            // SAFETY: CoreRef::new
            let op = unsafe { addr_of!((*self.0).ops.schedule_wake).read() }?;
            // SAFETY: the platform's op
            Some(unsafe { op(self.ctx(), delay_ms) })
        }

        pub(super) fn cancel_wake(self) {
            // SAFETY: CoreRef::new
            if let Some(op) = unsafe { addr_of!((*self.0).ops.cancel_wake).read() } {
                // SAFETY: the platform's op
                unsafe { op(self.ctx()) }
            }
        }

        pub(super) fn close_interface(self) {
            // SAFETY: CoreRef::new
            if let Some(op) = unsafe { addr_of!((*self.0).ops.close_interface).read() } {
                // SAFETY: the platform's op
                unsafe { op(self.ctx()) }
            }
        }

        pub(super) fn set_geometry(self, lx: u32, ly: u32, px: u32, py: u32) {
            // SAFETY: CoreRef::new
            if let Some(op) = unsafe { addr_of!((*self.0).ops.set_geometry).read() } {
                // SAFETY: the platform's op
                unsafe { op(self.ctx(), lx, ly, px, py) }
            }
        }

        // alps_core_log() (AlpsCoreLog.c) with the argument types each message uses

        pub(super) fn log(self, fmt: &CStr) {
            // SAFETY: a NUL-terminated format without conversions
            unsafe { alps_core_log(self.0, fmt.as_ptr()) }
        }
        pub(super) fn log_d(self, fmt: &CStr, a: c_int) {
            // SAFETY: the format has one %d
            unsafe { alps_core_log(self.0, fmt.as_ptr(), a) }
        }
        pub(super) fn log_x(self, fmt: &CStr, a: c_uint) {
            // SAFETY: the format has one %x or %u
            unsafe { alps_core_log(self.0, fmt.as_ptr(), a) }
        }
        pub(super) fn log_dd(self, fmt: &CStr, a: c_int, b: c_int) {
            // SAFETY: the format has two %d
            unsafe { alps_core_log(self.0, fmt.as_ptr(), a, b) }
        }
        pub(super) fn log_uu(self, fmt: &CStr, a: c_uint, b: c_uint) {
            // SAFETY: the format has two %u or %x
            unsafe { alps_core_log(self.0, fmt.as_ptr(), a, b) }
        }
        pub(super) fn log_u5(self, fmt: &CStr, a: [c_uint; 5]) {
            // SAFETY: the format has five %u
            unsafe { alps_core_log(self.0, fmt.as_ptr(), a[0], a[1], a[2], a[3], a[4]) }
        }

        // the atomic fields

        pub(super) fn is_ready(self) -> bool {
            // SAFETY: CoreRef::new; the byte is shared with other threads only atomically
            unsafe { AtomicU8::from_ptr(addr_of_mut!((*self.0).ready)) }.load(Ordering::Acquire) != 0
        }
        pub(super) fn set_ready(self, value: bool) {
            // SAFETY: as above
            unsafe { AtomicU8::from_ptr(addr_of_mut!((*self.0).ready)) }.store(value as u8, Ordering::Release)
        }
        fn lid_cell(self) -> &'static AtomicU32 {
            // SAFETY: CoreRef::new; used for the duration of one atomic operation
            unsafe { AtomicU32::from_ptr(addr_of_mut!((*self.0).lid_state)) }
        }
        pub(super) fn lid_state(self) -> u32 {
            self.lid_cell().load(Ordering::Acquire)
        }
        pub(super) fn store_lid_state(self, state: u32) {
            self.lid_cell().store(state, Ordering::Release)
        }
        /// Sets the state only while it is still unknown
        pub(super) fn init_lid_state(self, state: u32) {
            let _ = self.lid_cell().compare_exchange(ALPS_LID_UNKNOWN, state, Ordering::Release, Ordering::Relaxed);
        }
        fn client_cell(self) -> &'static AtomicPtr<c_void> {
            // SAFETY: CoreRef::new; used for the duration of one atomic operation
            unsafe { AtomicPtr::from_ptr(addr_of_mut!((*self.0).client)) }
        }
        pub(super) fn load_client(self) -> *mut c_void {
            self.client_cell().load(Ordering::Acquire)
        }
        pub(super) fn store_client(self, client: *mut c_void) {
            self.client_cell().store(client, Ordering::Release)
        }
        pub(super) fn touchpad_disabled(self) -> bool {
            // SAFETY: CoreRef::new; shared only atomically
            unsafe { AtomicU8::from_ptr(addr_of_mut!((*self.0).touchpad_disabled)) }.load(Ordering::Relaxed) != 0
        }
        pub(super) fn set_touchpad_disabled(self, disabled: bool) {
            // SAFETY: as above
            unsafe { AtomicU8::from_ptr(addr_of_mut!((*self.0).touchpad_disabled)) }.store(disabled as u8, Ordering::Relaxed)
        }
        pub(super) fn key_time(self) -> u64 {
            // SAFETY: CoreRef::new; shared only atomically
            unsafe { AtomicU64::from_ptr(addr_of_mut!((*self.0).key_time)) }.load(Ordering::Acquire)
        }
        pub(super) fn set_key_time(self, time: u64) {
            // SAFETY: as above
            unsafe { AtomicU64::from_ptr(addr_of_mut!((*self.0).key_time)) }.store(time, Ordering::Release)
        }

        // the contacts and the delivery queue

        pub(super) fn contact(self, i: usize) -> alps_contact {
            assert!(i < MAX_TOUCHES);
            // SAFETY: CoreRef::new; i is in range
            unsafe { addr_of!((*self.0).contacts[i]).read() }
        }
        /// Writes the fields one by one, as the C did, so the padding keeps its bytes
        pub(super) fn set_contact(self, i: usize, c: alps_contact) {
            assert!(i < MAX_TOUCHES);
            // SAFETY: as above
            unsafe {
                let p = addr_of_mut!((*self.0).contacts[i]);
                addr_of_mut!((*p).timestamp).write(c.timestamp);
                addr_of_mut!((*p).valid).write(c.valid);
                addr_of_mut!((*p).button_down).write(c.button_down);
                addr_of_mut!((*p).active).write(c.active);
                addr_of_mut!((*p).thumb).write(c.thumb);
                addr_of_mut!((*p).x).write(c.x);
                addr_of_mut!((*p).y).write(c.y);
                addr_of_mut!((*p).prev_x).write(c.prev_x);
                addr_of_mut!((*p).prev_y).write(c.prev_y);
            }
        }
        /// The delivery's touch event: the input timestamp and a byte copy of the contacts, as the C did
        pub(super) fn snapshot_contacts(self, event: Delivery) {
            // SAFETY: CoreRef::new; the delivery is a different record from the core's contacts
            unsafe {
                addr_of_mut!((*event.0).contacts.timestamp).write(self.input_timestamp());
                ptr::copy_nonoverlapping(addr_of!((*self.0).contacts), addr_of_mut!((*event.0).contacts.contacts), 1);
            }
        }
        pub(super) fn first_delivery(self) -> Delivery {
            Delivery(self.0.cast::<u8>().wrapping_add(offset_of!(alps_core, first_delivery)).cast())
        }
        pub(super) fn release_delivery(self) -> Delivery {
            Delivery(self.0.cast::<u8>().wrapping_add(offset_of!(alps_core, release_delivery)).cast())
        }
        pub(super) fn delivery_head(self) -> Option<Delivery> {
            Delivery::from_raw(self.delivery_head_ptr())
        }
        pub(super) fn set_delivery_head(self, event: Option<Delivery>) {
            self.set_delivery_head_ptr(Delivery::to_raw(event))
        }
        pub(super) fn delivery_tail(self) -> Option<Delivery> {
            Delivery::from_raw(self.delivery_tail_ptr())
        }
        pub(super) fn set_delivery_tail(self, event: Option<Delivery>) {
            self.set_delivery_tail_ptr(Delivery::to_raw(event))
        }
    }

    /// One getter and one setter per plain field, each a single read or write through the raw pointer
    macro_rules! fields {
        ($vis:vis $($field:ident, $get:ident, $set:ident: $t:ty;)*) => {
            impl CoreRef {
                $(
                    #[inline(always)]
                    #[allow(dead_code)]
                    $vis fn $get(self) -> $t {
                        // SAFETY: CoreRef::new
                        unsafe { addr_of!((*self.0).$field).read() }
                    }
                    #[inline(always)]
                    #[allow(dead_code)]
                    $vis fn $set(self, value: $t) {
                        // SAFETY: CoreRef::new
                        unsafe { addr_of_mut!((*self.0).$field).write(value) }
                    }
                )*
            }
        };
    }

    fields! { pub(super)
        dev_type, dev_type, set_dev_type: u32;
        product_id, product_id, set_product_id: u32;
        has_interface, has_interface, set_has_interface: u8;
        max_after_typing, max_after_typing, set_max_after_typing: u64;
        power_state, power_state, set_power_state: u32;
        wake_attempt, wake_attempt, set_wake_attempt: c_uint;
        geometry_valid, geometry_valid, set_geometry_valid: u8;
        t4_y_max, t4_y_max, set_t4_y_max: u32;
        t4_y_min, t4_y_min, set_t4_y_min: u32;
        u1_button_count, u1_button_count, set_u1_button_count: u32;
        has_stick, has_stick, set_has_stick: u8;
        client, client, set_client_plain: *mut c_void;
        input_timestamp, input_timestamp, set_input_timestamp: u64;
        previous_thumb, previous_thumb, set_previous_thumb: c_int;
        pad_buttons, pad_buttons, set_pad_buttons: u8;
        stick_buttons, stick_buttons, set_stick_buttons: u8;
        sent_buttons, sent_buttons, set_sent_buttons: u8;
        lid_released, lid_released, set_lid_released: u8;
        touchpad_released, touchpad_released, set_touchpad_released: u8;
        delivering, delivering, set_delivering: u8;
    }

    // The queue pointers stay inside this module; the engine sees them as Delivery
    fields! {
        delivery_head, delivery_head_ptr, set_delivery_head_ptr: *mut alps_delivery;
        delivery_tail, delivery_tail_ptr, set_delivery_tail_ptr: *mut alps_delivery;
    }

    impl Delivery {
        fn from_raw(p: *mut alps_delivery) -> Option<Self> {
            if p.is_null() { None } else { Some(Delivery(p)) }
        }
        fn to_raw(event: Option<Self>) -> *mut alps_delivery {
            event.map_or(null_mut(), |e| e.0)
        }

        pub(super) fn client(self) -> *mut c_void {
            // SAFETY: CoreRef::new (a delivery is valid while it is in the queue or embedded)
            unsafe { addr_of!((*self.0).client).read() }
        }
        pub(super) fn set_client(self, client: *mut c_void) {
            // SAFETY: as above
            unsafe { addr_of_mut!((*self.0).client).write(client) }
        }
        pub(super) fn next(self) -> Option<Delivery> {
            // SAFETY: as above
            Delivery::from_raw(unsafe { addr_of!((*self.0).next).read() })
        }
        pub(super) fn set_next(self, next: Option<Delivery>) {
            // SAFETY: as above
            unsafe { addr_of_mut!((*self.0).next).write(Delivery::to_raw(next)) }
        }
        pub(super) fn touch(self) -> bool {
            // SAFETY: as above
            unsafe { addr_of!((*self.0).touch).read() != 0 }
        }
        pub(super) fn set_touch(self, value: bool) {
            // SAFETY: as above
            unsafe { addr_of_mut!((*self.0).touch).write(value as u8) }
        }
        pub(super) fn pointer(self) -> bool {
            // SAFETY: as above
            unsafe { addr_of!((*self.0).pointer).read() != 0 }
        }
        pub(super) fn set_pointer(self, value: bool) {
            // SAFETY: as above
            unsafe { addr_of_mut!((*self.0).pointer).write(value as u8) }
        }
        /// The pointer event, cleared byte for byte (padding included) first, as the C did
        pub(super) fn set_relative(self, timestamp: u64, dx: i32, dy: i32, buttons: i32) {
            // SAFETY: as above
            unsafe {
                let relative = addr_of_mut!((*self.0).relative);
                ptr::write_bytes(relative as *mut u8, 0, size_of::<alps_pointer_event>());
                addr_of_mut!((*relative).dx).write(dx);
                addr_of_mut!((*relative).dy).write(dy);
                addr_of_mut!((*relative).buttons).write(buttons);
                addr_of_mut!((*relative).timestamp).write(timestamp);
            }
        }
    }

    impl FeatureOps {
        pub(super) fn begin(&self, size: usize) -> c_int {
            // SAFETY: the platform's op with its context
            unsafe { (self.begin)(self.ctx, size) }
        }
        /// The buffer for a report of `size` bytes, after begin(size) or begin_reply(size)
        pub(super) fn data(&self, size: usize) -> Option<FeatureBuffer> {
            // SAFETY: as above
            let p = unsafe { (self.data)(self.ctx) };
            if p.is_null() { None } else { Some(FeatureBuffer(p, size)) }
        }
        pub(super) fn send(&self, id: u8) -> c_int {
            // SAFETY: as above
            unsafe { (self.send)(self.ctx, id) }
        }
        pub(super) fn begin_reply(&self, size: usize) {
            // SAFETY: as above
            unsafe { (self.begin_reply)(self.ctx, size) }
        }
        pub(super) fn receive(&self, id: u8) -> c_int {
            // SAFETY: as above
            unsafe { (self.receive)(self.ctx, id) }
        }
        pub(super) fn covers(&self, needed: c_uint) -> bool {
            // SAFETY: as above
            unsafe { (self.covers)(self.ctx, needed) }
        }
    }

    impl FeatureBuffer {
        /// Copies the whole request into the buffer (bytes.len() is the size it was asked for)
        pub(super) fn fill(&self, bytes: &[u8]) {
            assert!(bytes.len() <= self.1);
            // SAFETY: the buffer holds self.1 bytes and is the platform's, not ours
            unsafe { ptr::copy_nonoverlapping(bytes.as_ptr(), self.0, bytes.len()) }
        }
        pub(super) fn first(&self) -> u8 {
            // SAFETY: the buffer holds at least one byte (size > 0)
            unsafe { self.0.read() }
        }
        /// Copies the first out.len() bytes of the buffer
        pub(super) fn copy_to(&self, out: &mut [u8]) {
            assert!(out.len() <= self.1);
            // SAFETY: as in fill
            unsafe { ptr::copy_nonoverlapping(self.0, out.as_mut_ptr(), out.len()) }
        }
    }
}

use access::{CoreRef, Delivery};
use core::ffi::CStr;

// ---- the C entry points: the pointer becomes a handle, the rest is safe code ----

/// The core behind a pointer from C, or None for null
///
/// # Safety
/// Unless null, `core` meets the contract of `CoreRef::new`.
unsafe fn core_of(core: *const alps_core) -> Option<CoreRef> {
    // SAFETY: the caller's contract above
    if core.is_null() { None } else { Some(unsafe { CoreRef::new(core as *mut alps_core) }) }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_is_ready(core: *const alps_core) -> bool {
    // SAFETY: the caller passes an initialised core (never null here, as in C)
    unsafe { CoreRef::new(core as *mut alps_core) }.is_ready()
}

/// Resets all state. ops must be complete.
#[no_mangle]
pub unsafe extern "C" fn alps_core_init(core: *mut alps_core, ops: *const alps_core_ops) {
    if core.is_null() || ops.is_null() {
        return;
    }
    // SAFETY: the caller passes writable storage for the core and readable ops
    let core = unsafe {
        ptr::write_bytes(core as *mut u8, 0, size_of::<alps_core>());
        ptr::copy_nonoverlapping(ops, addr_of_mut!((*core).ops), 1);
        CoreRef::new(core)
    };
    core.set_dev_type(ALPS_DEV_U1);
    core.set_power_state(ALPS_ACTION_INITIAL_START);
    core.set_t4_y_min(T4_COUNT_PER_ELECTRODE);
    core.set_previous_thumb(-1);
    core.store_lid_state(ALPS_LID_UNKNOWN);
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_recovery(core: *mut alps_core, action: u32, timestamp: u64) {
    // SAFETY: the caller passes an initialised core or null
    if let Some(core) = unsafe { core_of(core) } {
        recovery(core, action, timestamp)
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_wake_timer_fired(core: *mut alps_core, inactive: bool) {
    // SAFETY: as above
    if let Some(core) = unsafe { core_of(core) } {
        wake_timer_fired(core, inactive)
    }
}

/// Nothing can deliver any more: drop queued snapshots and their client references. Every queued
/// event is normally delivered by the caller that queued it, so this only covers a partial start.
#[no_mangle]
pub unsafe extern "C" fn alps_core_discard_deliveries(core: *mut alps_core) {
    // SAFETY: as above
    if let Some(core) = unsafe { core_of(core) } {
        discard_deliveries(core)
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_release_input(core: *mut alps_core, timestamp: u64) {
    // SAFETY: as above
    if let Some(core) = unsafe { core_of(core) } {
        release_input(core, timestamp)
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_handle_report(core: *mut alps_core, timestamp: u64, report_id: u32, data: *const u8, len: usize) {
    // SAFETY: as above
    let Some(core) = (unsafe { core_of(core) }) else { return };
    if !core.is_ready() || data.is_null() {
        return;
    }
    // SAFETY: the caller passes `len` readable bytes at `data`
    handle_report(core, timestamp, report_id, unsafe { core::slice::from_raw_parts(data, len) })
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_lid_notification(core: *mut alps_core, closed: bool) {
    // SAFETY: as above
    if let Some(core) = unsafe { core_of(core) } {
        core.store_lid_state(if closed { ALPS_LID_CLOSED } else { ALPS_LID_OPEN });
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_lid_snapshot(core: *mut alps_core, closed: bool) {
    // SAFETY: as above
    if let Some(core) = unsafe { core_of(core) } {
        // A notification during registration takes precedence over this snapshot.
        core.init_lid_state(if closed { ALPS_LID_CLOSED } else { ALPS_LID_OPEN });
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_lid_closed(core: *const alps_core) -> bool {
    // SAFETY: the caller passes an initialised core (never null here, as in C)
    lid_closed(unsafe { CoreRef::new(core as *mut alps_core) })
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_open_client(core: *mut alps_core, client: *mut c_void) {
    // SAFETY: the caller passes an initialised core or null
    if let Some(core) = unsafe { core_of(core) } {
        open_client(core, client)
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_close_client(core: *mut alps_core, client: *mut c_void) -> bool {
    // SAFETY: as above
    match unsafe { core_of(core) } {
        Some(core) => close_client(core, client),
        None => false,
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_release_client(core: *mut alps_core) {
    // SAFETY: as above
    if let Some(core) = unsafe { core_of(core) } {
        release_client(core)
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_client(core: *const alps_core) -> *mut c_void {
    // No lock: open-state queries may come from contexts that hold it. The pointer is only compared.
    // SAFETY: the caller passes an initialised core (never null here, as in C)
    unsafe { CoreRef::new(core as *mut alps_core) }.load_client()
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_set_touchpad_enabled(core: *mut alps_core, enable: bool, timestamp: u64) {
    // SAFETY: the caller passes an initialised core or null
    if let Some(core) = unsafe { core_of(core) } {
        set_touchpad_enabled(core, enable, timestamp)
    }
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_touchpad_enabled(core: *const alps_core) -> bool {
    // SAFETY: the caller passes an initialised core (never null here, as in C)
    !unsafe { CoreRef::new(core as *mut alps_core) }.touchpad_disabled()
}

#[no_mangle]
pub unsafe extern "C" fn alps_core_key_pressed(core: *mut alps_core, absolute_time: u64) {
    // SAFETY: the caller passes an initialised core or null
    if let Some(core) = unsafe { core_of(core) } {
        core.set_key_time(absolute_time);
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

// ---- feature report exchange (safe from here on) ----

/// Writes the request (and for a read fetches and validates the reply into bytes). The order matters:
/// the reply area is cleared before it is requested, so an empty or short reply cannot be mistaken for
/// stale data, and only the bytes the transport proved to have written are used.
fn exchange_feature(core: CoreRef, id: u8, bytes: &mut [u8], read: bool) -> c_int {
    let size = bytes.len();
    if core.has_interface() == 0 || size == 0 {
        return ALPS_E_BADARG;
    }
    let Some(ops) = core.feature_ops() else { return ALPS_E_GENERIC };

    let mut ret = ops.begin(size);
    if ret != ALPS_OK {
        return ret;
    }
    let Some(data) = ops.data(size) else { return ALPS_E_GENERIC };
    data.fill(bytes);
    ret = ops.send(id);
    if ret != ALPS_OK || !read {
        return ret;
    }

    ops.begin_reply(size);
    ret = ops.receive(id);
    if ret != ALPS_OK {
        return ret;
    }
    // Some transports leave the descriptor length at capacity: coverage tells what was really written
    let needed = alps_reply_length(id);
    // Fetch the bytes again: the platform may have replaced its buffer while preparing the reply
    let Some(data) = ops.data(size) else { return ALPS_E_GENERIC };
    if needed as usize > size || !ops.covers(needed) || data.first() != id {
        return ALPS_E_IO;
    }
    data.copy_to(&mut bytes[..needed as usize]);
    ALPS_OK
}

// ---- register I/O ----

fn u1_read_write_register(core: CoreRef, address: u32, read_val: Option<&mut u8>, write_val: u8) -> c_int {
    let read = read_val.is_some();
    if core.has_interface() == 0 {
        return ALPS_E_BADARG;
    }
    let mut input = [0u8; U1_FEATURE_REPORT_LEN];
    alps_build_u1_request(address, read, write_val, &mut input);
    let ret = exchange_feature(core, U1_FEATURE_REPORT_ID, &mut input, read);
    if let (ALPS_OK, Some(value)) = (ret, read_val) {
        *value = input[6];
    }
    ret
}

fn t4_read_write_register(core: CoreRef, address: u32, read_val: Option<&mut u8>, write_val: u8) -> c_int {
    let read = read_val.is_some();
    if core.has_interface() == 0 {
        return ALPS_E_BADARG;
    }
    let mut input = [0u8; T4_FEATURE_REPORT_LEN];
    alps_build_t4_request(address, read, write_val, &mut input);
    let ret = exchange_feature(core, T4_FEATURE_REPORT_ID, &mut input, read);
    let Some(read_val) = read_val else { return ret };
    if ret != ALPS_OK {
        return ret;
    }
    match alps_parse_t4_reply(&input, address) {
        Some(value) => {
            *read_val = value;
            ALPS_OK
        }
        None => {
            core.log_x(c"invalid T4 reply for register %x\n", address as c_uint);
            ALPS_E_IO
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
fn t4_probe(core: CoreRef, pri: &mut AlpsDev) -> c_int {
    let mut tmp = 0u8;
    if core.geometry_valid() == 0 {
        let buttonless = core.product_id() == HID_PRODUCT_ID_T4_BTNLESS;
        if buttonless {
            let ret = t4_read_write_register(core, T4_PRM_ID_CONFIG_3, Some(&mut tmp), 0);
            if ret != ALPS_OK {
                core.log_d(c"failed T4_PRM_ID_CONFIG_3 (%d)\n", ret);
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
    let mut ret = t4_read_write_register(core, PRM_SYS_CONFIG_1, Some(&mut tmp), 0);
    if ret != ALPS_OK {
        core.log_d(c"failed PRM_SYS_CONFIG_1 (%d)\n", ret);
        return ret;
    }
    tmp |= 0x02;

    ret = t4_read_write_register(core, PRM_SYS_CONFIG_1, None, tmp);
    if ret != ALPS_OK {
        core.log_d(c"failed PRM_SYS_CONFIG_1 (%d)\n", ret);
        return ret;
    }

    ret = t4_read_write_register(core, T4_PRM_FEED_CONFIG_1, None, T4_I2C_ABS);
    if ret != ALPS_OK {
        core.log_d(c"failed T4_PRM_FEED_CONFIG_1 (%d)\n", ret);
        return ret;
    }

    ret = t4_read_write_register(core, T4_PRM_FEED_CONFIG_4, None, T4_FEEDCFG4_ADVANCED_ABS_ENABLE);
    if ret != ALPS_OK {
        core.log_d(c"failed T4_PRM_FEED_CONFIG_4 (%d)\n", ret);
        return ret;
    }
    ALPS_OK
}

fn t4_device_init(core: CoreRef) -> bool {
    core.set_ready(false);

    let mut pri = AlpsDev::default();

    // has_interface is cleared on stop; this is also called from the wake-up path
    if core.has_interface() == 0 {
        core.log(c"HID interface not found\n");
        return false;
    }
    if t4_probe(core, &mut pri) != ALPS_OK {
        core.set_geometry_valid(0);
        core.set_ready(false);
        return false;
    }
    if core.geometry_valid() == 0 {
        // The Y range differs between T4 variants; use the probed geometry for inversion.
        core.set_t4_y_max(pri.y_max);
        core.set_t4_y_min(pri.y_min);
        core.set_geometry(pri.x_max, pri.y_max, 10240, 6140);
    }

    core.set_geometry_valid(1);
    core.set_ready(true);
    true
}

/// The register accesses of the U1 setup; returns the first failing status. Trackpoint setup is optional and
/// never fails the setup.
fn u1_probe(core: CoreRef, pri: &mut AlpsDev) -> c_int {
    let mut tmp = 0u8;
    let mut dev_ctrl = 0u8;

    // Read device control register.
    let mut ret = u1_read_write_register(core, ADDRESS_U1_DEV_CTRL_1, Some(&mut dev_ctrl), 0);
    if ret != ALPS_OK {
        return ret;
    }

    dev_ctrl &= !U1_DISABLE_DEV;
    dev_ctrl |= U1_TP_ABS_MODE;

    ret = u1_read_write_register(core, ADDRESS_U1_DEV_CTRL_1, None, dev_ctrl);
    if ret != ALPS_OK {
        return ret;
    }

    if core.geometry_valid() == 0 {
        // Read sensor geometry.
        let (mut lines_x, mut lines_y, mut pitch_x, mut pitch_y, mut resolution) = (0u8, 0u8, 0u8, 0u8, 0u8);
        for (address, value) in [
            (ADDRESS_U1_NUM_SENS_X, &mut lines_x),
            (ADDRESS_U1_NUM_SENS_Y, &mut lines_y),
            (ADDRESS_U1_PITCH_SENS_X, &mut pitch_x),
            (ADDRESS_U1_PITCH_SENS_Y, &mut pitch_y),
            (ADDRESS_U1_RESO_DWN_ABS, &mut resolution),
        ] {
            ret = u1_read_write_register(core, address, Some(value), 0);
            if ret != ALPS_OK {
                return ret;
            }
        }

        // Reject invalid geometry before calculating coordinate ranges.
        let Some(g) = alps_u1_geometry(lines_x, lines_y, pitch_x, pitch_y, resolution) else {
            core.log_u5(
                c"Invalid U1 geometry: sensors=%u,%u pitch=%u,%u resolution=%u\n",
                [lines_x as c_uint, lines_y as c_uint, pitch_x as c_uint, pitch_y as c_uint, resolution as c_uint],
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
    ret = u1_read_write_register(core, ADDRESS_U1_PAD_BTN, Some(&mut tmp), 0);
    if ret != ALPS_OK {
        return ret;
    }
    pri.btn_cnt = alps_u1_button_count(tmp);

    // Detect optional trackpoint support.
    ret = u1_read_write_register(core, ADDRESS_U1_DEVICE_TYP, Some(&mut tmp), 0);
    if ret != ALPS_OK {
        return ret;
    }

    if tmp & U1_DEVTYPE_SP_SUPPORT != 0 {
        dev_ctrl |= U1_SP_ABS_MODE;

        ret = u1_read_write_register(core, ADDRESS_U1_DEV_CTRL_1, None, dev_ctrl);
        if ret == ALPS_OK {
            ret = u1_read_write_register(core, ADDRESS_U1_SP_BTN, Some(&mut pri.sp_btn_info), 0);
        }

        if ret == ALPS_OK {
            pri.has_sp = 1;
        } else {
            // Trackpoint initialization is optional.
            core.log_d(c"Trackpoint initialization failed: %d\n", ret);
            pri.has_sp = 0;
        }
    }
    ALPS_OK
}

fn u1_device_init(core: CoreRef) -> bool {
    core.set_ready(false);

    let mut pri = AlpsDev::default();

    if core.has_interface() == 0 {
        return false;
    }

    let ret = u1_probe(core, &mut pri);
    if ret != ALPS_OK {
        core.set_geometry_valid(0);
        core.log_d(c"U1 initialization failed: %d\n", ret);
        core.set_ready(false);
        return false;
    }

    if core.geometry_valid() == 0 {
        core.set_geometry(pri.x_max, pri.y_max, pri.x_active_len_mm.wrapping_mul(10), pri.y_active_len_mm.wrapping_mul(10));
    }

    // the geometry was read fine; only the optional trackpoint setup can have failed
    core.set_geometry_valid(1);
    core.set_u1_button_count(pri.btn_cnt);
    core.set_has_stick((pri.has_sp != 0) as u8);
    core.set_ready(true);
    true
}

fn initialise_device(core: CoreRef) -> bool {
    // The interface can disappear while a wake-up is pending
    if core.has_interface() == 0 {
        core.set_ready(false);
        return false;
    }
    match core.dev_type() {
        ALPS_DEV_T4 => return t4_device_init(core),
        ALPS_DEV_U1 => return u1_device_init(core),
        _ => {}
    }
    core.set_ready(false);
    false
}

/// initialise_device() with back-off: the touchpad needs time to answer after a power loss (S4).
/// first_delay_ms is the settle time before the first attempt.
fn initialise_device_with_retry(core: CoreRef, first_delay_ms: u32) -> bool {
    // Delay (ms) before every further attempt: the firmware needs time to come back after a power loss
    const RETRY_DELAYS_MS: [u32; 5] = [50, 100, 250, 500, 1000];
    const ATTEMPTS: c_int = 1 + RETRY_DELAYS_MS.len() as c_int;

    for attempt in 0..ATTEMPTS {
        let delay_ms = if attempt == 0 { first_delay_ms } else { RETRY_DELAYS_MS[attempt as usize - 1] };

        if delay_ms != 0 {
            core.sleep_ms(delay_ms);
        }

        // The device may have been terminated while we were waiting
        if core.has_interface() == 0 {
            break;
        }

        if initialise_device(core) {
            core.log_dd(c"Initialization succeeded (attempt %d/%d)\n", attempt + 1, ATTEMPTS);
            return true;
        }

        core.log_dd(c"Initialization failed (attempt %d/%d)\n", attempt + 1, ATTEMPTS);
    }
    false
}

// ---- power and start/stop recovery ----

/// The initial six delays match the previous wake policy. Leave time between attempts
/// for the transport to finish resuming; a failed device must not poll indefinitely.
const WAKE_DELAYS_MS: [u32; 10] = [10, 50, 100, 250, 500, 1000, 2000, 4000, 8000, 8000];
const WAKE_ATTEMPT_COUNT: c_uint = WAKE_DELAYS_MS.len() as c_uint;

fn schedule_wake(core: CoreRef) -> c_int {
    let attempt = core.wake_attempt() as usize;
    let delay = WAKE_DELAYS_MS.get(attempt).copied().unwrap_or(WAKE_DELAYS_MS[WAKE_DELAYS_MS.len() - 1]);
    core.schedule_wake(delay).unwrap_or(ALPS_E_GENERIC)
}

fn schedule_wake_attempt(core: CoreRef) {
    let mut ret = schedule_wake(core);
    if ret != ALPS_OK {
        // Without a timer the device stays dead until the next sleep/wake cycle: try once more
        core.log_uu(c"Cannot schedule wake attempt %u: 0x%x, trying again\n", core.wake_attempt().wrapping_add(1), ret as c_uint);
        ret = schedule_wake(core);
        if ret != ALPS_OK {
            core.log_uu(c"Cannot schedule wake attempt %u: 0x%x\n", core.wake_attempt().wrapping_add(1), ret as c_uint);
        }
    }
}

fn recovery(core: CoreRef, action: u32, timestamp: u64) {
    if core.power_state() == ALPS_ACTION_STOP {
        return;
    }
    match action {
        ALPS_ACTION_INITIAL_START => {
            if core.power_state() == ALPS_ACTION_INITIAL_START {
                // set_geometry() publishes the geometry and makes the driver visible to VoodooInput, which needs
                // it when it starts. Synchronous so that in the normal case everything is ready when start()
                // returns; if this attempt fails, the background retry publishes it later.
                core.set_power_state(ALPS_ACTION_POWER_ON);
                if !initialise_device_with_retry(core, 0) {
                    // Keep trying with the wake back-off instead of leaving the touchpad dead until
                    // the next sleep/wake cycle (POWER_ON is only acted on after a POWER_OFF)
                    core.log(c"Initial device setup failed, retrying in the background\n");
                    core.set_wake_attempt(0);
                    schedule_wake_attempt(core);
                }
            }
        }
        ALPS_ACTION_POWER_ON => {
            if core.power_state() == ALPS_ACTION_POWER_OFF {
                core.set_power_state(action);
                core.set_wake_attempt(0);
                schedule_wake_attempt(core);
            }
        }
        ALPS_ACTION_POWER_OFF => {
            core.set_power_state(action);
            core.cancel_wake();
            core.set_wake_attempt(0);
            core.set_ready(false);
            release_input(core, timestamp);
            core.log(c"Going to sleep\n");
        }
        ALPS_ACTION_STOP => {
            core.set_power_state(action);
            core.cancel_wake();
            core.set_ready(false);
            if core.has_interface() != 0 {
                core.close_interface();
                core.set_has_interface(0);
            }
        }
        _ => {}
    }
}

fn wake_timer_fired(core: CoreRef, inactive: bool) {
    if core.power_state() != ALPS_ACTION_POWER_ON || inactive || core.has_interface() == 0 || core.is_ready() {
        return;
    }

    core.set_wake_attempt(core.wake_attempt().wrapping_add(1));
    let attempt = core.wake_attempt();
    if initialise_device(core) {
        core.log_uu(c"Wake initialization succeeded (attempt %u/%u)\n", attempt, WAKE_ATTEMPT_COUNT);
        return;
    }

    core.log_uu(c"Wake initialization failed (attempt %u/%u)\n", attempt, WAKE_ATTEMPT_COUNT);
    if attempt < WAKE_ATTEMPT_COUNT {
        schedule_wake_attempt(core);
    }
}

// ---- delivery queue ----

/// Called with the lock held. Returns None without a client or when no memory is left.
fn reserve_delivery_locked(core: CoreRef, release: bool) -> Option<Delivery> {
    if core.client().is_null() {
        return None;
    }
    let mut event = Some(core.first_delivery());
    if !core.first_delivery().client().is_null() {
        if release && core.release_delivery().client().is_null() {
            event = Some(core.release_delivery());
        } else {
            event = core.alloc_delivery();
        }
    }
    let event = event?;
    event.set_client(core.client());
    core.client_retain(event.client());
    event.set_next(None);
    event.set_touch(false);
    event.set_pointer(false);
    match core.delivery_tail() {
        Some(tail) => tail.set_next(Some(event)),
        None => core.set_delivery_head(Some(event)),
    }
    core.set_delivery_tail(Some(event));
    Some(event)
}

fn is_embedded(core: CoreRef, event: Delivery) -> bool {
    event == core.first_delivery() || event == core.release_delivery()
}

/// Called with the lock held. Reentrant reports append behind the current
/// delivery, including releases, without recursing into the client.
fn unlock_and_deliver(core: CoreRef) {
    if core.delivering() != 0 || core.delivery_head().is_none() {
        core.unlock();
        return;
    }
    core.set_delivering(1);
    while let Some(event) = core.delivery_head() {
        core.set_delivery_head(event.next());
        if core.delivery_head().is_none() {
            core.set_delivery_tail(None);
        }
        let client = event.client();
        let mut current = client == core.client();
        core.unlock();
        if current && event.touch() {
            core.send_touch(client, event);
        }
        if current && event.touch() && event.pointer() {
            core.lock();
            current = client == core.client();
            core.unlock();
        }
        if current && event.pointer() {
            core.send_pointer(client, event);
        }
        core.client_release(client);
        let embedded = is_embedded(core, event);
        if !embedded {
            core.release_memory(event);
        }
        core.lock();
        if embedded {
            event.set_client(null_mut());
        }
    }
    core.set_delivering(0);
    core.unlock();
}

fn discard_deliveries(core: CoreRef) {
    while let Some(event) = core.delivery_head() {
        core.set_delivery_head(event.next());
        if !event.client().is_null() {
            core.client_release(event.client());
            event.set_client(null_mut());
        }
        if !is_embedded(core, event) {
            core.release_memory(event);
        }
    }
    core.set_delivery_tail(None);
}

// ---- input state ----

fn set_pointer_locked(core: CoreRef, event: Delivery, timestamp: u64, dx: i32, dy: i32) {
    let buttons = core.pad_buttons() | core.stick_buttons();
    if dx == 0 && dy == 0 && buttons == core.sent_buttons() {
        return;
    }
    core.set_sent_buttons(buttons);
    event.set_pointer(true);
    event.set_relative(timestamp, dx, dy, buttons as i32);
}

fn snapshot_contacts(core: CoreRef, event: Delivery) {
    event.set_touch(true);
    core.snapshot_contacts(event);
}

/// Release both endpoints before input is disabled. Clear cached source state
/// even if the VoodooInput client has already disconnected.
fn release_input_locked(core: CoreRef, timestamp: u64, release_stick: bool) -> bool {
    let event = reserve_delivery_locked(core, true);
    if !core.client().is_null() && event.is_none() {
        return false;
    }
    core.set_pad_buttons(0);
    if release_stick {
        core.set_stick_buttons(0);
    }
    for i in 0..MAX_TOUCHES {
        let mut contact = core.contact(i);
        contact.valid = (contact.active != 0 || (contact.valid != 0 && contact.button_down != 0)) as u8;
        contact.active = 0;
        contact.button_down = 0;
        contact.timestamp = timestamp;
        core.set_contact(i, contact);
    }
    core.set_input_timestamp(timestamp);
    if let Some(event) = event {
        snapshot_contacts(core, event);
        set_pointer_locked(core, event, timestamp, 0, 0);
    }
    true
}

fn release_input(core: CoreRef, timestamp: u64) {
    core.lock();
    release_input_locked(core, timestamp, true);
    unlock_and_deliver(core);
}

fn suppress_contacts(core: CoreRef, timestamp: u64) -> bool {
    let key = core.key_time();
    key != 0 && timestamp >= key && timestamp - key < core.max_after_typing()
}

fn stick_event_locked(core: CoreRef, timestamp: u64, report: &[u8]) {
    let (dx, dy) = alps_stick_delta(report);
    core.set_stick_buttons(alps_stick_buttons(report));
    if dx == 0 && dy == 0 && (core.pad_buttons() | core.stick_buttons()) == core.sent_buttons() {
        return;
    }
    if let Some(event) = reserve_delivery_locked(core, false) {
        set_pointer_locked(core, event, timestamp, dx, dy);
    }
}

/// The decoder supplies device-specific contact decoding. Slot history stays at the
/// hardware index, including sparse slots and the first inactive lift frame.
fn decode_slot(core: CoreRef, t4: bool, report: &[u8], i: usize) -> Option<(u32, u32)> {
    if t4 {
        alps_t4_decode_contact(&report[T4_CONTACT_OFFSET + 5 * i..][..5], core.t4_y_min(), core.t4_y_max())
    } else {
        alps_u1_decode_contact(&report[U1_CONTACT_OFFSET + 5 * i..][..5])
    }
}

fn touch_event_locked(core: CoreRef, timestamp: u64, click: bool, t4: bool, report: &[u8]) {
    let Some(event) = reserve_delivery_locked(core, false) else { return };
    if core.previous_thumb() >= 0 {
        let index = core.previous_thumb() as usize;
        if index < MAX_TOUCHES {
            let mut contact = core.contact(index);
            contact.thumb = 0;
            core.set_contact(index, contact);
        }
    }
    core.set_previous_thumb(-1);
    let suppress = suppress_contacts(core, timestamp);
    let mut count = 0u32;
    let mut lowest_y = 0u32;
    let mut lowest: i32 = -1;
    for i in 0..MAX_TOUCHES {
        let mut slot = core.contact(i);
        let decoded = if suppress { None } else { decode_slot(core, t4, report, i) };
        let active = decoded.is_some();
        slot.valid = (active || slot.active != 0 || (slot.valid != 0 && slot.button_down != 0)) as u8;
        slot.active = active as u8;
        slot.button_down = click as u8;
        slot.prev_x = slot.x;
        slot.prev_y = slot.y;
        slot.timestamp = timestamp;
        if let Some((x, y)) = decoded {
            slot.x = x;
            slot.y = y;
            count += 1;
            if y >= lowest_y {
                lowest_y = y;
                lowest = i as i32;
            }
        }
        core.set_contact(i, slot);
    }
    if lowest >= 0 && (count >= 4 || click) {
        let mut contact = core.contact(lowest as usize);
        contact.thumb = 1;
        core.set_contact(lowest as usize, contact);
        core.set_previous_thumb(lowest);
    }
    core.set_input_timestamp(timestamp);
    snapshot_contacts(core, event);
    set_pointer_locked(core, event, timestamp, 0, 0);
}

/// Called with the lock held for every touchpad report: drops it while the touchpad is switched off,
/// releasing the contacts once.
fn drop_touchpad_report_locked(core: CoreRef, timestamp: u64) -> bool {
    if !core.touchpad_disabled() {
        core.set_touchpad_released(0);
        return false;
    }
    if core.touchpad_released() == 0 {
        core.set_touchpad_released(release_input_locked(core, timestamp, false) as u8);
    }
    true
}

/// `data` is the report as received; the core is ready
fn handle_report(core: CoreRef, timestamp: u64, report_id: u32, data: &[u8]) {
    let Some((kind, size)) = alps_classify_input(core.dev_type() == ALPS_DEV_T4, report_id) else {
        return;
    };
    if data.len() < size {
        return;
    }
    let lid_closed = lid_closed(core);

    // The report length is device-controlled: only the bytes this report kind needs are copied
    let mut frame = [0u8; T4_INPUT_REPORT_LEN];
    frame[..size].copy_from_slice(&data[..size]);
    let stick = kind == ReportKind::U1Stick;

    core.lock();
    if core.is_ready() && !core.client().is_null() {
        if lid_closed {
            if core.lid_released() == 0 {
                core.set_lid_released(release_input_locked(core, timestamp, true) as u8);
            }
        } else {
            core.set_lid_released(0);
            if stick {
                if core.has_stick() != 0 {
                    stick_event_locked(core, timestamp, &frame);
                }
            } else if !drop_touchpad_report_locked(core, timestamp) {
                if core.dev_type() == ALPS_DEV_T4 {
                    touch_event_locked(core, timestamp, frame[T4_BUTTON_OFFSET] != 0, true, &frame);
                } else {
                    let clickpad = core.u1_button_count() == 1;
                    core.set_pad_buttons(alps_u1_pad_buttons(frame[1], clickpad));
                    touch_event_locked(core, timestamp, alps_u1_click(frame[1], clickpad), false, &frame);
                }
            }
        }
    }
    unlock_and_deliver(core);
}

// ---- lid state, client and keyboard interaction ----

fn lid_closed(core: CoreRef) -> bool {
    let state = core.lid_state();
    if state == ALPS_LID_UNKNOWN {
        return core.lid_query().unwrap_or(false);
    }
    state != ALPS_LID_OPEN
}

fn open_client(core: CoreRef, client: *mut c_void) {
    if client.is_null() {
        return;
    }
    core.client_retain(client);
    core.lock();
    // A second open must not leak the first retain
    let previous = core.client();
    if previous != client {
        core.set_sent_buttons(0);
    }
    core.store_client(client);
    core.unlock();
    if !previous.is_null() {
        core.client_release(previous);
    }
}

fn close_client(core: CoreRef, client: *mut c_void) -> bool {
    core.lock();
    let mut previous: *mut c_void = null_mut();
    if !client.is_null() && core.client() == client {
        previous = core.client();
        core.store_client(null_mut());
    }
    core.unlock();
    if previous.is_null() {
        return false;
    }
    core.client_release(previous);
    true
}

fn release_client(core: CoreRef) {
    core.lock();
    let previous = core.client();
    core.store_client(null_mut());
    core.unlock();
    if !previous.is_null() {
        core.client_release(previous);
    }
}

fn set_touchpad_enabled(core: CoreRef, enable: bool, timestamp: u64) {
    core.lock();
    core.set_touchpad_disabled(!enable);
    // Lift the fingers right away instead of waiting for the next report
    if !enable && core.touchpad_released() == 0 {
        core.set_touchpad_released(release_input_locked(core, timestamp, false) as u8);
    }
    if enable {
        core.set_touchpad_released(0);
    }
    unlock_and_deliver(core);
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
