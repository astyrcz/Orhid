#include "WebServer.h"
#include "Config.h"
#include "ReleaseRules.h"
#include "Storage.h"
#include "Updater.h"
#include "UsbHid.h"
#include "WifiManager.h"
#include "WebFiles.h"
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <Update.h>
#include <string.h>

namespace {
AsyncWebServer server(80);
AsyncWebSocket hidSocket("/ws/hid");
uint32_t controllerId = 0;
uint32_t replacedId = 0;
bool otaReboot = false;
uint32_t otaRebootAt = 0;
uint8_t tokenFailures = 0;
uint32_t tokenLockedUntil = 0;

struct PendingClient {
    uint32_t id;
    uint32_t connectedAt;
    bool authed;
    bool used;
};
PendingClient pending[4];

// A frame can arrive split across TCP packets. Dropping one can lose a key release.
struct PartialFrame {
    uint32_t clientId;
    size_t length;
    uint8_t data[ORHID_MAX_BODY];
};
PartialFrame partial = {};

void reply(AsyncWebServerRequest* request, int code, const String& body, const char* type = "application/json") {
    if (request->hasAttribute("answered")) return;
    request->setAttribute("answered", true);
    request->send(code, type, body);
}

void replyError(AsyncWebServerRequest* request, int code, const char* message) {
    JsonDocument doc;
    doc["error"] = message;
    String out;
    serializeJson(doc, out);
    reply(request, code, out);
}

bool onDevice(AsyncWebServerRequest*) {
    return true;
}

bool hostAllowed(const String&) {
    return true;
}

String normalizeToken(const String& raw) {
    String token;
    token.reserve(16);
    for (unsigned i = 0; i < raw.length() && token.length() < 16; i++) {
        char c = raw[i];
        if (c == '-' || c == ' ') continue;
        if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 32);
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F')) token += c;
        else return "";
    }
    return token.length() == 16 ? token : String();
}

bool secretsEqual(const String& given, const String& expected) {
    uint8_t diff = given.length() == expected.length() ? 0 : 1;
    size_t length = given.length() > expected.length() ? given.length() : expected.length();
    for (size_t i = 0; i < length; i++) {
        char a = i < given.length() ? given[i] : 0;
        char b = i < expected.length() ? expected[i] : 0;
        diff |= static_cast<uint8_t>(a ^ b);
    }
    return diff == 0 && expected.length() > 0;
}

bool credentialMatches(const String& raw) {
    if (tokenLockedUntil && static_cast<int32_t>(millis() - tokenLockedUntil) < 0) return false;
    String given = raw;
    given.trim();
    bool ok = false;
    if (Storage::controlPasswordIsUserSet()) {
        ok = secretsEqual(given, Storage::controlPassword());
    } else {
        String token = normalizeToken(given);
        ok = secretsEqual(token.length() ? token : given, Storage::pairingToken());
    }
    if (ok) {
        tokenFailures = 0;
        return true;
    }
    if (++tokenFailures >= 8) {
        tokenFailures = 0;
        tokenLockedUntil = millis() + 30000;
    }
    return false;
}

String presentedToken(AsyncWebServerRequest* request) {
    const AsyncWebHeader* header = request->getHeader("Authorization");
    if (!header) return "";
    String value = header->value();
    value.trim();
    if (value.startsWith("Bearer ")) return value.substring(7);
    return "";
}

bool tokenLocked() {
    return tokenLockedUntil && static_cast<int32_t>(millis() - tokenLockedUntil) < 0;
}

bool allow(AsyncWebServerRequest* request, bool tokenRequired) {
    if (request->hasAttribute("answered")) return false;
    if (!onDevice(request) || !hostAllowed(request->host())) {
        replyError(request, 403, "Open Orhid from its access point or its LAN IP");
        return false;
    }
    if (tokenRequired && !credentialMatches(presentedToken(request))) {
        replyError(request, tokenLocked() ? 429 : 401, tokenLocked() ? "Too many sign-in attempts" : "Password required");
        return false;
    }
    return true;
}

bool collectBody(AsyncWebServerRequest* request, uint8_t* data, size_t length, size_t index, size_t total, String& body) {
    if (!allow(request, true)) return false;
    if (total > ORHID_MAX_BODY || index > total || length > total - index) {
        replyError(request, 413, "Body too large");
        return false;
    }
    if (index == 0) request->setAttribute("body", "");
    String soFar = request->getAttribute("body");
    if (index != soFar.length()) {
        replyError(request, 400, "Incomplete body");
        return false;
    }
    soFar.concat(reinterpret_cast<const char*>(data), length);
    request->setAttribute("body", soFar);
    if (soFar.length() != total) return false;
    body = soFar;
    return true;
}

