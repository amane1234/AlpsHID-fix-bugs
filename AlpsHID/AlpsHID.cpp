/*This code is derived and adapted from VoodooI2CHID's Multitouch Event Driver and Precision
  Touchpad Event Driver (https://github.com/alexandred/VoodooI2C) and the Linux kernel driver
  for the alps t4 touchpad (https://github.com/torvalds/linux/blob/master/drivers/hid/hid-alps.c) */

// IOKit glue only. The driver logic is AlpsCore.c.

#include "AlpsHID.hpp"
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/task.h>


#define super IOHIDEventService
OSDefineMetaClassAndStructors(AlpsHIDEventDriver, IOHIDEventService);

// I2C transports may call writeBytes() with the actual reply but leave the
// descriptor length at capacity. Track the protocol prefix independently.
class AlpsFeatureBuffer : public IOBufferMemoryDescriptor {
    OSDeclareDefaultStructors(AlpsFeatureBuffer);
public:
    void beginReply() { __atomic_store_n(&coverage, 0U, __ATOMIC_RELAXED); }
    // Direct-mapped transports report length without using writeBytes() (see alps_covers).
    bool covers(unsigned length) const {
        return alps_covers(__atomic_load_n(&coverage, __ATOMIC_ACQUIRE), getLength(), length);
    }
    IOByteCount writeBytes(IOByteCount offset, const void* bytes, IOByteCount length) override {
        auto written = IOBufferMemoryDescriptor::writeBytes(offset, bytes, length);
        __atomic_fetch_or(&coverage, alps_coverage_mask(offset, written), __ATOMIC_RELEASE);
        return written;
    }
private:
    unsigned coverage = 0;
};
OSDefineMetaClassAndStructors(AlpsFeatureBuffer, IOBufferMemoryDescriptor);

// ---- platform callbacks for the core ----

void AlpsHIDEventDriver::opLock(void* ctx) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    if (driver->input_lock)
        IOLockLock(driver->input_lock);
}

void AlpsHIDEventDriver::opUnlock(void* ctx) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    if (driver->input_lock)
        IOLockUnlock(driver->input_lock);
}

void* AlpsHIDEventDriver::opAlloc(void*, size_t size) {
    return IOMalloc(size);
}

void AlpsHIDEventDriver::opFree(void*, void* p, size_t size) {
    IOFree(p, size);
}

void AlpsHIDEventDriver::opClientRetain(void*, void* client) {
    static_cast<IOService*>(client)->retain();
}

void AlpsHIDEventDriver::opClientRelease(void*, void* client) {
    static_cast<IOService*>(client)->release();
}

void AlpsHIDEventDriver::opSendTouch(void* ctx, void* client, const struct alps_touch_event* event) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    VoodooInputEvent& message = driver->touch_message;
    message.contact_count = MAX_TOUCHES;
    message.timestamp = event->timestamp;
    for (int i = 0; i < MAX_TOUCHES; ++i) {
        const alps_contact& in = event->contacts[i];
        auto& out = message.transducers[i];
        out.type = VoodooInputTransducerType::FINGER;
        out.secondaryId = i;
        out.fingerType = in.thumb ? kMT2FingerTypeThumb :
            static_cast<MT2FingerType>(kMT2FingerTypeIndexFinger + i % 4);
        out.isValid = in.valid;
        out.isTransducerActive = in.active;
        out.isPhysicalButtonDown = in.button_down;
        out.currentCoordinates.x = in.x;
        out.currentCoordinates.y = in.y;
        out.previousCoordinates.x = in.prev_x;
        out.previousCoordinates.y = in.prev_y;
        out.timestamp = in.timestamp;
    }
    driver->IOHIDEventService::messageClient(kIOMessageVoodooInputMessage, static_cast<IOService*>(client), &message, sizeof(message));
}

void AlpsHIDEventDriver::opSendPointer(void* ctx, void* client, const struct alps_pointer_event* event) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    RelativePointerEvent& message = driver->pointer_message;
    message = {};
    message.dx = event->dx;
    message.dy = event->dy;
    message.buttons = event->buttons;
    message.timestamp = event->timestamp;
    driver->IOHIDEventService::messageClient(kIOMessageVoodooTrackpointRelativePointer, static_cast<IOService*>(client), &message, sizeof(message));
}

int AlpsHIDEventDriver::opExchangeFeature(void* ctx, uint8_t id, uint8_t* bytes, size_t size, bool read) {
    return static_cast<AlpsHIDEventDriver*>(ctx)->exchangeFeature(id, bytes, size, read);
}

void AlpsHIDEventDriver::opSleep(void*, uint32_t ms) {
    IOSleep(ms);
}

int AlpsHIDEventDriver::opScheduleWake(void* ctx, uint32_t ms) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    return driver->wake_timer ? driver->wake_timer->setTimeoutMS(ms) : kIOReturnNotReady;
}

