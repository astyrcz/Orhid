#include "Storage.h"
#include "Config.h"
#include <Preferences.h>
#include <bootloader_random.h>
#include <esp_random.h>
#include <esp_err.h>
#include <esp_flash_encrypt.h>
#include <esp_mac.h>
#include <nvs.h>
#include <nvs_flash.h>

namespace {
Preferences prefs;
const uint8_t MAX_NETWORKS = 5;
// The product was called RemoteHID up to 1.3.62. Its settings stay under the old label, because
// a new one would lose every saved network and password.
const char SETTINGS[] = "remotehid";
const char OLD_DEVICE_NAME[] = "RemoteHID";

String deviceNameCache;
String apPasswordCache;
String tokenCache;
String controlPasswordCache;
String githubKeyCache;
bool apUserSetCache = false;
bool controlPasswordSetCache = false;
int txPowerCache = 195;
std::vector<WifiCredential> networkCache;
bool flashEncrypted = false;

bool rejectedPassword(const String& password) {
    return password == ORHID_REJECTED_AP_PASSWORD;
}

void logNvsStats(const char* reason) {
    nvs_stats_t stats = {};
    if (nvs_get_stats(NULL, &stats) != ESP_OK) return;
    Serial.printf("NVS %s used=%u free=%u total=%u\n", reason, stats.used_entries, stats.free_entries, stats.total_entries);
}

bool putText(const char* key, const String& value) {
    const size_t wrote = prefs.putString(key, value.c_str());
    if (wrote == value.length() && (value.length() > 0 || prefs.isKey(key))) return true;
    if (value.length() == 0 && prefs.getString(key, "\x01") == value) return true;
    Serial.printf("NVS put %s failed (%u bytes)\n", key, static_cast<unsigned>(value.length()));
    logNvsStats("after put");
    return false;
}

bool putTextIfChanged(const char* key, const String& value) {
    if (prefs.isKey(key) && prefs.getString(key, String()) == value) return true;
    return putText(key, value);
}

// Runs before Wi-Fi starts, so the hardware generator needs its own entropy source.
String randomText(const char* alphabet, size_t length) {
    const size_t choices = strlen(alphabet);
    const uint32_t limit = 256 - 256 % choices;
    String out;
    out.reserve(length);
    bootloader_random_enable();
    while (out.length() < length) {
        const uint32_t value = esp_random() & 0xFF;
        if (value < limit) out += alphabet[value % choices];
    }
    bootloader_random_disable();
    return out;
}

void slotKeys(uint8_t index, char* ssidKey, char* passwordKey) {
    snprintf(ssidKey, 4, "s%u", index);
    snprintf(passwordKey, 4, "p%u", index);
}

bool writeSlot(uint8_t index, const String& ssid, const String& password) {
    char ssidKey[4];
    char passwordKey[4];
    slotKeys(index, ssidKey, passwordKey);
    if (!putText(ssidKey, ssid)) return false;
    if (!putText(passwordKey, password)) return false;
    return true;
}

void rememberCached(const String& ssid, const String& password) {
    for (auto& network : networkCache) {
        if (network.ssid == ssid) {
            network.password = password;
            return;
        }
    }
    if (networkCache.size() < MAX_NETWORKS) networkCache.push_back({ssid, password});
}

bool persistCaches() {
    bool ok = true;
    if (!deviceNameCache.length()) deviceNameCache = ORHID_AP_SSID;
    ok &= putText("device", deviceNameCache);
    ok &= putText("ap_pass", apPasswordCache);
    ok &= putText("token", tokenCache);
    ok &= prefs.putBool("ap_user", apUserSetCache) > 0;
    ok &= prefs.putBool("web_user", controlPasswordSetCache) > 0;
    ok &= prefs.putBool("pwr_v13", true) > 0;
    ok &= prefs.putInt("wifi_power", txPowerCache) > 0;
    if (controlPasswordCache.length()) ok &= putText("web_pass", controlPasswordCache);
    if (githubKeyCache.length()) ok &= putText("gh_key", githubKeyCache);
    for (uint8_t i = 0; i < MAX_NETWORKS; i++) {
        char ssidKey[4];
        char passwordKey[4];
        slotKeys(i, ssidKey, passwordKey);
        if (i < networkCache.size()) {
            ok &= writeSlot(i, networkCache[i].ssid, networkCache[i].password);
        } else {
            prefs.remove(ssidKey);
            prefs.remove(passwordKey);
        }
    }
    return ok;
}

bool compactStorage() {
    Serial.println("Compacting saved settings");
    logNvsStats("before compact");
    if (!prefs.clear()) return false;
    const bool ok = persistCaches();
    logNvsStats("after compact");
    return ok;
}
}

