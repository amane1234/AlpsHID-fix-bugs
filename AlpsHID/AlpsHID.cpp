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

// The buffer is sized by the first request. setLength() beyond the capacity is invalid, so
// replace it if a larger report ever comes along (T4 and U1 use different lengths).
int AlpsHIDEventDriver::opFeatureBegin(void* ctx, size_t size) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    if (!driver->hid_interface)
        return kIOReturnBadArgument;
    if (driver->feature_buffer && driver->feature_buffer->getCapacity() < size)
        OSSafeReleaseNULL(driver->feature_buffer);
    if (!driver->feature_buffer) {
        driver->feature_buffer = new AlpsFeatureBuffer;
        if (!driver->feature_buffer || !driver->feature_buffer->initWithPhysicalMask(kernel_task, kIODirectionInOut, size, 1, 0)) {
            OSSafeReleaseNULL(driver->feature_buffer);
            return kIOReturnNoMemory;
        }
    }
    driver->feature_buffer->setLength(size);
    return kIOReturnSuccess;
}

uint8_t* AlpsHIDEventDriver::opFeatureData(void* ctx) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    return driver->feature_buffer ? static_cast<uint8_t*>(driver->feature_buffer->getBytesNoCopy()) : nullptr;
}

int AlpsHIDEventDriver::opFeatureSend(void* ctx, uint8_t id) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    if (!driver->hid_interface || !driver->feature_buffer)
        return kIOReturnBadArgument;
    return driver->hid_interface->setReport(driver->feature_buffer, kIOHIDReportTypeFeature, id);
}

void AlpsHIDEventDriver::opFeatureBeginReply(void* ctx, size_t size) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    if (!driver->feature_buffer)
        return;
    driver->feature_buffer->setLength(size);
    bzero(driver->feature_buffer->getBytesNoCopy(), size);
    driver->feature_buffer->beginReply();
}

int AlpsHIDEventDriver::opFeatureReceive(void* ctx, uint8_t id) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    if (!driver->hid_interface || !driver->feature_buffer)
        return kIOReturnBadArgument;
    return driver->hid_interface->getReport(driver->feature_buffer, kIOHIDReportTypeFeature, id);
}

bool AlpsHIDEventDriver::opFeatureCovers(void* ctx, unsigned length) {
    auto* driver = static_cast<AlpsHIDEventDriver*>(ctx);
    return driver->feature_buffer && driver->feature_buffer->covers(length);
}

bool AlpsHIDEventDriver::opLidQuery(void* ctx) {
    auto* root = static_cast<AlpsHIDEventDriver*>(ctx)->getPMRootDomain();
    return root && root->getProperty("AppleClamshellState") == kOSBooleanTrue;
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
    // VoodooInput needs all five properties when it starts and never retries, so it may only see this driver now
    driver->publishMultitouchInterface();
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
    ops.feature_begin = opFeatureBegin;
    ops.feature_data = opFeatureData;
    ops.feature_send = opFeatureSend;
    ops.feature_begin_reply = opFeatureBeginReply;
    ops.feature_receive = opFeatureReceive;
    ops.feature_covers = opFeatureCovers;
    ops.lid_query = opLidQuery;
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
        alps_core_lid_notification(&driver->core, (reinterpret_cast<uintptr_t>(argument) & kClamshellStateBit) != 0);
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

    alps_core_handle_report(&core, timestamp, report_id, data, copied);
}

bool AlpsHIDEventDriver::start(IOService* provider) {
    // Ignoring touches right after a key press is opt-in; 0 turns it off in the core
    uint64_t quiet_ns = 500000000;
    OSNumber* quiet = OSDynamicCast(OSNumber, getProperty("QuietTimeAfterTyping"));
    if (quiet != nullptr)
        quiet_ns = quiet->unsigned64BitValue() * 1000000;
    if (getProperty("SuppressTouchWhileTyping") != kOSBooleanTrue)
        quiet_ns = 0;
    uint64_t max_after_typing = 0;
    nanoseconds_to_absolutetime(quiet_ns, &max_after_typing);
    core.max_after_typing = max_after_typing;
    if (!super::start(provider))
        return false;

    setProperty("VoodooI2CServices Supported", kOSBooleanTrue);

    // From now on publishMultitouchInterface() has to ask for matching itself. If the geometry arrived while
    // super::start() was still running, match again now: either order ends with the driver matched.
    __atomic_store_n(&start_complete, true, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&multitouch_published, __ATOMIC_SEQ_CST))
        registerService();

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
        if (lid_notifier)
            alps_core_lid_snapshot(&core, root->getProperty("AppleClamshellState") == kOSBooleanTrue);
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

    // The multitouch interface is published by the first successful setup (opSetGeometry), not here: when the
    // device does not answer yet, VoodooInput would start without geometry and fail for good.
    updateRecovery(ALPS_ACTION_INITIAL_START);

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
    __atomic_store_n(&multitouch_published, true, __ATOMIC_SEQ_CST);

    // Matching is evaluated by registerService(). Before start() has finished, start() registers the driver
    // itself; after that a property change alone would not match VoodooInput.
    if (__atomic_load_n(&start_complete, __ATOMIC_SEQ_CST))
        registerService();

    return kIOReturnSuccess;
}

void AlpsHIDEventDriver::handleStop(IOService* provider) {
    if (lid_notifier) {
        lid_notifier->remove();
        lid_notifier = nullptr;
    }
    updateRecovery(ALPS_ACTION_STOP);
    alps_core_release_client(&core);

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
    alps_core_release_client(&core);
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

bool AlpsHIDEventDriver::handleOpen(IOService *forClient, IOOptionBits options, void *arg) {
    if (forClient && forClient->getProperty(VOODOO_INPUT_IDENTIFIER)) {
        alps_core_open_client(&core, forClient);
        return true;
    }

    return super::handleOpen(forClient, options, arg);
}

void AlpsHIDEventDriver::handleClose(IOService *forClient, IOOptionBits options) {
    // Any client can close: only drop the VoodooInput reference when it is VoodooInput that closes,
    // otherwise the pointer used by the report handlers would dangle.
    if (forClient && alps_core_close_client(&core, forClient)) {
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