void AlpsHIDEventDriver::opCancelWake(void* ctx) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    if (driver->wake_timer)
        driver->wake_timer->cancelTimeout();
}

void AlpsHIDEventDriver::opCloseInterface(void* ctx) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    if (driver->hid_interface) {
        driver->hid_interface->close(driver);
        driver->hid_interface = nullptr;
    }
}

void AlpsHIDEventDriver::opSetGeometry(void* ctx, uint32_t lx, uint32_t ly, uint32_t px, uint32_t py) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    driver->setProperty(VOODOO_INPUT_LOGICAL_MAX_X_KEY, lx, 32);
    driver->setProperty(VOODOO_INPUT_LOGICAL_MAX_Y_KEY, ly, 32);
    driver->setProperty(VOODOO_INPUT_PHYSICAL_MAX_X_KEY, px, 32);
    driver->setProperty(VOODOO_INPUT_PHYSICAL_MAX_Y_KEY, py, 32);
}

void AlpsHIDEventDriver::opLog(void* ctx, const char* fmt, va_list args) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    char text[160];
    vsnprintf(text, sizeof(text), fmt, args);
    IOLog("%s::%s %s", driver->getName(), driver->name ? driver->name : "unknown", text);
}

// ---- IOKit ----

bool AlpsHIDEventDriver::init(OSDictionary* properties) {
    // The core is used by free() even when init() fails, so set it up first
    alps_core_ops ops = {};
    ops.ctx = this;
    ops.lock = opLock;
    ops.unlock = opUnlock;
    ops.alloc = opAlloc;
    ops.release_memory = opFree;
    ops.client_retain = opClientRetain;
    ops.client_release = opClientRelease;
    ops.send_touch = opSendTouch;
    ops.send_pointer = opSendPointer;
    ops.exchange_feature = opExchangeFeature;
    ops.sleep_ms = opSleep;
    ops.schedule_wake = opScheduleWake;
    ops.cancel_wake = opCancelWake;
    ops.close_interface = opCloseInterface;
    ops.set_geometry = opSetGeometry;
    ops.log = opLog;
    alps_core_init(&core, &ops);
    return super::init(properties);
}

IOReturn AlpsHIDEventDriver::lidChanged(void* target, void*, UInt32 type, IOService*, void* argument, vm_size_t) {
    if (type == kIOPMMessageClamshellStateChange) {
        auto* driver = static_cast<AlpsHIDEventDriver*>(target);
        unsigned closed = (reinterpret_cast<uintptr_t>(argument) & kClamshellStateBit) != 0;
        __atomic_store_n(&driver->lid_state, closed, __ATOMIC_RELEASE);
    }
    return kIOReturnSuccess;
}

void AlpsHIDEventDriver::handleInterruptReport(AbsoluteTime timestamp, IOMemoryDescriptor* report, IOHIDReportType report_type, UInt32 report_id) {
    if (!alps_core_is_ready(&core) || !input_lock || !report || report_type != kIOHIDReportTypeInput)
        return;

    // The report length is device-controlled: never read more than the largest report the core decodes
    uint8_t data[sizeof(struct t4_input_report)];
    UInt64 available = report->getLength();
    UInt32 length = available < sizeof(data) ? (UInt32)available : (UInt32)sizeof(data);
    UInt32 copied = (UInt32)report->readBytes(0, data, length);

    unsigned closed = __atomic_load_n(&lid_state, __ATOMIC_ACQUIRE);
    if (closed == 2) {
        auto* root = getPMRootDomain();
        closed = root && root->getProperty("AppleClamshellState") == kOSBooleanTrue;
    }

    alps_core_handle_report(&core, timestamp, report_id, data, copied, closed != 0);
}

bool AlpsHIDEventDriver::start(IOService* provider) {
    uint64_t quiet_ns = 500000000;
    OSNumber* quiet = OSDynamicCast(OSNumber, getProperty("QuietTimeAfterTyping"));
    if (quiet != nullptr)
        quiet_ns = quiet->unsigned64BitValue() * 1000000;
    uint64_t max_after_typing = 0;
    nanoseconds_to_absolutetime(quiet_ns, &max_after_typing);
    core.max_after_typing = max_after_typing;
    if (!super::start(provider))
        return false;

    setProperty("VoodooI2CServices Supported", kOSBooleanTrue);

    return true;
}