// Releases before 1.3.57 used this as the first hotspot password and sign-in token.
// Anyone in radio range can work it out, so it is only used to recognise old setups.
String Storage::macDerivedSecret() {
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char secret[11];
    snprintf(secret, sizeof(secret), "RH%02X%02X%02X%02X", mac[2], mac[3], mac[4], mac[5]);
    return String(secret);
}

void Storage::load() {
    deviceNameCache = prefs.getString("device", ORHID_AP_SSID);
    if (deviceNameCache == OLD_DEVICE_NAME) deviceNameCache = ORHID_AP_SSID;
    apPasswordCache = prefs.getString("ap_pass", "");
    tokenCache = prefs.getString("token", "");
    controlPasswordCache = prefs.getString("web_pass", "");
    githubKeyCache = prefs.getString("gh_key", "");
    controlPasswordSetCache = prefs.getBool("web_user", false) && controlPasswordCache.length() >= 8;
    txPowerCache = prefs.getInt("wifi_power", 195);
    if (!prefs.getBool("pwr_v13", false) && txPowerCache == 110) txPowerCache = 195;
    const bool hadUserFlag = prefs.isKey("ap_user");
    apUserSetCache = prefs.getBool("ap_user", false);

    // Existing values are kept: replacing them during an update would lock the owner out.
    if (tokenCache.length() < 8) tokenCache = randomText("0123456789ABCDEF", 16);
    if (apPasswordCache.length() < 8 || rejectedPassword(apPasswordCache)) {
        apPasswordCache = randomText("ABCDEFGHJKLMNPQRSTUVWXYZ23456789", 12);
        apUserSetCache = false;
    } else if (!hadUserFlag) {
        apUserSetCache = apPasswordCache != macDerivedSecret();
    }
    putTextIfChanged("device", deviceNameCache);
    putTextIfChanged("token", tokenCache);
    putTextIfChanged("ap_pass", apPasswordCache);
    if (!prefs.isKey("ap_user") || prefs.getBool("ap_user", false) != apUserSetCache) prefs.putBool("ap_user", apUserSetCache);
    if (!prefs.isKey("pwr_v13")) prefs.putBool("pwr_v13", true);

    networkCache.clear();
    for (uint8_t i = 0; i < MAX_NETWORKS; i++) {
        String ssid = prefs.getString(("s" + String(i)).c_str(), "");
        if (!ssid.length()) continue;
        networkCache.push_back({ssid, prefs.getString(("p" + String(i)).c_str(), "")});
    }
}

void eraseSettingsStore() {
    Serial.println("Erasing unusable settings storage");
    prefs.end();
    esp_err_t err = nvs_flash_deinit();
    if (err != ESP_OK) {
        Serial.printf("NVS deinit %s\n", esp_err_to_name(err));
        return;
    }
    err = nvs_flash_erase();
    if (err != ESP_OK) Serial.printf("NVS erase %s\n", esp_err_to_name(err));
    err = nvs_flash_init();
    if (err != ESP_OK) Serial.printf("NVS init %s\n", esp_err_to_name(err));
}

void Storage::begin() {
    logNvsStats("boot");
    nvs_stats_t stats = {};
    const bool statsOk = nvs_get_stats(NULL, &stats) == ESP_OK;
    // free_entries counts never-written slots only. Erased copies of the same
    // key are not reusable, so a nearly full store cannot save a network.
    if (!statsOk || stats.free_entries < 16 || !prefs.begin(SETTINGS, false)) {
        eraseSettingsStore();
        prefs.begin(SETTINGS, false);
    }
    flashEncrypted = esp_flash_encryption_enabled();
    load();
    logNvsStats("ready");
}

void Storage::factoryReset() {
    prefs.clear();
    deviceNameCache = ORHID_AP_SSID;
    apPasswordCache = "";
    tokenCache = "";
    controlPasswordCache = "";
    githubKeyCache = "";
    apUserSetCache = false;
    controlPasswordSetCache = false;
    txPowerCache = 195;
    networkCache.clear();
}