bool readJson(const String& body, JsonDocument& doc) {
    return !deserializeJson(doc, body);
}

const char* jobMessage(int code) {
    switch (code) {
        case 400: return "Invalid value";
        case 403: return "Current access point password is wrong";
        case 404: return "Saved network not found";
        case 409: return "Connection already in progress, or the saved network list is full";
        case 423: return "Locked";
        case 429: return "Another settings change is in progress";
        case 503: return "Wi-Fi task is not ready";
        case 504: return "Timed out waiting for the radio task";
        case 500: return "Could not save the network on the device";
        default: return "Could not apply the change";
    }
}

void finishJob(AsyncWebServerRequest* request, int code, int successCode, const char* successBody = "{\"ok\":true}") {
    if (code == 0) reply(request, successCode, successBody);
    else replyError(request, code >= 400 && code < 600 ? code : 500, jobMessage(code));
}

bool readBounded(JsonVariantConst value, int minValue, int maxValue, int& out) {
    if (value.isNull()) {
        out = 0;
        return true;
    }
    if (!value.is<int>()) return false;
    int number = value.as<int>();
    if (number < minValue || number > maxValue) return false;
    out = number;
    return true;
}

void rememberClient(uint32_t id) {
    for (auto& slot : pending) {
        if (slot.used && slot.id == id) return;
    }
    for (auto& slot : pending) {
        if (!slot.used) {
            slot = {id, millis(), false, true};
            return;
        }
    }
}

void forgetClient(uint32_t id) {
    for (auto& slot : pending) {
        if (slot.used && slot.id == id) slot.used = false;
    }
}

void markAuthed(uint32_t id) {
    for (auto& slot : pending) {
        if (slot.used && slot.id == id) slot.authed = true;
    }
}

void handleHidJson(JsonDocument& doc) {
    const char* command = doc["type"] | "";
    if (!strcmp(command, "ping") || !strcmp(command, "keepalive")) {
        UsbHid::postKeepalive();
        return;
    }
    if (!strcmp(command, "key")) {
        int modifier = 0;
        int code = 0;
        const char* action = doc["action"] | "";
        if (!readBounded(doc["modifier"], 0, 255, modifier) || !readBounded(doc["keycode"], 0, 255, code)) return;
        UsbHid::postKey(action, static_cast<uint8_t>(modifier), static_cast<uint8_t>(code));
        return;
    }
    if (!strcmp(command, "mouse")) {
        int buttons = 0;
        int dx = 0;
        int dy = 0;
        int wheel = 0;
        int pan = 0;
        if (!readBounded(doc["buttons"], 0, 255, buttons) || !readBounded(doc["dx"], -32767, 32767, dx) ||
            !readBounded(doc["dy"], -32767, 32767, dy) || !readBounded(doc["wheel"], -127, 127, wheel)) return;
        if (!doc["pan"].isNull() && !readBounded(doc["pan"], -127, 127, pan)) return;
        UsbHid::postMouse(static_cast<uint8_t>(buttons), static_cast<int16_t>(dx), static_cast<int16_t>(dy), static_cast<int8_t>(wheel), static_cast<int8_t>(pan));
        return;
    }
    if (!strcmp(command, "release")) UsbHid::postRelease();
}

void hidKeyHttp(AsyncWebServerRequest* request, uint8_t* data, size_t length, size_t index, size_t total) {
    String body;
    if (!collectBody(request, data, length, index, total, body)) return;
    JsonDocument doc;
    if (!readJson(body, doc)) {
        replyError(request, 400, "Invalid JSON body");
        return;
    }
    if (doc["type"].isNull()) doc["type"] = "key";
    handleHidJson(doc);
    reply(request, 200, "{\"ok\":true}");
}

void hidMouseHttp(AsyncWebServerRequest* request, uint8_t* data, size_t length, size_t index, size_t total) {
    String body;
    if (!collectBody(request, data, length, index, total, body)) return;
    JsonDocument doc;
    if (!readJson(body, doc)) {
        replyError(request, 400, "Invalid JSON body");
        return;
    }
    if (doc["type"].isNull()) doc["type"] = "mouse";
    handleHidJson(doc);
    reply(request, 200, "{\"ok\":true}");
}

