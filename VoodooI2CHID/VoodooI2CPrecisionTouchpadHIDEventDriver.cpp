//
//  VoodooI2CPrecisionTouchpadHIDEventDriver.cpp
//  VoodooI2CHID
//
//  Created by Alexandre on 21/09/2017.
//  Copyright © 2017 Alexandre Daoud. All rights reserved.
//

#include "VoodooI2CPrecisionTouchpadHIDEventDriver.hpp"
#include <IOKit/hidsystem/IOHIDSystem.h>
#include <IOKit/hidsystem/IOHIKeyboard.h>
#include <IOKit/hidsystem/ev_keymap.h>

#define super VoodooI2CMultitouchHIDEventDriver
OSDefineMetaClassAndStructors(VoodooI2CPrecisionTouchpadHIDEventDriver, VoodooI2CMultitouchHIDEventDriver);

// Gain access to IOHIKeyboard::dispatchKeyboardEvent (protected in the base
// class) so we can reuse BrightnessKeys' already-initialised virtual keyboard
// and its keymap ({0x71 -> NX_KEYTYPE_BRIGHTNESS_UP, 0x6b -> ...DOWN}).
class VoodooI2CKeyboardAccess : public IOHIKeyboard {
public:
    using IOHIKeyboard::dispatchKeyboardEvent;
};

static VoodooI2CKeyboardAccess *getBrightnessKeyboard() {
    static VoodooI2CKeyboardAccess *cached = nullptr;
    if (cached)
        return cached;
    IOService *service = IOService::waitForService(IOService::serviceMatching("BrightnessKeys"));
    if (!service)
        return nullptr;
    IOHIKeyboard *keyboard = OSDynamicCast(IOHIKeyboard, service);
    if (!keyboard)
        return nullptr;
    cached = static_cast<VoodooI2CKeyboardAccess *>(keyboard);
    return cached;
}

void VoodooI2CPrecisionTouchpadHIDEventDriver::enterPrecisionTouchpadMode() {
    UInt8 inputMode[] = { INPUT_MODE_TOUCHPAD };
    OSData *value;

    // Linux hid-multitouch sets Latency Mode to high (power saving) when the touchpad
    // is closed, which happens at every shutdown, and the touchpad keeps it while it
    // stays powered. Windows and Linux set it back to normal (0) when they start.
    if (digitiser.latency_mode) {
        UInt8 normal[] = { 0 };
        value = OSData::withBytes(normal, sizeof(normal));
        digitiser.latency_mode->setDataValue(value);
        OSSafeReleaseNULL(value);
    }

    // Use setDataValue as it does not check for duplicate writes
    value = OSData::withBytes(inputMode, sizeof(inputMode));
    digitiser.input_mode->setDataValue(value);
    OSSafeReleaseNULL(value);

    // Some touchpads (e.g. Samsung Galaxy Book3 IMG4100) power up with surface and button
    // reporting off and stay silent in PTP mode until the host turns them on, like Windows and Linux do.
    UInt8 on[] = { 1 };
    if (digitiser.surface_switch) {
        value = OSData::withBytes(on, sizeof(on));
        digitiser.surface_switch->setDataValue(value);
        OSSafeReleaseNULL(value);
    }
    if (digitiser.button_switch) {
        value = OSData::withBytes(on, sizeof(on));
        digitiser.button_switch->setDataValue(value);
        OSSafeReleaseNULL(value);
    }
    ready = true;
}

void VoodooI2CPrecisionTouchpadHIDEventDriver::handleInterruptReport(AbsoluteTime timestamp, IOMemoryDescriptor *report, IOHIDReportType report_type, UInt32 report_id) {
    setProperty("Hi10MaxDbgReportId", (unsigned long long)report_id, 32);
    setProperty("Hi10MaxDbgReady", (unsigned long long)(ready ? 1 : 0), 32);

    if (!ready)
        return;

    if (report_id == 0x03)
        IOLog("%s::%s consumer report entry type=%u id=%u ready=1\n", getName(), name, report_type, report_id);

    // Hi10 Max (HAILUCK 258a:0020) keyboard/touchpad combo reports its top-row
    // brightness keys in a Consumer Control collection (report ID 3):
    //   bit 2 (0x04) = Consumer usage 0x6F, Display Brightness Increment
    //   bit 3 (0x08) = Consumer usage 0x70, Display Brightness Decrement
    // macOS does not turn those USB Consumer usages into NX brightness keys on
    // this non-Apple keyboard. Translate them here to native special-key events
    // so the system backlight driver (WhateverXe/AppleBacklight) handles them.
    if (report_type == kIOHIDReportTypeInput && report_id == 0x03) {
        handleConsumerReport(report, report_id);
        return;
    }

    super::handleInterruptReport(timestamp, report, report_type, report_id);
}

