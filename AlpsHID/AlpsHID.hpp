/*This code is derived and adapted from VoodooI2CHID's Multitouch Event Driver and Precision
Touchpad Event Driver (https://github.com/alexandred/VoodooI2C) and the Linux kernel driver
for the alps t4 touchpad (https://github.com/torvalds/linux/blob/master/drivers/hid/hid-alps.c)

The driver logic lives in AlpsCore.c (plain C). This class is the IOKit glue around it. */

#ifndef AlpsHIDEventDriver_hpp
#define AlpsHIDEventDriver_hpp

// Keeps Apple's IOHIDEventDriver.h out of the build (this driver supplies its own event handling)
#define _IOKIT_HID_IOHIDEVENTDRIVER_H

#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOService.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLocks.h>
#include <IOKit/hid/IOHIDInterface.h>
#include <kern/clock.h>

#include <IOKit/hid/IOHIDEvent.h>
#include <IOKit/hid/IOHIDEventService.h>
#include <IOKit/hid/IOHIDEventTypes.h>
#include <IOKit/hidsystem/IOHIDTypes.h>
#include <IOKit/hid/IOHIDPrivateKeys.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <IOKit/hid/IOHIDDevice.h>

#include "../VoodooInput/VoodooInput/VoodooInputMultitouch/VoodooInputTransducer.h"
#include "../VoodooInput/VoodooInput/VoodooInputMultitouch/VoodooInputMessages.h"
#include "../VoodooInput/VoodooInput/Trackpoint/TrackpointDevice.hpp"

#include "helpers.hpp"
#include "AlpsCore.h"

// Message types defined by ApplePS2Keyboard
enum {
    // from keyboard to mouse/touchpad
    kKeyboardSetTouchStatus = iokit_vendor_specific_msg(100),   // set disable/enable touchpad (data is bool*)
    kKeyboardGetTouchStatus = iokit_vendor_specific_msg(101),   // get disable/enable touchpad (data is bool*)
    kKeyboardKeyPressTime = iokit_vendor_specific_msg(110)      // notify of timestamp a non-modifier key was pressed (data is uint64_t*)
};

class AlpsFeatureBuffer;

class AlpsHIDEventDriver : public IOHIDEventService {
    OSDeclareDefaultStructors(AlpsHIDEventDriver);

public:
    void handleInterruptReport(AbsoluteTime timestamp, IOMemoryDescriptor *report, IOHIDReportType report_type, UInt32 report_id);

    bool init(OSDictionary* properties = nullptr) override;
    void free() override;
    bool start(IOService* provider) override;
    bool handleStart(IOService* provider) override;
    void handleStop(IOService* provider) override;
    bool handleOpen(IOService *forClient, IOOptionBits options, void *arg) override;
    void handleClose(IOService *forClient, IOOptionBits options) override;
    bool handleIsOpen(const IOService *forClient) const override;
    virtual IOReturn message(UInt32 type, IOService* provider, void* argument) override;
    bool didTerminate(IOService* provider, IOOptionBits options, bool* defer) override;
    IOReturn setPowerState(unsigned long whichState, IOService* whatDevice) override;

    // Makes the driver visible to VoodooInput. Called when the sensor geometry is known (see opSetGeometry):
    // VoodooInput refuses to start without it and does not try again.
    IOReturn publishMultitouchInterface();

protected:
    const char* name = nullptr;
    IOHIDInterface* hid_interface = nullptr;

private:
    // All driver logic: device setup, power recovery, input state and the delivery queue (AlpsCore.c)
    struct alps_core core;

    // Set by publishMultitouchInterface() / the end of start(); decide whether the driver has to be matched again
    bool multitouch_published = false;
    bool start_complete = false;

    IONotifier* lid_notifier = nullptr;
    static IOReturn lidChanged(void* target, void*, UInt32 type, IOService*, void* argument, vm_size_t);

    // Serializes the core's input state, the delivery queue and the client pointer between the HID
    // interrupt path, the recovery work loop and VoodooInput open/close.
    IOLock* input_lock = nullptr;

    // Serializes power transitions and register I/O independently of the HID transport loop.
    IOWorkLoop* recovery_loop = nullptr;
    IOTimerEventSource* wake_timer = nullptr;
    void updateRecovery(alps_recovery_action action);
    static void wakeTimerFired(OSObject* owner, IOTimerEventSource* timer);

    // Only the context that is delivering touches these (the core never delivers concurrently)
    VoodooInputEvent touch_message = {};
    RelativePointerEvent pointer_message = {};

    // One reusable buffer for the core's feature report exchanges (AlpsCore.c decides the sequence)
    AlpsFeatureBuffer* feature_buffer = nullptr;

    // Platform callbacks for the core
    static void opLock(void* ctx);
    static void opUnlock(void* ctx);
    static void* opAlloc(void* ctx, size_t size);
    static void opFree(void* ctx, void* p, size_t size);
    static void opClientRetain(void* ctx, void* client);
    static void opClientRelease(void* ctx, void* client);
    static void opSendTouch(void* ctx, void* client, const struct alps_touch_event* event);
    static void opSendPointer(void* ctx, void* client, const struct alps_pointer_event* event);
    static int opFeatureBegin(void* ctx, size_t size);
    static uint8_t* opFeatureData(void* ctx);
    static int opFeatureSend(void* ctx, uint8_t id);
    static void opFeatureBeginReply(void* ctx, size_t size);
    static int opFeatureReceive(void* ctx, uint8_t id);
    static bool opFeatureCovers(void* ctx, unsigned length);
    static bool opLidQuery(void* ctx);
    static void opSleep(void* ctx, uint32_t ms);
    static int opScheduleWake(void* ctx, uint32_t ms);
    static void opCancelWake(void* ctx);
    static void opCloseInterface(void* ctx);
    static void opSetGeometry(void* ctx, uint32_t lx, uint32_t ly, uint32_t px, uint32_t py);
    static void opLog(void* ctx, const char* fmt, va_list args);
};

#endif /* AlpsHIDEventDriver_hpp */
