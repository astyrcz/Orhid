#include "UsbHid.h"
#include "Config.h"
#include <USB.h>
#include <esp32-hal-tinyusb.h>
#include <class/hid/hid_device.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

namespace {
bool started = false;
bool wasMounted = false;
uint8_t heldButtons = 0;
volatile uint32_t lastInputAt = 0;
volatile bool sessionActive = false;
QueueHandle_t events = nullptr;
TaskHandle_t hidTask = nullptr;
hid_keyboard_report_t keyboardReport = {};
uint8_t idleRate = 0;

enum class Kind : uint8_t { Key, Mouse, Release, Keepalive };

enum {
    ITF_HID_KBD = 0,
    ITF_HID_MOUSE = 1
};

constexpr uint16_t kHidDescLen = TUD_HID_DESC_LEN + TUD_HID_DESC_LEN;
constexpr uint8_t kHidEpSize = 8;
uint8_t kbdInstance = ITF_HID_KBD;
uint8_t mouseInstance = ITF_HID_MOUSE;
uint32_t lastKeyDownAt = 0;

struct Event {
    Kind kind;
    uint8_t modifier;
    uint8_t code;
    uint8_t down;
    uint8_t buttons;
    int16_t dx;
    int16_t dy;
    int8_t wheel;
    int8_t pan;
};

static const uint8_t kbdReportDesc[] = {TUD_HID_REPORT_DESC_KEYBOARD()};
static const uint8_t mouseReportDesc[] = {TUD_HID_REPORT_DESC_MOUSE()};

// How long a key or button change may wait for the computer to poll.
constexpr uint32_t kDeliverMs = 25;
bool keyboardDirty = false;   // the computer has not been sent keyboardReport yet
uint8_t sentButtons = 0;      // buttons in the last report the computer was sent
int32_t mouseAccDx = 0;
int32_t mouseAccDy = 0;
int32_t mouseAccWheel = 0;
int32_t mouseAccPan = 0;
int32_t stashDx = 0;
int32_t stashDy = 0;
int32_t stashWheel = 0;
int32_t stashPan = 0;
uint8_t stashButtons = 0;
volatile bool stashPending = false;
portMUX_TYPE stashMux = portMUX_INITIALIZER_UNLOCKED;

// Text waiting to be typed. Written by the web server's task, read by the HID worker.
constexpr uint32_t kTextStallMs = 2000;
struct TextJob {
    uint8_t keys[UsbHid::kTextCapacity][2];
    size_t head;
    size_t count;
    uint8_t gapMs;
    UsbHid::TextProgress progress;
};
TextJob text = {};
portMUX_TYPE textMux = portMUX_INITIALIZER_UNLOCKED;

uint16_t loadHidDescriptor(uint8_t* dst, uint8_t* itf) {
    const uint8_t kbdStr = tinyusb_add_string_descriptor("Keyboard");
    const uint8_t mouseStr = tinyusb_add_string_descriptor("Mouse");
    const uint8_t kbdEp = tinyusb_get_free_in_endpoint();
    const uint8_t mouseEp = tinyusb_get_free_in_endpoint();
    if (!kbdEp || !mouseEp) return 0;

    const uint8_t descriptor[kHidDescLen] = {
        TUD_HID_DESCRIPTOR(
            *itf,
            kbdStr,
            HID_ITF_PROTOCOL_KEYBOARD,
            sizeof(kbdReportDesc),
            static_cast<uint8_t>(0x80 | kbdEp),
            kHidEpSize,
            1),
        TUD_HID_DESCRIPTOR(
            static_cast<uint8_t>(*itf + 1),
            mouseStr,
            HID_ITF_PROTOCOL_MOUSE,
            sizeof(mouseReportDesc),
            static_cast<uint8_t>(0x80 | mouseEp),
            kHidEpSize,
            1)
    };
    *itf = static_cast<uint8_t>(*itf + 2);
    memcpy(dst, descriptor, kHidDescLen);
    return kHidDescLen;
}

void refreshInstances() {
    kbdInstance = ITF_HID_KBD;
    mouseInstance = ITF_HID_MOUSE;
    for (uint8_t i = 0; i < 2; i++) {
        const uint8_t protocol = tud_hid_n_interface_protocol(i);
        if (protocol == HID_ITF_PROTOCOL_KEYBOARD) kbdInstance = i;
        if (protocol == HID_ITF_PROTOCOL_MOUSE) mouseInstance = i;
    }
}

bool waitHidReady(uint8_t instance, uint32_t timeoutMs) {
    const uint32_t startedAt = millis();
    while (!tud_hid_n_ready(instance)) {
        if (!tud_mounted() || tud_suspended()) return false;
        if (millis() - startedAt >= timeoutMs) return false;
        // Wakes as soon as the computer has taken the last report, or after a tick.
        ulTaskNotifyTake(pdTRUE, 1);
    }
    return true;
}

int8_t clampI8(int32_t value) {
    if (value > 127) return 127;
    if (value < -127) return -127;
    return static_cast<int8_t>(value);
}

// A report that cannot be sent stays marked, and the worker retries it until it lands.
bool sendKeyboard(uint32_t timeoutMs = kDeliverMs) {
    keyboardDirty = true;
    keyboardReport.reserved = 0;
    if (!waitHidReady(kbdInstance, timeoutMs)) return false;
    if (!tud_hid_n_report(kbdInstance, 0, &keyboardReport, sizeof(keyboardReport))) return false;
    keyboardDirty = false;
    return true;
}

bool mousePending() {
    return sentButtons != heldButtons || mouseAccDx || mouseAccDy || mouseAccWheel || mouseAccPan;
}

void flushMouse() {
    if (!tud_mounted() || tud_suspended()) {
        // Do not replay old movement when the computer comes back.
        mouseAccDx = mouseAccDy = mouseAccWheel = mouseAccPan = 0;
        return;
    }
    if (!mousePending() || !tud_hid_n_ready(mouseInstance)) return;
    const int8_t x = clampI8(mouseAccDx);
    const int8_t y = clampI8(mouseAccDy);
    const int8_t wheel = clampI8(mouseAccWheel);
    const int8_t pan = clampI8(mouseAccPan);
    if (!tud_hid_n_mouse_report(mouseInstance, 0, heldButtons, x, y, wheel, pan)) return;
    sentButtons = heldButtons;
    mouseAccDx -= x;
    mouseAccDy -= y;
    mouseAccWheel -= wheel;
    mouseAccPan -= pan;
}

void deliverMouse() {
    const uint32_t startedAt = millis();
    while (mousePending()) {
        const uint32_t spent = millis() - startedAt;
        if (spent >= kDeliverMs || !waitHidReady(mouseInstance, kDeliverMs - spent)) return;
        flushMouse();
    }
}

void stashMouse(const Event& event) {
    portENTER_CRITICAL(&stashMux);
    stashDx += event.dx;
    stashDy += event.dy;
    stashWheel += event.wheel;
    stashPan += event.pan;
    stashButtons = event.buttons;
    stashPending = true;
    portEXIT_CRITICAL(&stashMux);
}

void clearStash() {
    portENTER_CRITICAL(&stashMux);
    stashDx = stashDy = stashWheel = stashPan = 0;
    stashPending = false;
    portEXIT_CRITICAL(&stashMux);
}

bool drainStash(Event& event) {
    portENTER_CRITICAL(&stashMux);
    if (!stashPending) {
        portEXIT_CRITICAL(&stashMux);
        return false;
    }
    event = {};
    event.kind = Kind::Mouse;
    event.buttons = stashButtons;
    event.dx = clampI8(stashDx);
    event.dy = clampI8(stashDy);
    event.wheel = clampI8(stashWheel);
    event.pan = clampI8(stashPan);
    stashDx -= event.dx;
    stashDy -= event.dy;
    stashWheel -= event.wheel;
    stashPan -= event.pan;
    stashPending = stashDx || stashDy || stashWheel || stashPan;
    portEXIT_CRITICAL(&stashMux);
    return true;
}

bool enqueue(const Event& event) {
    if (!events) return false;
    if (event.kind == Kind::Release) clearStash();
    if (event.kind == Kind::Mouse && stashPending) {
        // Overflow is still waiting. Join it so button changes stay in order.
        stashMouse(event);
        return true;
    }
    const TickType_t wait = (event.kind == Kind::Key || event.kind == Kind::Release) ? pdMS_TO_TICKS(20) : 0;
    if (xQueueSend(events, &event, wait) == pdTRUE) return true;
    if (event.kind == Kind::Mouse) {
        stashMouse(event);
        return true;
    }
    // A full queue already proves the session is alive. Never drop input for a keepalive.
    return event.kind == Kind::Keepalive;
}

void setKey(uint8_t code, bool down) {
    if (code >= 0xE0 && code <= 0xE7) {
        const uint8_t bit = static_cast<uint8_t>(1u << (code - 0xE0));
        if (down) keyboardReport.modifier = static_cast<uint8_t>(keyboardReport.modifier | bit);
        else keyboardReport.modifier = static_cast<uint8_t>(keyboardReport.modifier & ~bit);
        return;
    }
    if (!code) return;
    if (down) {
        for (uint8_t i = 0; i < 6; i++) {
            if (keyboardReport.keycode[i] == code) return;
        }
        for (uint8_t i = 0; i < 6; i++) {
            if (!keyboardReport.keycode[i]) {
                keyboardReport.keycode[i] = code;
                return;
            }
        }
        return;
    }
    uint8_t packed[6] = {};
    uint8_t n = 0;
    for (uint8_t i = 0; i < 6; i++) {
        const uint8_t key = keyboardReport.keycode[i];
        if (key && key != code) packed[n++] = key;
    }
    memcpy(keyboardReport.keycode, packed, 6);
}

void applyKey(const Event& event) {
    hid_keyboard_report_t before = keyboardReport;
    const bool down = event.down != 0;
    if (event.modifier) {
        const uint8_t mods[] = {0xE0, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7};
        for (uint8_t i = 0; i < 8; i++) {
            if (event.modifier & (1 << i)) setKey(mods[i], down);
        }
    }
    if (event.code) setKey(event.code, down);
    if (!down && lastKeyDownAt) {
        const uint32_t held = millis() - lastKeyDownAt;
        if (held < 40) vTaskDelay(pdMS_TO_TICKS(40 - held));
    }
    if (memcmp(&before, &keyboardReport, sizeof(keyboardReport)) != 0 || down) {
        sendKeyboard();
    }
    if (down) lastKeyDownAt = millis();
}

void applyMouse(const Event& event) {
    if (event.buttons != heldButtons) {
        // Movement made before the press or release belongs to the old button state.
        deliverMouse();
        heldButtons = event.buttons;
        mouseAccDx += event.dx;
        mouseAccDy += event.dy;
        mouseAccWheel += event.wheel;
        mouseAccPan += event.pan;
        deliverMouse();
        return;
    }
    mouseAccDx += event.dx;
    mouseAccDy += event.dy;
    mouseAccWheel += event.wheel;
    mouseAccPan += event.pan;
    Event extra;
    while (xQueuePeek(events, &extra, 0) == pdTRUE && extra.kind == Kind::Mouse && extra.buttons == heldButtons) {
        xQueueReceive(events, &extra, 0);
        mouseAccDx += extra.dx;
        mouseAccDy += extra.dy;
        mouseAccWheel += extra.wheel;
        mouseAccPan += extra.pan;
    }
    flushMouse();
}

void releaseNow() {
    memset(&keyboardReport, 0, sizeof(keyboardReport));
    heldButtons = 0;
    mouseAccDx = mouseAccDy = mouseAccWheel = mouseAccPan = 0;
    sendKeyboard();
    deliverMouse();
}

void applyEvent(const Event& event) {
    lastInputAt = millis();
    sessionActive = true;
    if (event.kind == Kind::Key) applyKey(event);
    else if (event.kind == Kind::Mouse) applyMouse(event);
    else if (event.kind == Kind::Release) releaseNow();
    else if (event.kind == Kind::Keepalive) {
        if (keyboardReport.modifier || keyboardReport.keycode[0]) sendKeyboard();
    }
}

// Types one waiting character. False when there is nothing to do or the computer is not listening.
bool typeStep() {
    static uint32_t stalledAt = 0;
    static bool stalled = false;
    portENTER_CRITICAL(&textMux);
    const bool waiting = text.progress.active && !text.progress.failed && text.count;
    const uint32_t serial = text.progress.serial;
    const uint8_t gapMs = text.gapMs;
    hid_keyboard_report_t press = {};
    if (waiting) {
        press.modifier = text.keys[text.head][0];
        press.keycode[0] = text.keys[text.head][1];
    }
    portEXIT_CRITICAL(&textMux);
    if (!waiting) {
        stalled = false;
        return false;
    }
    lastInputAt = millis();
    sessionActive = true;
    // The previous release must arrive first, or a double letter becomes one.
    const bool sent = (!keyboardDirty || sendKeyboard()) && waitHidReady(kbdInstance, kDeliverMs) &&
                      tud_hid_n_report(kbdInstance, 0, &press, sizeof(press));
    if (!sent) {
        if (!stalled) {
            stalled = true;
            stalledAt = millis();
        } else if (millis() - stalledAt >= kTextStallMs) {
            // Asleep or unplugged. Do not type the rest into whatever is open later.
            stalled = false;
            portENTER_CRITICAL(&textMux);
            if (text.progress.serial == serial) {
                text.progress.failed = true;
                text.count = 0;
            }
            portEXIT_CRITICAL(&textMux);
        }
        return false;
    }
    stalled = false;
    portENTER_CRITICAL(&textMux);
    if (text.progress.serial == serial) {
        text.head = (text.head + 1) % UsbHid::kTextCapacity;
        text.count--;
        text.progress.typed++;
    }
    portEXIT_CRITICAL(&textMux);
    if (gapMs) vTaskDelay(pdMS_TO_TICKS(gapMs));
    // Back to the keys really held, normally none.
    sendKeyboard();
    if (gapMs) vTaskDelay(pdMS_TO_TICKS(gapMs));
    return true;
}

void idleCheck() {
    const bool mounted = tud_mounted();
    if (mounted && !wasMounted) {
        refreshInstances();
        keyboardDirty = true;
        sentButtons = static_cast<uint8_t>(~heldButtons);
        Serial.printf("USB HID mounted kbd=%u mouse=%u\n", kbdInstance, mouseInstance);
    } else if (!mounted && wasMounted) {
        Serial.println("USB HID unmounted");
    }
    wasMounted = mounted;
    if (sessionActive && static_cast<uint32_t>(millis() - lastInputAt) > ORHID_HID_IDLE_MS) {
        releaseNow();
        sessionActive = false;
    }
}

void hidWorker(void*) {
    Event event;
    bool typing = false;
    for (;;) {
        if (xQueueReceive(events, &event, typing ? 0 : pdMS_TO_TICKS(1)) == pdTRUE) {
            applyEvent(event);
        }
        while (uxQueueMessagesWaiting(events) == 0 && drainStash(event)) applyEvent(event);
        idleCheck();
        typing = typeStep();
        if (keyboardDirty) sendKeyboard(0);
        flushMouse();
    }
}
}

