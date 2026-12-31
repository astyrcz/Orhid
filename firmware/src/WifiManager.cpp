#include "WifiManager.h"
#include "Config.h"
#include "Storage.h"
#include "UsbHid.h"
#include <ESPmDNS.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_wifi.h>
#include <algorithm>
#include <cstring>
#include <vector>

namespace {
enum class JobType : uint8_t { Connect, ConnectSaved, Forget, Rename, ApPassword, TxPower, FactoryReset };
enum class ScanPhase : uint8_t { Idle, Scanning, Ready };

struct Job {
    uint32_t id;
    JobType type;
    bool save;
    int power;
    char text[64];
    char extra[64];
};

struct JobStatus {
    uint32_t id;
    int code;
};

QueueHandle_t jobs = nullptr;
QueueHandle_t results = nullptr;
SemaphoreHandle_t cacheLock = nullptr;
SemaphoreHandle_t submitLock = nullptr;
uint32_t nextJobId = 0;

struct ScannedNetwork {
    String ssid;
    int32_t rssi;
    int32_t channel;
    uint8_t bssid[6];
    wifi_auth_mode_t auth;
};

struct KnownHit {
    String ssid;
    String password;
    int32_t rssi;
    int32_t channel;
    uint8_t bssid[6];
    bool hasBssid;
};

// Arduino's WiFi.scanNetworks() treats (max_ms_per_chan * 20) as a hard timeout.
// A hidden-network scan, and any scan while the hotspot is up, takes longer than
// the 2.4s that 120ms/channel produces, so the wrapper reports failure and the
// in-progress scan is aborted. Drive the driver directly and wait for SCAN_DONE.
constexpr uint32_t kConnectTimeoutMs = 15000;
constexpr uint32_t kAuthFailMs = 4000;
constexpr uint32_t kLostStaSeekMs = 6000;
constexpr uint32_t kSeekRetryMs = 30000;
constexpr uint32_t kHotspotGraceMs = 1200;
constexpr uint32_t kOfflineFallbackMs = 22000;
constexpr size_t kMaxAutoJoins = 3;

bool scanStartRequested = false;
volatile ScanPhase scanPhase = ScanPhase::Idle;
volatile bool scanDriverDone = false;
volatile int scanDriverStatus = 0;
bool scanForUser = false;
uint32_t scanStartedAt = 0;
String scanCache = "{\"scanning\":false,\"networks\":[]}";
std::vector<ScannedNetwork> lastScan;
String statusCache = "{}";
String savedCache = "{\"networks\":[]}";

bool connecting = false;
bool automaticAttempt = false;
bool saveFailed = false;
bool restartPending = false;
bool apEnabled = false;
bool hadStation = false;
bool wantKnownSeek = false;
bool linkAnnounced = false;
String targetSsid;
String targetPassword;
String apSsid;
String apPassword;
uint32_t connectStarted = 0;
uint32_t restartAt = 0;
uint32_t stopApAt = 0;
uint32_t knownSeekNotBefore = 0;
int connectResult = 0;
std::vector<WifiCredential> knownNetworks;
std::vector<KnownHit> seekHits;
size_t seekPos = 0;
uint32_t disconnectedSince = 0;
uint32_t lastStatusAt = 0;

void copyField(char* dest, size_t size, const String& value) {
    size_t length = value.length();
    if (length >= size) length = size - 1;
    memcpy(dest, value.c_str(), length);
    dest[length] = 0;
}

String takeCache(const String& value) {
    if (!cacheLock) return value;
    xSemaphoreTake(cacheLock, portMAX_DELAY);
    String copy = value;
    xSemaphoreGive(cacheLock);
    return copy;
}

void storeCache(String& slot, const String& value) {
    if (!cacheLock) {
        slot = value;
        return;
    }
    xSemaphoreTake(cacheLock, portMAX_DELAY);
    slot = value;
    xSemaphoreGive(cacheLock);
}

bool validText(const char* value, size_t maxLength, bool allowEmpty) {
    if (!value) return false;
    size_t length = strlen(value);
    if (length > maxLength) return false;
    if (!length) return allowEmpty;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = static_cast<unsigned char>(value[i]);
        if (c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

bool applyTxPower(int tenthsDbm) {
    wifi_power_t power;
    switch (tenthsDbm) {
        case 20: power = WIFI_POWER_2dBm; break;
        case 50: power = WIFI_POWER_5dBm; break;
        case 70: power = WIFI_POWER_7dBm; break;
        case 85: power = WIFI_POWER_8_5dBm; break;
        case 110: power = WIFI_POWER_11dBm; break;
        case 130: power = WIFI_POWER_13dBm; break;
        case 150: power = WIFI_POWER_15dBm; break;
        case 170: power = WIFI_POWER_17dBm; break;
        case 185: power = WIFI_POWER_18_5dBm; break;
        case 195: power = WIFI_POWER_19_5dBm; break;
        default: return false;
    }
    WiFi.setTxPower(power);
    return true;
}

String authName(wifi_auth_mode_t auth) {
    switch (auth) {
        case WIFI_AUTH_OPEN: return "Open";
        case WIFI_AUTH_WEP: return "WEP";
        case WIFI_AUTH_WPA_PSK: return "WPA";
        case WIFI_AUTH_WPA2_PSK: return "WPA2";
        case WIFI_AUTH_WPA_WPA2_PSK: return "WPA/WPA2";
        case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2 Enterprise";
        case WIFI_AUTH_WPA3_PSK: return "WPA3";
        case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/WPA3";
        default: return "Secured";
    }
}

void onWifiEvent(arduino_event_id_t event, arduino_event_info_t info) {
    if (event != ARDUINO_EVENT_WIFI_SCAN_DONE) return;
    if (scanPhase != ScanPhase::Scanning) return;
    scanDriverStatus = static_cast<int>(info.wifi_scan_done.status);
    scanDriverDone = true;
}

void publishSaved() {
    JsonDocument doc;
    JsonArray networks = doc["networks"].to<JsonArray>();
    for (auto& network : Storage::networks()) {
        JsonObject item = networks.add<JsonObject>();
        item["ssid"] = network.ssid;
    }
    String out;
    serializeJson(doc, out);
    storeCache(savedCache, out);
}

void publishStatus() {
    JsonDocument doc;
    bool connected = WiFi.status() == WL_CONNECTED;
    char serial[13];
    snprintf(serial, sizeof(serial), "%012llX", static_cast<unsigned long long>(ESP.getEfuseMac()));
    uint32_t memoryTotal = ESP.getHeapSize();
    uint32_t memoryFree = ESP.getFreeHeap();
    String apAddress = apEnabled ? WiFi.softAPIP().toString() : "";
    doc["connected"] = connected;
    doc["ssid"] = connected ? WiFi.SSID() : "";
    doc["ip"] = connected ? WiFi.localIP().toString() : "";
    doc["ap_ip"] = apAddress;
    doc["ap_ssid"] = apSsid;
    doc["ap_enabled"] = apEnabled;
    String staAddress = connected ? WiFi.localIP().toString() : "";
    doc["ap_url"] = apEnabled ? "http://" + apAddress : "";
    doc["local_url"] = connected ? "http://" + staAddress : (apEnabled ? "http://" + apAddress : "");
    doc["sta_url"] = connected ? "http://" + staAddress : "";
    doc["software_version"] = ORHID_VERSION;
    doc["serial_number"] = serial;
    doc["memory_total"] = memoryTotal;
    doc["memory_used"] = memoryTotal > memoryFree ? memoryTotal - memoryFree : 0;
    doc["connecting"] = connecting;
    doc["connect_result"] = connectResult;
    doc["save_failed"] = saveFailed;
    doc["usb"] = UsbHid::ready();
    doc["temperature_c"] = temperatureRead();
    doc["wifi_tx_power"] = Storage::wifiTxPower();
    doc["setup_required"] = Storage::usesDerivedCredentials();
    doc["password_set"] = Storage::controlPasswordIsUserSet();
    doc["storage_encrypted"] = Storage::flashEncryptionEnabled();
    doc["control_plane"] = connected ? "lan" : "ap";
    String out;
    serializeJson(doc, out);
    storeCache(statusCache, out);
}

void refreshMdns() {
    MDNS.end();
    if (WiFi.status() != WL_CONNECTED && !apEnabled) return;
    if (MDNS.begin("orhid")) MDNS.addService("http", "tcp", 80);
}

void prepareRadio(bool keepAp) {
    WiFi.persistent(false);
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(false);
    const wifi_mode_t current = WiFi.getMode();
    wifi_mode_t want = keepAp ? WIFI_AP_STA : WIFI_STA;
    if (!keepAp && (current & WIFI_MODE_STA) && WiFi.status() == WL_CONNECTED) want = current;
    if (current != want) {
        WiFi.mode(want);
        delay(300);
    }
    esp_wifi_set_ps(WIFI_PS_NONE);
    applyTxPower(Storage::wifiTxPower());
}

void stopAccessPoint() {
    if (!apEnabled && !(WiFi.getMode() & WIFI_MODE_AP)) {
        apEnabled = false;
        stopApAt = 0;
        return;
    }
    WiFi.softAPdisconnect(true);
    apEnabled = false;
    stopApAt = 0;
    Serial.println("Hotspot off");
}

bool startAccessPoint() {
    if (WiFi.status() == WL_CONNECTED) return false;
    if (apEnabled && (WiFi.getMode() & WIFI_MODE_AP)) return true;
    IPAddress ip(AP_IP_1, AP_IP_2, AP_IP_3, AP_IP_4);
    IPAddress mask(255, 255, 255, 0);
    prepareRadio(true);
    if (apSsid.length() < 1 || apSsid.length() > 32) apSsid = ORHID_AP_SSID;
    if (apPassword.length() < 8) apPassword = Storage::accessPointPassword();
    WiFi.softAPConfig(ip, ip, mask);
    bool ok = WiFi.softAP(apSsid.c_str(), apPassword.c_str());
    if (!ok) {
        apSsid = ORHID_AP_SSID;
        ok = WiFi.softAP(apSsid.c_str(), apPassword.c_str());
    }
    applyTxPower(Storage::wifiTxPower());
    esp_wifi_set_ps(WIFI_PS_NONE);
    apEnabled = ok;
    Serial.printf("AP %s ssid=%s ip=%s ch=%d\n", ok ? "started" : "FAILED", apSsid.c_str(),
                  WiFi.softAPIP().toString().c_str(), WiFi.channel());
    return ok;
}

bool bringUpHotspot(const char* reason) {
    if (WiFi.status() == WL_CONNECTED) return false;
    if (apEnabled && (WiFi.getMode() & WIFI_MODE_AP)) return true;
    if (!startAccessPoint()) return false;
    Serial.printf("Hotspot on (%s)\n", reason);
    refreshMdns();
    publishStatus();
    return true;
}

void configureAccessPoint() {
    if (WiFi.status() == WL_CONNECTED) stopAccessPoint();
    else startAccessPoint();
    refreshMdns();
}

void stopHardwareScan() {
    esp_wifi_scan_stop();
    WiFi.scanDelete();
    scanDriverDone = false;
}

void requestKnownSeek();
void connectNextSaved();

void startStation(const String& ssid, const String& password, bool automatic, int32_t channel = 0, const uint8_t* bssid = nullptr) {
    if (scanPhase == ScanPhase::Scanning) {
        const bool user = scanForUser;
        stopHardwareScan();
        scanPhase = ScanPhase::Idle;
        scanForUser = false;
        if (user) storeCache(scanCache, "{\"scanning\":false,\"networks\":[]}");
    }
    if (!automatic) {
        seekHits.clear();
        seekPos = 0;
        wantKnownSeek = false;
    } else if (apEnabled && WiFi.softAPgetStationNum() == 0) {
        // The hotspot holds the radio on its own channel and makes the join fail.
        stopAccessPoint();
    }
    targetSsid = ssid;
    targetPassword = password;
    saveFailed = false;
    connectResult = 0;
    prepareRadio(apEnabled);
    WiFi.setAutoReconnect(false);
    Serial.printf("STA joining %s%s\n", ssid.c_str(), automatic ? " (saved)" : "");
    WiFi.begin(ssid.c_str(), password.c_str(), channel, bssid);
    connecting = true;
    automaticAttempt = automatic;
    connectStarted = millis();
    disconnectedSince = millis();
}

void connectNextSaved() {
    if (WiFi.status() == WL_CONNECTED) return;
    if (seekPos >= seekHits.size()) {
        seekHits.clear();
        bringUpHotspot("no saved network accepted");
        wantKnownSeek = !Storage::networks().empty();
        knownSeekNotBefore = millis() + kSeekRetryMs;
        return;
    }
    const KnownHit& hit = seekHits[seekPos];
    startStation(hit.ssid, hit.password, true, hit.channel, hit.hasBssid ? hit.bssid : nullptr);
}

void queueKnownHits() {
    knownNetworks = Storage::networks();
    seekHits.clear();
    seekPos = 0;
    bool hidden = false;
    for (const auto& ap : lastScan) {
        if (!ap.ssid.length()) {
            hidden = true;
            continue;
        }
        for (const auto& cred : knownNetworks) {
            if (cred.ssid != ap.ssid) continue;
            bool updated = false;
            for (auto& hit : seekHits) {
                if (hit.ssid != cred.ssid) continue;
                updated = true;
                if (ap.rssi > hit.rssi) {
                    hit.rssi = ap.rssi;
                    hit.channel = ap.channel;
                    memcpy(hit.bssid, ap.bssid, 6);
                    hit.hasBssid = true;
                }
                break;
            }
            if (updated) continue;
            KnownHit hit;
            hit.ssid = cred.ssid;
            hit.password = cred.password;
            hit.rssi = ap.rssi;
            hit.channel = ap.channel;
            memcpy(hit.bssid, ap.bssid, 6);
            hit.hasBssid = true;
            seekHits.push_back(hit);
        }
    }
    if (seekHits.empty() && hidden) {
        for (const auto& cred : knownNetworks) {
            KnownHit hit;
            hit.ssid = cred.ssid;
            hit.password = cred.password;
            hit.rssi = -127;
            hit.channel = 0;
            hit.hasBssid = false;
            seekHits.push_back(hit);
        }
    }
    std::sort(seekHits.begin(), seekHits.end(), [](const KnownHit& a, const KnownHit& b) {
        return a.rssi > b.rssi;
    });
    if (seekHits.size() > kMaxAutoJoins) seekHits.resize(kMaxAutoJoins);
    for (const auto& hit : seekHits) {
        Serial.printf("Saved network in range: %s %d dBm\n", hit.ssid.c_str(), hit.rssi);
    }
}

void requestKnownSeek() {
    knownNetworks = Storage::networks();
    seekHits.clear();
    seekPos = 0;
    if (WiFi.status() == WL_CONNECTED) {
        wantKnownSeek = false;
        return;
    }
    if (knownNetworks.empty()) {
        wantKnownSeek = false;
        bringUpHotspot("no saved networks");
        return;
    }
    wantKnownSeek = true;
    knownSeekNotBefore = millis();
}

void releaseStationForScan() {
    if (WiFi.status() == WL_CONNECTED) return;
    WiFi.setAutoReconnect(false);
    wifi_config_t blank = {};
    esp_wifi_set_config(WIFI_IF_STA, &blank);
    esp_wifi_disconnect();
    delay(300);
}

void rememberScanned(const String& ssid, int32_t rssi, int32_t channel, wifi_auth_mode_t auth, const uint8_t* bssid) {
    ScannedNetwork ap;
    ap.ssid = ssid;
    ap.rssi = rssi;
    ap.channel = channel;
    ap.auth = auth;
    memset(ap.bssid, 0, sizeof(ap.bssid));
    if (bssid) memcpy(ap.bssid, bssid, 6);
    lastScan.push_back(ap);
}

void loadScanResults() {
    const uint32_t waitStart = millis();
    while (!scanDriverDone && millis() - waitStart < 800) delay(20);

    lastScan.clear();
    const int cached = WiFi.scanComplete();
    if (cached > 0) {
        for (int i = 0; i < cached; i++) {
            rememberScanned(WiFi.SSID(i), WiFi.RSSI(i), WiFi.channel(i), WiFi.encryptionType(i), WiFi.BSSID(i));
        }
        return;
    }
    if (cached == 0 && scanDriverDone && scanDriverStatus == 0) return;

    uint16_t num = 0;
    if (esp_wifi_scan_get_ap_num(&num) != ESP_OK || num == 0) return;
    std::vector<wifi_ap_record_t> records(num);
    uint16_t count = num;
    if (esp_wifi_scan_get_ap_records(&count, records.data()) != ESP_OK) return;
    for (uint16_t i = 0; i < count; i++) {
        const wifi_ap_record_t& record = records[i];
        rememberScanned(String(reinterpret_cast<const char*>(record.ssid)), record.rssi, record.primary,
                        record.authmode, record.bssid);
    }
}

// Blocks until the driver finishes. The hotspot stays up; home_chan_dwell_time is
// what lets an AP+STA scan leave the hotspot channel and come back.
String runBlockingScan() {
    prepareRadio(apEnabled);
    releaseStationForScan();
    esp_wifi_scan_stop();
    WiFi.scanDelete();
    delay(100);

    wifi_scan_config_t config = {};
    config.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    config.show_hidden = true;
    config.scan_time.active.min = 0;
    config.scan_time.active.max = 120;
    config.scan_time.passive = 360;
    config.home_chan_dwell_time = 100;

    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (attempt > 0) {
            config.show_hidden = false;
            releaseStationForScan();
        }
        scanDriverDone = false;
        scanDriverStatus = -1;
        scanPhase = ScanPhase::Scanning;
        scanStartedAt = millis();
        Serial.printf("Wi-Fi scan attempt %d (hidden=%d, ap=%d)\n", attempt + 1,
                      config.show_hidden ? 1 : 0, apEnabled ? 1 : 0);
        err = esp_wifi_scan_start(&config, true);
        if (err != ESP_OK) {
            Serial.printf("Wi-Fi scan start failed: %s (0x%x) internal=%u\n", esp_err_to_name(err),
                          static_cast<unsigned>(err),
                          static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
            delay(400);
            continue;
        }
        loadScanResults();
        if (!lastScan.empty() || scanDriverStatus <= 0) break;
        Serial.printf("Wi-Fi scan status %d with no networks, retrying\n", scanDriverStatus);
        delay(200);
    }
    if (err != ESP_OK) return String("Scan failed (") + esp_err_to_name(err) + ")";

    WiFi.scanDelete();
    std::sort(lastScan.begin(), lastScan.end(), [](const ScannedNetwork& a, const ScannedNetwork& b) {
        return a.rssi > b.rssi;
    });
    Serial.printf("Wi-Fi scan found %u network(s), status %d, %lums\n",
                  static_cast<unsigned>(lastScan.size()), scanDriverStatus,
                  static_cast<unsigned long>(millis() - scanStartedAt));
    if (lastScan.empty() && scanDriverStatus > 0) {
        return String("Scan failed (status ") + scanDriverStatus + ")";
    }
    return "";
}

String scanResultsJson() {
    JsonDocument doc;
    JsonArray networks = doc["networks"].to<JsonArray>();
    for (const auto& ap : lastScan) {
        JsonObject item = networks.add<JsonObject>();
        item["ssid"] = ap.ssid;
        item["rssi"] = ap.rssi;
        item["channel"] = ap.channel;
        item["security"] = authName(ap.auth);
        item["secure"] = ap.auth != WIFI_AUTH_OPEN;
    }
    doc["scanning"] = false;
    String out;
    serializeJson(doc, out);
    return out;
}

void serviceScan() {
    if (scanPhase == ScanPhase::Scanning) return;

    bool user = false;
    if (cacheLock) xSemaphoreTake(cacheLock, portMAX_DELAY);
    if (scanStartRequested && scanPhase == ScanPhase::Idle) {
        scanStartRequested = false;
        user = true;
    }
    if (cacheLock) xSemaphoreGive(cacheLock);

    bool known = false;
    if (!user && wantKnownSeek && !connecting && WiFi.status() != WL_CONNECTED &&
        static_cast<int32_t>(millis() - knownSeekNotBefore) >= 0) {
        if (apEnabled && WiFi.softAPgetStationNum() > 0) {
            knownSeekNotBefore = millis() + 20000;
        } else {
            wantKnownSeek = false;
            known = true;
        }
    }
    if (!user && !known) return;

    if (user && wantKnownSeek) knownSeekNotBefore = millis() + 20000;
    scanForUser = user;
    if (connecting && WiFi.status() != WL_CONNECTED) {
        connecting = false;
        automaticAttempt = false;
    }
    if (user) storeCache(scanCache, "{\"scanning\":true}");

    const String error = runBlockingScan();
    scanPhase = ScanPhase::Ready;
    const bool forUser = scanForUser;
    scanForUser = false;

    if (forUser) {
        if (error.length() && lastScan.empty()) {
            storeCache(scanCache, String("{\"scanning\":false,\"networks\":[],\"error\":\"") + error + "\"}");
        } else {
            storeCache(scanCache, scanResultsJson());
        }
        return;
    }

    if (WiFi.status() == WL_CONNECTED) return;
    if (error.length() && lastScan.empty()) {
        bringUpHotspot("scan failed");
        wantKnownSeek = !Storage::networks().empty();
        knownSeekNotBefore = millis() + kSeekRetryMs;
        return;
    }
    queueKnownHits();
    if (seekHits.empty()) {
        Serial.println("No saved network in range");
        bringUpHotspot("no saved network in range");
        wantKnownSeek = !Storage::networks().empty();
        knownSeekNotBefore = millis() + kSeekRetryMs;
        return;
    }
    connectNextSaved();
}

void serviceLink() {
    const bool connected = WiFi.status() == WL_CONNECTED;
    if (connected) {
        disconnectedSince = 0;
        hadStation = true;
        wantKnownSeek = false;
        seekHits.clear();
        if (connecting) {
            connecting = false;
            automaticAttempt = false;
            connectResult = 1;
            knownNetworks = Storage::networks();
            publishSaved();
            Serial.printf("STA connected %s ip=%s ch=%d\n", WiFi.SSID().c_str(),
                          WiFi.localIP().toString().c_str(), WiFi.channel());
        }
        if (!linkAnnounced) {
            refreshMdns();
            linkAnnounced = true;
            publishStatus();
        }
        if (apEnabled) {
            if (WiFi.softAPgetStationNum() > 0) {
                if (!stopApAt) stopApAt = millis() + kHotspotGraceMs;
            }
            if (WiFi.softAPgetStationNum() == 0 || (stopApAt && static_cast<int32_t>(millis() - stopApAt) >= 0)) {
                stopAccessPoint();
                refreshMdns();
                publishStatus();
            }
        }
        return;
    }

    linkAnnounced = false;
    if (!disconnectedSince) disconnectedSince = millis();
    stopApAt = 0;
    const wl_status_t status = WiFi.status();
    const bool authFailed = connecting && millis() - connectStarted > kAuthFailMs && status == WL_CONNECT_FAILED;
    const bool timedOut = connecting && millis() - connectStarted > kConnectTimeoutMs;
    if (authFailed || timedOut) {
        connecting = false;
        connectResult = -1;
        disconnectedSince = millis();
        const bool automatic = automaticAttempt;
        automaticAttempt = false;
        Serial.printf("STA failed %s\n", targetSsid.c_str());
        WiFi.disconnect(false, false);
        if (automatic) {
            seekPos++;
            connectNextSaved();
        } else if (!apEnabled) {
            bringUpHotspot("join failed");
        }
        return;
    }

    if (!connecting && hadStation && scanPhase != ScanPhase::Scanning &&
        millis() - disconnectedSince >= kLostStaSeekMs) {
        hadStation = false;
        Serial.println("STA dropped, searching saved networks");
        requestKnownSeek();
        return;
    }

    if (!connecting && !apEnabled && !wantKnownSeek && scanPhase != ScanPhase::Scanning &&
        millis() - disconnectedSince >= kOfflineFallbackMs) {
        bringUpHotspot("no network in range");
        if (!Storage::networks().empty()) {
            wantKnownSeek = true;
            knownSeekNotBefore = millis() + kSeekRetryMs;
        }
    }
}

int perform(const Job& job) {
    switch (job.type) {
        case JobType::Connect: {
            if (!validText(job.text, 32, false)) return 400;
            size_t passwordLength = strlen(job.extra);
            if (passwordLength > 63 || (passwordLength > 0 && passwordLength < 8)) return 400;
            if (!validText(job.extra, 63, true)) return 400;
            if (job.save && !Storage::canStoreNetwork(job.text)) return 409;
            if (connecting && !automaticAttempt) return 409;
            const bool stored = !job.save || Storage::saveNetwork(job.text, job.extra);
            knownNetworks = Storage::networks();
            startStation(job.text, job.extra, false);
            if (!stored) {
                saveFailed = true;
                Serial.printf("Could not store %s, joining anyway\n", job.text);
            }
            Serial.printf("Saved network %s (%u stored)\n", job.text,
                          static_cast<unsigned>(knownNetworks.size()));
            return 0;
        }
        case JobType::ConnectSaved: {
            if (connecting && !automaticAttempt) return 409;
            for (auto& credential : Storage::networks()) {
                if (credential.ssid == job.text) {
                    knownNetworks = Storage::networks();
                    startStation(credential.ssid, credential.password, false);
                    return 0;
                }
            }
            return 404;
        }
        case JobType::Forget:
            if (!Storage::forgetNetwork(job.text)) return 404;
            knownNetworks = Storage::networks();
            if (WiFi.status() == WL_CONNECTED && WiFi.SSID() == job.text) {
                connecting = false;
                automaticAttempt = false;
                hadStation = false;
                WiFi.disconnect(false, true);
                disconnectedSince = millis();
                requestKnownSeek();
            }
            return 0;
        case JobType::Rename:
            if (!validText(job.text, 32, false) || !Storage::saveDeviceName(job.text)) return 400;
            apSsid = job.text;
            restartAt = millis() + 800;
            restartPending = true;
            return 0;
        case JobType::ApPassword:
            if (String(job.extra) != Storage::accessPointPassword()) return 403;
            if (!Storage::saveAccessPointPassword(job.text)) return 400;
            apPassword = Storage::accessPointPassword();
            restartAt = millis() + 800;
            restartPending = true;
            return 0;
        case JobType::TxPower:
            if (!applyTxPower(job.power) || !Storage::saveWifiTxPower(job.power)) return 400;
            return 0;
        case JobType::FactoryReset:
            if (String(job.extra) != Storage::accessPointPassword()) return 403;
            Storage::factoryReset();
            restartAt = millis() + 400;
            restartPending = true;
            return 0;
    }
    return 400;
}

void finish(const Job& job, int code) {
    if (code == 0 && (job.type == JobType::Forget || job.type == JobType::Connect || job.type == JobType::ConnectSaved)) {
        publishSaved();
    }
    JobStatus status = {job.id, code};
    xQueueSend(results, &status, 0);
}

int submit(JobType type, const String& text, const String& extra, bool save, int power) {
    if (!jobs || !results || !submitLock) return 503;
    if (xSemaphoreTake(submitLock, 0) != pdTRUE) return 429;
    Job job = {};
    job.id = ++nextJobId;
    job.type = type;
    job.save = save;
    job.power = power;
    copyField(job.text, sizeof(job.text), text);
    copyField(job.extra, sizeof(job.extra), extra);
    if (xQueueSend(jobs, &job, 0) != pdTRUE) {
        xSemaphoreGive(submitLock);
        return 429;
    }
    int code = 504;
    const uint32_t deadline = millis() + 4000;
    while (static_cast<int32_t>(deadline - millis()) > 0) {
        JobStatus status;
        if (xQueueReceive(results, &status, pdMS_TO_TICKS(50)) == pdTRUE && status.id == job.id) {
            code = status.code;
            break;
        }
    }
    xSemaphoreGive(submitLock);
    return code;
}
}

void WifiManager::begin() {
    jobs = xQueueCreate(1, sizeof(Job));
    results = xQueueCreate(4, sizeof(JobStatus));
    cacheLock = xSemaphoreCreateMutex();
    submitLock = xSemaphoreCreateMutex();
    apSsid = Storage::deviceName();
    apPassword = Storage::accessPointPassword();
    WiFi.persistent(false);
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(false);
    WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
    WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
    WiFi.onEvent(onWifiEvent);
    WiFi.mode(WIFI_STA);
    esp_wifi_set_ps(WIFI_PS_NONE);
    esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N);
    applyTxPower(Storage::wifiTxPower());
    knownNetworks = Storage::networks();
    knownSeekNotBefore = millis();
    disconnectedSince = millis();
    Serial.printf("Saved networks: %u\n", static_cast<unsigned>(knownNetworks.size()));
    if (knownNetworks.empty()) bringUpHotspot("no saved networks");
    else {
        wantKnownSeek = true;
        Serial.println("Will join a saved network if it is in range");
    }
    publishSaved();
    publishStatus();
}

void WifiManager::tick() {
    Job job;
    if (jobs && xQueueReceive(jobs, &job, 0) == pdTRUE) finish(job, perform(job));

    if (restartPending && static_cast<int32_t>(millis() - restartAt) >= 0) {
        if (Storage::accessPointPassword().length() < 8) ESP.restart();
        configureAccessPoint();
        restartPending = false;
    }

    serviceLink();
    serviceScan();

    if (!UsbHid::recentInput() && millis() - lastStatusAt > 1500) {
        publishStatus();
        lastStatusAt = millis();
    }
}

String WifiManager::statusJson() { return takeCache(statusCache); }
String WifiManager::savedJson() { return takeCache(savedCache); }

String WifiManager::scanJson(bool startNew) {
    xSemaphoreTake(cacheLock, portMAX_DELAY);
    if (scanPhase == ScanPhase::Scanning) {
        if (startNew) scanForUser = true;
        if (startNew || scanForUser) scanCache = "{\"scanning\":true}";
    } else if (startNew) {
        scanStartRequested = true;
        scanPhase = ScanPhase::Idle;
        scanCache = "{\"scanning\":true}";
    }
    String out = scanCache;
    xSemaphoreGive(cacheLock);
    return out;
}

int WifiManager::connectSta(const String& ssid, const String& password, bool save) {
    return submit(JobType::Connect, ssid, password, save, 0);
}
int WifiManager::connectSaved(const String& ssid) {
    return submit(JobType::ConnectSaved, ssid, "", false, 0);
}
int WifiManager::forget(const String& ssid) {
    return submit(JobType::Forget, ssid, "", false, 0);
}
int WifiManager::renameDevice(const String& name) {
    return submit(JobType::Rename, name, "", false, 0);
}
int WifiManager::changeApPassword(const String& currentPassword, const String& nextPassword) {
    return submit(JobType::ApPassword, nextPassword, currentPassword, false, 0);
}
int WifiManager::setTxPower(int tenthsDbm) {
    return submit(JobType::TxPower, "", "", false, tenthsDbm);
}
int WifiManager::requestFactoryReset(const String& currentPassword) {
    return submit(JobType::FactoryReset, "", currentPassword, false, 0);
}