void handleHidBinary(uint8_t* data, size_t length) {
    if (!data || !length) return;
    switch (data[0]) {
        case 1:
            if (length >= 4) UsbHid::postKey(data[1] != 0, data[2], data[3]);
            break;
        case 2:
            if (length >= 7) {
                int16_t dx = 0;
                int16_t dy = 0;
                memcpy(&dx, data + 2, 2);
                memcpy(&dy, data + 4, 2);
                UsbHid::postMouse(data[1], dx, dy, static_cast<int8_t>(data[6]), length >= 8 ? static_cast<int8_t>(data[7]) : 0);
            }
            break;
        case 3:
            UsbHid::postRelease();
            break;
        case 4:
            UsbHid::postKeepalive();
            break;
        // Typing a text: 6 starts [id, gap in ms], 5 adds [id, modifier, code, ...], 7 stops.
        case 5:
            if (length >= 4) UsbHid::textAppend(data[1], data + 2, (length - 2) / 2);
            break;
        case 6:
            if (length >= 3) UsbHid::textBegin(data[1], data[2]);
            break;
        case 7:
            UsbHid::textStop();
            break;
        default:
            break;
    }
}

void onHidSocket(AsyncWebSocket*, AsyncWebSocketClient* client, AwsEventType type, void* arg, uint8_t* data, size_t length) {
    if (!client) return;
    if (type == WS_EVT_CONNECT) {
        rememberClient(client->id());
        if (AsyncClient* tcp = client->client()) {
            tcp->setNoDelay(true);
            tcp->setAckTimeout(5000);
            tcp->setRxTimeout(0);
        }
        client->keepAlivePeriod(1);
        return;
    }
    if (type == WS_EVT_DISCONNECT) {
        forgetClient(client->id());
        if (partial.clientId == client->id()) partial.length = 0;
        if (client->id() == controllerId) {
            controllerId = 0;
            UsbHid::textStop();
            UsbHid::postRelease();
        }
        return;
    }
    if (type != WS_EVT_DATA) return;
    auto* frame = static_cast<AwsFrameInfo*>(arg);
    if (!frame || !frame->final) return;
    if (frame->len > ORHID_MAX_BODY) {
        client->close(1009, "too large");
        return;
    }
    if (frame->len != length) {
        // Strangers may not disturb the controller's half-received frame.
        if (controllerId && client->id() != controllerId && partial.length && partial.clientId == controllerId) return;
        if (frame->index == 0) {
            partial.clientId = client->id();
            partial.length = 0;
        }
        if (partial.clientId != client->id() || frame->index != partial.length ||
            length > sizeof(partial.data) - partial.length) return;
        memcpy(partial.data + partial.length, data, length);
        partial.length += length;
        if (partial.length < frame->len) return;
        data = partial.data;
        length = partial.length;
        partial.length = 0;
    }
    if (frame->opcode == WS_BINARY) {
        if (client->id() != controllerId) return;
        handleHidBinary(data, length);
        return;
    }
    if (frame->opcode != WS_TEXT) return;
    JsonDocument doc;
    if (deserializeJson(doc, data, length)) return;
    const char* command = doc["type"] | "";
    if (!strcmp(command, "auth")) {
        String secret = doc["token"] | "";
        if (!secret.length()) secret = doc["password"] | "";
        if (!credentialMatches(secret)) {
            client->close(tokenLocked() ? 1013 : 4001, "auth");
            return;
        }
        if (controllerId && controllerId != client->id()) {
            replacedId = controllerId;
        }
        // Start clean: keys sent over HTTP while the socket was down may still be held.
        UsbHid::textStop();
        UsbHid::postRelease();
        controllerId = client->id();
        markAuthed(client->id());
        client->text("{\"type\":\"auth\",\"ok\":true}");
        return;
    }
    if (client->id() != controllerId) return;
    handleHidJson(doc);
}

// Tells the controller how much of its text has been typed, so it can send more.
void reportTyping() {
    static uint32_t sentSerial = 0;
    static uint32_t sentTyped = 0;
    static bool sentFailed = false;
    static uint32_t sentAt = 0;
    const UsbHid::TextProgress now = UsbHid::textProgress();
    if (!now.active || !controllerId) return;
    // The first report of a text says 0. The page waits for it before sending any keys.
    if (now.serial == sentSerial && now.typed == sentTyped && now.failed == sentFailed) return;
    if (millis() - sentAt < 50 || !hidSocket.availableForWrite(controllerId)) return;
    char message[80];
    snprintf(message, sizeof(message), "{\"type\":\"typed\",\"id\":%u,\"count\":%u,\"failed\":%s}",
             now.id, static_cast<unsigned>(now.typed), now.failed ? "true" : "false");
    sentAt = millis();
    if (!hidSocket.text(controllerId, message)) return;
    sentSerial = now.serial;
    sentTyped = now.typed;
    sentFailed = now.failed;
}