extern "C" uint8_t const* tud_hid_descriptor_report_cb(uint8_t instance) {
    if (instance == mouseInstance) return mouseReportDesc;
    return kbdReportDesc;
}

extern "C" uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type, uint8_t* buffer, uint16_t reqlen) {
    if (report_type != HID_REPORT_TYPE_INPUT || !buffer || !reqlen) return 0;
    if (instance != mouseInstance && (report_id == 0)) {
        const uint16_t n = reqlen < sizeof(keyboardReport) ? reqlen : sizeof(keyboardReport);
        memcpy(buffer, &keyboardReport, n);
        return n;
    }
    return 0;
}

extern "C" void tud_hid_set_report_cb(uint8_t, uint8_t, hid_report_type_t, uint8_t const*, uint16_t) {}

extern "C" bool tud_hid_set_idle_cb(uint8_t, uint8_t idle_rate) {
    idleRate = idle_rate;
    return true;
}

extern "C" void tud_hid_report_complete_cb(uint8_t, uint8_t const*, uint16_t) {
    if (hidTask) xTaskNotifyGive(hidTask);
}

void UsbHid::begin() {
    events = xQueueCreate(96, sizeof(Event));
    tinyusb_enable_interface(USB_INTERFACE_HID, kHidDescLen, loadHidDescriptor);
    USB.VID(0x303A);
    USB.PID(0x82D1);
    USB.usbClass(0);
    USB.usbSubClass(0);
    USB.usbProtocol(0);
    USB.usbAttributes(0x80);
    USB.usbPower(100);
    USB.productName("Orhid");
    USB.manufacturerName("byAleksander");
    USB.begin();
    started = true;
    xTaskCreatePinnedToCore(hidWorker, "hid", 4096, nullptr, 20, &hidTask, 1);
}