bool AlpsHIDEventDriver::handleStart(IOService* provider) {

    auto* interface = OSDynamicCast(IOHIDInterface, provider);

    if (!interface)
        return false;

    if (!alps_vendor_supported(interface->getVendorID()))
        return false;

    const alps_dev_type type = alps_dev_type_for_product(interface->getProductID());
    if (type == ALPS_DEV_UNSUPPORTED)
        return false;
    core.dev_type = type;
    core.product_id = interface->getProductID();

    input_lock = IOLockAlloc();
    if (!input_lock)
        return false;

    auto* root = getPMRootDomain();
    if (root) {
        lid_notifier = root->registerInterest(gIOGeneralInterest, lidChanged, this);
        if (lid_notifier) {
            unsigned unknown = 2;
            unsigned closed = root->getProperty("AppleClamshellState") == kOSBooleanTrue;
            // A notification during registration takes precedence over this snapshot.
            __atomic_compare_exchange_n(&lid_state, &unknown, closed, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
        }
    }
    recovery_loop = IOWorkLoop::workLoop();
    if (!recovery_loop)
        return false;
    wake_timer = IOTimerEventSource::timerEventSource(this, wakeTimerFired);
    if (!wake_timer || recovery_loop->addEventSource(wake_timer) != kIOReturnSuccess)
        return false;

    if (!interface->open(this, 0, OSMemberFunctionCast(IOHIDInterface::InterruptReportAction, this, &AlpsHIDEventDriver::handleInterruptReport), NULL)) {
        return false;
    }

    hid_interface = interface;
    core.has_interface = true;

    // getProduct() returns an OSString*. It used to be cast to char* and then printed with %s,
    // i.e. the OSString object itself was read as if it were the text.
    OSString* product = hid_interface->getProduct();
    name = product ? product->getCStringNoCopy() : "unknown";

    // Documented order: PMinit(), joinPMtree(), registerPowerDriver()
    PMinit();
    hid_interface->joinPMtree(this);
    registerPowerDriver(this, VoodooI2CIOPMPowerStates, kVoodooI2CIOPMNumberPowerStates);

    updateRecovery(ALPS_ACTION_INITIAL_START);

    publishMultitouchInterface();

    return true;
}


IOReturn AlpsHIDEventDriver::setPowerState(
    unsigned long whichState,
    IOService* whatDevice
) {
    // The return value of a setPowerState() callback is "microseconds until the change is complete"
    // (kIOPMAckImplied == 0 means: done). An IOReturn error code here is read as an enormous delay.
    if (whatDevice != this)
        return kIOPMAckImplied;

    updateRecovery(whichState ? ALPS_ACTION_POWER_ON : ALPS_ACTION_POWER_OFF);
    return kIOPMAckImplied;
}

void AlpsHIDEventDriver::updateRecovery(alps_recovery_action action) {
    if (recovery_loop) {
        recovery_loop->runAction([](OSObject* owner, void* arg, void*, void*, void*) -> IOReturn {
            auto* driver = static_cast<AlpsHIDEventDriver*>(owner);
            AbsoluteTime timestamp;
            clock_get_uptime(&timestamp);
            alps_core_recovery(&driver->core, *static_cast<alps_recovery_action*>(arg), timestamp);
            return kIOReturnSuccess;
        }, this, &action);
    }
}

void AlpsHIDEventDriver::wakeTimerFired(OSObject* owner, IOTimerEventSource*) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(owner);
    alps_core_wake_timer_fired(&driver->core, driver->isInactive());
}

IOReturn AlpsHIDEventDriver::publishMultitouchInterface() {
    setProperty("IOFBTransform", 0ull, 32);
    setProperty("VoodooInputSupported", kOSBooleanTrue);

    return kIOReturnSuccess;
}

void AlpsHIDEventDriver::handleStop(IOService* provider) {
    if (lid_notifier) {
        lid_notifier->remove();
        lid_notifier = nullptr;
    }
    updateRecovery(ALPS_ACTION_STOP);

    OSObject* previous = static_cast<IOService*>(alps_core_take_client(&core));
    OSSafeReleaseNULL(previous);

    PMstop();
    super::handleStop(provider);
}

IOReturn AlpsHIDEventDriver::message(UInt32 type, IOService* provider, void* argument)
{
    switch (type)
    {
        // VoodooPS2Keyboard's touchpad on/off key. These were declared but never handled, so the key did nothing.
        case kKeyboardGetTouchStatus:
        {
            if (!argument)
                return kIOReturnBadArgument;
            *static_cast<bool*>(argument) = alps_core_touchpad_enabled(&core);
            return kIOReturnSuccess;
        }

        case kKeyboardSetTouchStatus:
        {
            if (!argument)
                return kIOReturnBadArgument;
            bool enable = *static_cast<bool*>(argument);
            IOLog("%s::%s Touchpad %s by keyboard\n", getName(), name ? name : "unknown", enable ? "enabled" : "disabled");
            AbsoluteTime timestamp;
            clock_get_uptime(&timestamp);
            alps_core_set_touchpad_enabled(&core, enable, timestamp);
            return kIOReturnSuccess;
        }

        case kKeyboardKeyPressTime:
        {
            if (!argument)
                return kIOReturnBadArgument;

            //  Remember last time key was pressed
            uint64_t time;
            nanoseconds_to_absolutetime(*static_cast<const uint64_t*>(argument), &time);
            alps_core_key_pressed(&core, time);
            return kIOReturnSuccess;
        }
    }

    // Don't swallow messages we don't handle ourselves
    return super::message(type, provider, argument);
}