void changeDeviceName(AsyncWebServerRequest* request, uint8_t* data, size_t length, size_t index, size_t total) {
    String body;
    if (!collectBody(request, data, length, index, total, body)) return;
    JsonDocument doc;
    if (!readJson(body, doc)) {
        replyError(request, 400, "Invalid JSON body");
        return;
    }
    finishJob(request, WifiManager::renameDevice(doc["name"] | ""), 202, "{\"ok\":true,\"reconnect\":true}");
}

void changeControlPassword(AsyncWebServerRequest* request, uint8_t* data, size_t length, size_t index, size_t total) {
    String body;
    if (!collectBody(request, data, length, index, total, body)) return;
    JsonDocument doc;
    if (!readJson(body, doc)) {
        replyError(request, 400, "Invalid JSON body");
        return;
    }
    const String current = doc["current"] | "";
    const String password = doc["password"] | "";
    if (!credentialMatches(current)) {
        replyError(request, 403, "Current password is wrong");
        return;
    }
    if (!Storage::saveControlPassword(password)) {
        replyError(request, 400, "Use 8 to 63 characters");
        return;
    }
    reply(request, 200, "{\"ok\":true}");
}

void changeGithubKey(AsyncWebServerRequest* request, uint8_t* data, size_t length, size_t index, size_t total) {
    String body;
    if (!collectBody(request, data, length, index, total, body)) return;
    JsonDocument doc;
    if (!readJson(body, doc)) {
        replyError(request, 400, "Invalid JSON body");
        return;
    }
    // An empty key removes the saved one.
    String key = doc["key"] | "";
    key.trim();
    if (key.length() && !ReleaseRules::isPlausibleKey(key.c_str())) {
        replyError(request, 400, "That does not look like a GitHub key");
        return;
    }
    if (!Storage::saveGithubKey(key)) {
        replyError(request, 500, "Could not save the key on the device");
        return;
    }
    reply(request, 200, "{\"ok\":true}");
}

void startUpdateWork(AsyncWebServerRequest* request, int (*work)()) {
    if (!allow(request, true)) return;
    const int code = work();
    if (code == 202) reply(request, 202, "{\"ok\":true}");
    else replyError(request, code, code == 409 ? "Nothing to install, or an update is already running" : "Not enough memory. Restart the device and try again.");
}

void changeAccessPointPassword(AsyncWebServerRequest* request, uint8_t* data, size_t length, size_t index, size_t total) {
    String body;
    if (!collectBody(request, data, length, index, total, body)) return;
    JsonDocument doc;
    if (!readJson(body, doc)) {
        replyError(request, 400, "Invalid JSON body");
        return;
    }
    finishJob(request, WifiManager::changeApPassword(doc["current"] | "", doc["password"] | ""), 202, "{\"ok\":true,\"reconnect\":true}");
}

void changeWifiTxPower(AsyncWebServerRequest* request, uint8_t* data, size_t length, size_t index, size_t total) {
    String body;
    if (!collectBody(request, data, length, index, total, body)) return;
    JsonDocument doc;
    if (!readJson(body, doc)) {
        replyError(request, 400, "Invalid JSON body");
        return;
    }
    finishJob(request, WifiManager::setTxPower(doc["power"] | -1), 200);
}

void connectWifi(AsyncWebServerRequest* request, uint8_t* data, size_t length, size_t index, size_t total) {
    String body;
    if (!collectBody(request, data, length, index, total, body)) return;
    JsonDocument doc;
    if (!readJson(body, doc)) {
        replyError(request, 400, "Invalid JSON body");
        return;
    }
    finishJob(request, WifiManager::connectSta(doc["ssid"] | "", doc["password"] | "", true), 202);
}

void connectSavedWifi(AsyncWebServerRequest* request, uint8_t* data, size_t length, size_t index, size_t total) {
    String body;
    if (!collectBody(request, data, length, index, total, body)) return;
    JsonDocument doc;
    if (!readJson(body, doc)) {
        replyError(request, 400, "Invalid JSON body");
        return;
    }
    finishJob(request, WifiManager::connectSaved(doc["ssid"] | ""), 202);
}