bool UsbHid::ready() {
    return started && tud_mounted() && tud_hid_n_ready(kbdInstance);
}

bool UsbHid::usbLive() {
    return started && tud_mounted();
}

bool UsbHid::recentInput() {
    return sessionActive && static_cast<uint32_t>(millis() - lastInputAt) < 2500;
}

void UsbHid::tick() {}

bool UsbHid::postKey(const char* action, uint8_t modifier, uint8_t code) {
    if (!action) return false;
    const bool down = strcmp(action, "press") == 0;
    if (!down && strcmp(action, "release") != 0) return false;
    return postKey(down, modifier, code);
}

bool UsbHid::postKey(bool down, uint8_t modifier, uint8_t code) {
    Event event = {};
    event.kind = Kind::Key;
    event.modifier = modifier;
    event.code = code;
    event.down = down ? 1 : 0;
    return enqueue(event);
}

bool UsbHid::postMouse(uint8_t buttons, int16_t dx, int16_t dy, int8_t wheel, int8_t pan) {
    Event event = {};
    event.kind = Kind::Mouse;
    event.buttons = buttons;
    event.dx = dx;
    event.dy = dy;
    event.wheel = wheel;
    event.pan = pan;
    return enqueue(event);
}

bool UsbHid::postRelease() {
    Event event = {};
    event.kind = Kind::Release;
    return enqueue(event);
}