const String& Storage::deviceName() { return deviceNameCache; }
const String& Storage::accessPointPassword() { return apPasswordCache; }
const String& Storage::pairingToken() { return tokenCache; }

String Storage::pairingTokenFormatted() {
    if (tokenCache.length() != 16) return tokenCache;
    String formatted;
    formatted.reserve(19);
    for (size_t i = 0; i < tokenCache.length(); i++) {
        if (i > 0 && i % 4 == 0) formatted += '-';
        formatted += tokenCache[i];
    }
    return formatted;
}

bool Storage::accessPointPasswordIsUserSet() { return apUserSetCache; }
const String& Storage::controlPassword() { return controlPasswordCache; }
bool Storage::controlPasswordIsUserSet() { return controlPasswordSetCache; }

bool Storage::saveControlPassword(const String& password) {
    if (password.length() < 8 || password.length() > 63 || rejectedPassword(password)) return false;
    for (unsigned i = 0; i < password.length(); i++) {
        unsigned char c = static_cast<unsigned char>(password[i]);
        if (c < 0x20 || c == 0x7f) return false;
    }
    if (password != controlPasswordCache && !prefs.putString("web_pass", password)) return false;
    prefs.putBool("web_user", true);
    controlPasswordCache = password;
    controlPasswordSetCache = true;
    return true;
}
bool Storage::usesDerivedCredentials() {
    const String derived = macDerivedSecret();
    return apPasswordCache == derived ||
           (controlPasswordSetCache ? controlPasswordCache : tokenCache) == derived;
}
bool Storage::flashEncryptionEnabled() { return flashEncrypted; }
std::vector<WifiCredential> Storage::networks() { return networkCache; }

bool Storage::canStoreNetwork(const String& ssid) {
    for (auto& network : networkCache) {
        if (network.ssid == ssid) return true;
    }
    return networkCache.size() < MAX_NETWORKS;
}

bool Storage::saveNetwork(const String& ssid, const String& password) {
    if (!ssid.length() || ssid.length() > 32) return false;
    int slot = -1;
    for (uint8_t i = 0; i < MAX_NETWORKS; i++) {
        char ssidKey[4];
        char passwordKey[4];
        slotKeys(i, ssidKey, passwordKey);
        const String existing = prefs.getString(ssidKey, "");
        if (existing == ssid) {
            slot = i;
            break;
        }
        if (!existing.length() && slot < 0) slot = i;
    }
    if (slot < 0) return false;
    rememberCached(ssid, password);
    if (writeSlot(static_cast<uint8_t>(slot), ssid, password)) {
        Serial.printf("Stored network %s\n", ssid.c_str());
        return true;
    }
    if (!compactStorage()) return false;
    for (uint8_t i = 0; i < networkCache.size() && i < MAX_NETWORKS; i++) {
        if (networkCache[i].ssid == ssid) return true;
    }
    return false;
}

bool Storage::forgetNetwork(const String& ssid) {
    for (uint8_t i = 0; i < MAX_NETWORKS; i++) {
        String key = "s" + String(i);
        if (prefs.getString(key.c_str(), "") == ssid) {
            prefs.remove(key.c_str());
            prefs.remove(("p" + String(i)).c_str());
            load();
            return true;
        }
    }
    return false;
}

bool Storage::saveDeviceName(const String& name) {
    if (!name.length() || name.length() > 32) return false;
    if (name == deviceNameCache) return true;
    if (!prefs.putString("device", name)) return false;
    deviceNameCache = name;
    return true;
}

bool Storage::saveAccessPointPassword(const String& password) {
    if (password.length() < 8 || password.length() > 63 || rejectedPassword(password)) return false;
    if (password != apPasswordCache && !prefs.putString("ap_pass", password)) return false;
    prefs.putBool("ap_user", true);
    apPasswordCache = password;
    apUserSetCache = true;
    return true;
}

const String& Storage::githubKey() { return githubKeyCache; }

bool Storage::saveGithubKey(const String& key) {
    if (!key.length()) {
        if (prefs.isKey("gh_key") && !prefs.remove("gh_key")) return false;
    } else if (key != githubKeyCache && !putText("gh_key", key)) {
        return false;
    }
    githubKeyCache = key;
    return true;
}

int Storage::wifiTxPower() { return txPowerCache; }

bool Storage::saveWifiTxPower(int power) {
    if (power == txPowerCache) return true;
    if (!prefs.putInt("wifi_power", power)) return false;
    txPowerCache = power;
    return true;
}