void VoodooI2CPrecisionTouchpadHIDEventDriver::handleConsumerReport(IOMemoryDescriptor *report, UInt32 report_id) {
    if (!report || report_id != 0x03)
        return;

    setProperty("Hi10MaxDbgSaw3", (unsigned long long)1, 32);
    IOLog("%s::%s handleConsumerReport id=%u\n", getName(), name, report_id);

    IOMemoryMap *map = report->map();
    if (!map)
        return;

    const UInt8 *bytes = reinterpret_cast<const UInt8 *>(map->getVirtualAddress());
    IOByteCount length = report->getLength();
    UInt16 bits = 0;
    if (bytes && length >= 2) {
        // The report may include the Report ID byte or start directly with
        // the Consumer bitmap depending on how IOHIDFamily hands it over.
        if (bytes[0] == 0x03) {
            bits = bytes[1] | ((length >= 3) ? (bytes[2] << 8) : 0);
        } else {
            bits = bytes[0] | ((length >= 2) ? (bytes[1] << 8) : 0);
        }
    }
    map->release();

    setProperty("Hi10MaxDbgBits", (unsigned long long)bits, 32);

    if (bits == lastConsumerBits)
        return;
    lastConsumerBits = bits;
    if (!bits)
        return;

    AbsoluteTime now;
    clock_get_uptime(&now);

    VoodooI2CKeyboardAccess *brightnessKeyboard = getBrightnessKeyboard();
    if (!brightnessKeyboard) {
        setProperty("Hi10MaxDbgNoKeyboard", (unsigned long long)1, 32);
        return;
    }

    if (bits & 0x04) {
        setProperty("Hi10MaxDbgInjectDir", (unsigned long long)2, 32);
        brightnessKeyboard->dispatchKeyboardEvent(0x71, true, now);
        clock_get_uptime(&now);
        brightnessKeyboard->dispatchKeyboardEvent(0x71, false, now);
        IOLog("%s::%s consumer brightness up dispatched\n", getName(), name);
    }
    if (bits & 0x08) {
        setProperty("Hi10MaxDbgInjectDir", (unsigned long long)3, 32);
        brightnessKeyboard->dispatchKeyboardEvent(0x6b, true, now);
        clock_get_uptime(&now);
        brightnessKeyboard->dispatchKeyboardEvent(0x6b, false, now);
        IOLog("%s::%s consumer brightness down dispatched\n", getName(), name);
    }
    // Other top-row Fn keys in the same Consumer bitmap (from the HID report
    // descriptor / live capture):
    //   bit 4  (0x0010) = 0xE2 Mute             -> F2
    //   bit 6  (0x0040) = 0xE9 Volume Increment -> F4
    //   bit 7  (0x0080) = 0xEA Volume Decrement -> F3
    //   bit 15 (0x8000) = 0xCD Play/Pause       -> F5
    if (bits & 0x0010) {
        brightnessKeyboard->keyboardSpecialEvent(NX_KEYDOWN, 0, NX_NOSPECIALKEY, NX_KEYTYPE_MUTE);
        brightnessKeyboard->keyboardSpecialEvent(NX_KEYUP, 0, NX_NOSPECIALKEY, NX_KEYTYPE_MUTE);
    }
    if (bits & 0x0040) {
        brightnessKeyboard->keyboardSpecialEvent(NX_KEYDOWN, 0, NX_NOSPECIALKEY, NX_KEYTYPE_SOUND_UP);
        brightnessKeyboard->keyboardSpecialEvent(NX_KEYUP, 0, NX_NOSPECIALKEY, NX_KEYTYPE_SOUND_UP);
    }
    if (bits & 0x0080) {
        brightnessKeyboard->keyboardSpecialEvent(NX_KEYDOWN, 0, NX_NOSPECIALKEY, NX_KEYTYPE_SOUND_DOWN);
        brightnessKeyboard->keyboardSpecialEvent(NX_KEYUP, 0, NX_NOSPECIALKEY, NX_KEYTYPE_SOUND_DOWN);
    }
    if (bits & 0x8000) {
        brightnessKeyboard->keyboardSpecialEvent(NX_KEYDOWN, 0, NX_NOSPECIALKEY, NX_KEYTYPE_PLAY);
        brightnessKeyboard->keyboardSpecialEvent(NX_KEYUP, 0, NX_NOSPECIALKEY, NX_KEYTYPE_PLAY);
    }
}

bool VoodooI2CPrecisionTouchpadHIDEventDriver::handleStart(IOService* provider) {
    if (!super::handleStart(provider))
        return false;

    if (!digitiser.input_mode)
        return false;

    IOLog("%s::%s Putting device into Precision Touchpad Mode\n", getName(), name);

    enterPrecisionTouchpadMode();

    return true;
}

IOReturn VoodooI2CPrecisionTouchpadHIDEventDriver::parseElements(UInt32) {
    return super::parseElements(kHIDUsage_Dig_TouchPad);
}

IOReturn VoodooI2CPrecisionTouchpadHIDEventDriver::setPowerState(unsigned long whichState, IOService* whatDevice) {
    if (whatDevice != this)
        return kIOReturnInvalid;
    if (!whichState) {
        if (awake)
            awake = false;
    } else {
        if (!awake) {
            IOSleep(10);
            enterPrecisionTouchpadMode();

            awake = true;
        }
    }
    return kIOPMAckImplied;
}