bool UsbHid::postKeepalive() {
    Event event = {};
    event.kind = Kind::Keepalive;
    return enqueue(event);
}

void UsbHid::textBegin(uint8_t id, uint8_t gapMs) {
    portENTER_CRITICAL(&textMux);
    text.head = text.count = 0;
    text.gapMs = gapMs > 50 ? 50 : gapMs;
    text.progress = {id, true, false, 0, text.progress.serial + 1};
    portEXIT_CRITICAL(&textMux);
}

void UsbHid::textAppend(uint8_t id, const uint8_t* keys, size_t count) {
    portENTER_CRITICAL(&textMux);
    if (text.progress.active && !text.progress.failed && text.progress.id == id) {
        if (count > kTextCapacity - text.count) {
            // Losing a piece in the middle would be worse than stopping.
            text.progress.failed = true;
            text.count = 0;
        } else {
            for (size_t i = 0; i < count; i++) {
                uint8_t* slot = text.keys[(text.head + text.count++) % kTextCapacity];
                slot[0] = keys[i * 2];
                slot[1] = keys[i * 2 + 1];
            }
        }
    }
    portEXIT_CRITICAL(&textMux);
}

void UsbHid::textStop() {
    portENTER_CRITICAL(&textMux);
    text.progress.serial++;
    text.count = 0;
    text.progress.active = false;
    portEXIT_CRITICAL(&textMux);
}

UsbHid::TextProgress UsbHid::textProgress() {
    portENTER_CRITICAL(&textMux);
    const TextProgress now = text.progress;
    portEXIT_CRITICAL(&textMux);
    return now;
}