void forgetSavedWifi(AsyncWebServerRequest* request, uint8_t* data, size_t length, size_t index, size_t total) {
    String body;
    if (!collectBody(request, data, length, index, total, body)) return;
    JsonDocument doc;
    if (!readJson(body, doc)) {
        replyError(request, 400, "Invalid JSON body");
        return;
    }
    finishJob(request, WifiManager::forget(doc["ssid"] | ""), 200);
}

int otaCommand(AsyncWebServerRequest* request, const String& filename) {
    String target = request->arg("target");
    target.toLowerCase();
    String name = filename;
    name.toLowerCase();
    if (target == "fs" || target == "filesystem" || name.indexOf("littlefs") >= 0 || name.indexOf("spiffs") >= 0) {
        return U_SPIFFS;
    }
    return U_FLASH;
}

void otaFinished(AsyncWebServerRequest* request) {
    if (request->hasAttribute("answered")) return;
    if (request->hasAttribute("ota_denied")) return;
    // Only an authenticated, finalized upload sets ota_done. A request with no file
    // never reaches otaUpload, so it must not get as far as the restart.
    if (!request->hasAttribute("ota_done")) {
        if (allow(request, true)) replyError(request, 400, "No update file received");
        return;
    }
    if (Update.hasError()) {
        replyError(request, 500, "Update failed. Keep the original firmware.bin or littlefs.bin from the package.");
        return;
    }
    UsbHid::postRelease();
    otaReboot = true;
    otaRebootAt = millis() + 400;
    reply(request, 200, "{\"ok\":true,\"reboot\":true}");
}

void otaUpload(AsyncWebServerRequest* request, const String& filename, size_t index, uint8_t* data, size_t len, bool final) {
    if (index == 0) {
        if (!allow(request, true)) {
            request->setAttribute("ota_denied", true);
            return;
        }
        const int command = otaCommand(request, filename);
        if (!Update.begin(UPDATE_SIZE_UNKNOWN, command)) {
            replyError(request, 500, "Could not start the update");
            request->setAttribute("ota_denied", true);
            return;
        }
        // An upload that is cut off must not block every later update.
        request->setAttribute("ota_open", 1L);
        request->onDisconnect([request]() {
            if (request->getAttribute("ota_open", 0L)) Update.abort();
        });
        UsbHid::postRelease();
    }
    if (request->hasAttribute("ota_denied") || request->hasAttribute("answered")) return;
    if (len && Update.write(data, len) != len) {
        request->setAttribute("ota_open", 0L);
        Update.abort();
        replyError(request, 500, "Update write failed");
        request->setAttribute("ota_denied", true);
        return;
    }
    if (!final) return;
    request->setAttribute("ota_open", 0L);
    if (Update.end(true)) {
        request->setAttribute("ota_done", true);
    } else {
        replyError(request, 500, "Update could not be finalized");
        request->setAttribute("ota_denied", true);
    }
}

void factoryReset(AsyncWebServerRequest* request, uint8_t* data, size_t length, size_t index, size_t total) {
    String body;
    if (!collectBody(request, data, length, index, total, body)) return;
    JsonDocument doc;
    if (!readJson(body, doc)) {
        replyError(request, 400, "Invalid JSON body");
        return;
    }
    finishJob(request, WifiManager::requestFactoryReset(doc["current"] | ""), 200, "{\"ok\":true,\"reset\":true}");
}
}