void AlpsHIDEventDriver::free() {
    if (lid_notifier) {
        lid_notifier->remove();
        lid_notifier = nullptr;
    }
    alps_core_discard_deliveries(&core);
    OSSafeReleaseNULL(feature_buffer);
    // Keep the loop alive through the final PM/termination callbacks and partial starts.
    if (wake_timer && wake_timer->getWorkLoop())
        recovery_loop->removeEventSource(wake_timer);
    OSSafeReleaseNULL(wake_timer);
    OSSafeReleaseNULL(recovery_loop);
    OSObject* previous = static_cast<IOService*>(alps_core_take_client(&core));
    OSSafeReleaseNULL(previous);
    if (input_lock) {
        IOLockFree(input_lock);
        input_lock = nullptr;
    }
    super::free();
}

bool AlpsHIDEventDriver::didTerminate(IOService* provider, IOOptionBits options, bool* defer) {
    updateRecovery(ALPS_ACTION_STOP);

    return super::didTerminate(provider, options, defer);
}

// Only the recovery work loop calls register I/O. getReport/setReport are
// synchronous and the descriptor belongs to this device for its lifetime.
IOReturn AlpsHIDEventDriver::exchangeFeature(UInt8 id, UInt8* bytes, size_t size, bool read) {
    if (!hid_interface || !bytes || !size)
        return kIOReturnBadArgument;
    // The buffer is sized by the first request. setLength() beyond the capacity is invalid, so
    // replace it if a larger report ever comes along (T4 and U1 use different lengths).
    if (feature_buffer && feature_buffer->getCapacity() < size)
        OSSafeReleaseNULL(feature_buffer);
    if (!feature_buffer) {
        feature_buffer = new AlpsFeatureBuffer;
        if (!feature_buffer || !feature_buffer->initWithPhysicalMask(kernel_task, kIODirectionInOut, size, 1, 0)) {
            OSSafeReleaseNULL(feature_buffer);
            return kIOReturnNoMemory;
        }
    }

    feature_buffer->setLength(size);
    auto* data = static_cast<UInt8*>(feature_buffer->getBytesNoCopy());
    memcpy(data, bytes, size);
    auto ret = hid_interface->setReport(feature_buffer, kIOHIDReportTypeFeature, id);
    if (ret != kIOReturnSuccess || !read)
        return ret;

    feature_buffer->setLength(size);
    bzero(data, size);
    feature_buffer->beginReply();
    ret = hid_interface->getReport(feature_buffer, kIOHIDReportTypeFeature, id);
    if (ret != kIOReturnSuccess)
        return ret;
    // Some transports leave the descriptor length at capacity. Clearing the
    // request first also catches empty replies and avoids reusing stale data.
    unsigned needed = alps_reply_length(id);
    if (needed > size || !feature_buffer->covers(needed) || data[0] != id)
        return kIOReturnIOError;
    memcpy(bytes, data, needed);
    return kIOReturnSuccess;
}

bool AlpsHIDEventDriver::handleOpen(IOService *forClient, IOOptionBits options, void *arg) {
    if (forClient && forClient->getProperty(VOODOO_INPUT_IDENTIFIER)) {
        forClient->retain();
        OSObject* previous = static_cast<IOService*>(alps_core_set_client(&core, forClient));
        OSSafeReleaseNULL(previous);
        return true;
    }

    return super::handleOpen(forClient, options, arg);
}

void AlpsHIDEventDriver::handleClose(IOService *forClient, IOOptionBits options) {
    // Any client can close: only drop the VoodooInput reference when it is VoodooInput that closes,
    // otherwise the pointer used by the report handlers would dangle.
    if (forClient && forClient == alps_core_client(&core)) {
        OSObject* previous = static_cast<IOService*>(alps_core_clear_client(&core, forClient));
        OSSafeReleaseNULL(previous);
        // VoodooInput was never registered with IOHIDEventService::handleOpen()
        return;
    }

    super::handleClose(forClient, options);
}

// IOService::close() only calls handleClose() when handleIsOpen() says the client is open.
// VoodooInput is opened outside IOHIDEventService's bookkeeping, so without this override its
// close() was ignored: the retain leaked and the report handlers kept messaging a stopped client.
bool AlpsHIDEventDriver::handleIsOpen(const IOService *forClient) const {
    void* client = alps_core_client(&core);
    if (forClient == nullptr) {
        if (client)
            return true;
    } else if (forClient == client) {
        return true;
    }

    return super::handleIsOpen(forClient);
}