void RemoteWebServer::begin() {
    hidSocket.onEvent(onHidSocket);
    hidSocket.handleHandshake([](AsyncWebServerRequest*) {
        return true;
    });
    server.addMiddleware([](AsyncWebServerRequest* request, ArMiddlewareNext next) {
        if (request->isSent() || request->hasAttribute("answered")) return;
        if (!allow(request, false)) return;
        next();
    });
    server.addHandler(&hidSocket);
    auto sendIndex = [](AsyncWebServerRequest* request) {
        if (!allow(request, false)) return;
        sendEmbeddedFile(request, "/");
    };
    server.on("/", HTTP_GET, sendIndex);
    // compact.html and classic.html are old addresses of the same page.
    for (const char* path : {"/index.html", "/compact.html", "/classic.html", "/icon.png", "/css/app.css",
                             "/js/app.js", "/js/mobile.js", "/js/gate.js"}) {
        server.on(path, HTTP_GET, [path](AsyncWebServerRequest* request) {
            if (!allow(request, false)) return;
            sendEmbeddedFile(request, path);
        });
    }
    server.on("/hotspot-detect.html", HTTP_GET, sendIndex);
    server.on("/library/test/success.html", HTTP_GET, sendIndex);
    server.on("/generate_204", HTTP_GET, sendIndex);
    server.on("/gen_204", HTTP_GET, sendIndex);
    server.on("/ncsi.txt", HTTP_GET, sendIndex);
    server.on("/connecttest.txt", HTTP_GET, sendIndex);
    server.on("/canonical.html", HTTP_GET, sendIndex);
    server.on("/success.txt", HTTP_GET, sendIndex);
    server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html");
    server.on("/api/wifi/status", HTTP_GET, [](AsyncWebServerRequest* request) {
        if (!allow(request, true)) return;
        reply(request, 200, WifiManager::statusJson());
    });
    server.on("/api/wifi/saved", HTTP_GET, [](AsyncWebServerRequest* request) {
        if (!allow(request, true)) return;
        reply(request, 200, WifiManager::savedJson());
    });
    server.on("/api/wifi/scan", HTTP_GET, [](AsyncWebServerRequest* request) {
        if (!allow(request, true)) return;
        reply(request, 200, WifiManager::scanJson(request->hasArg("start")));
    });
    server.on("/api/wifi/connect", HTTP_POST, [](AsyncWebServerRequest*) {}, nullptr, connectWifi);
    server.on("/api/wifi/connect-saved", HTTP_POST, [](AsyncWebServerRequest*) {}, nullptr, connectSavedWifi);
    server.on("/api/wifi/forget", HTTP_POST, [](AsyncWebServerRequest*) {}, nullptr, forgetSavedWifi);
    server.on("/api/device/name", HTTP_POST, [](AsyncWebServerRequest*) {}, nullptr, changeDeviceName);
    server.on("/api/device/ap-password", HTTP_POST, [](AsyncWebServerRequest*) {}, nullptr, changeAccessPointPassword);
    server.on("/api/device/password", HTTP_POST, [](AsyncWebServerRequest*) {}, nullptr, changeControlPassword);
    server.on("/api/device/factory-reset", HTTP_POST, [](AsyncWebServerRequest*) {}, nullptr, factoryReset);
    server.on("/api/wifi/power", HTTP_POST, [](AsyncWebServerRequest*) {}, nullptr, changeWifiTxPower);
    server.on("/api/update", HTTP_GET, [](AsyncWebServerRequest* request) {
        if (!allow(request, true)) return;
        reply(request, 200, Updater::statusJson());
    });
    server.on("/api/update/check", HTTP_POST, [](AsyncWebServerRequest* request) { startUpdateWork(request, Updater::check); });
    server.on("/api/update/install", HTTP_POST, [](AsyncWebServerRequest* request) { startUpdateWork(request, Updater::install); });
    server.on("/api/update/key", HTTP_POST, [](AsyncWebServerRequest*) {}, nullptr, changeGithubKey);
    server.on("/api/ota", HTTP_POST, otaFinished, otaUpload);
    server.on("/api/hid/key", HTTP_POST, [](AsyncWebServerRequest*) {}, nullptr, hidKeyHttp);
    server.on("/api/hid/mouse", HTTP_POST, [](AsyncWebServerRequest*) {}, nullptr, hidMouseHttp);
    server.on("/api/hid/release", HTTP_POST, [](AsyncWebServerRequest* request) {
        if (!allow(request, true)) return;
        UsbHid::postRelease();
        reply(request, 200, "{\"ok\":true}");
    });
    server.onNotFound([](AsyncWebServerRequest* request) {
        if (!allow(request, false)) return;
        if (sendEmbeddedFile(request, request->url().c_str())) return;
        if (sendEmbeddedFile(request, "/")) return;
        reply(request, 404, "Not found", "text/plain");
    });
    server.begin();
}

void RemoteWebServer::tick() {
    if (otaReboot && static_cast<int32_t>(millis() - otaRebootAt) >= 0) {
        ESP.restart();
    }
    static uint32_t lastCleanup = 0;
    if (millis() - lastCleanup > 2000) {
        lastCleanup = millis();
        hidSocket.cleanupClients(8);
    }
    reportTyping();
    if (replacedId) {
        hidSocket.close(replacedId, 4000, "replaced");
        replacedId = 0;
    }
    for (auto& slot : pending) {
        if (!slot.used || slot.authed) continue;
        if (millis() - slot.connectedAt > 3000) {
            hidSocket.close(slot.id, 4001, "auth");
            slot.used = false;
        }
    }
}
