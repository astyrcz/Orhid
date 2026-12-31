#include "Updater.h"
#include "Config.h"
#include "GithubRoots.h"
#include "ReleaseRules.h"
#include "Storage.h"
#include "UsbHid.h"
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <StreamString.h>
#include <Update.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <memory>

namespace {
const char API_ROOT[] = "https://api.github.com/repos/" ORHID_REPO "/releases/";
const char ASSET_NAME[] = "orhid-" ORHID_BOARD ".bin";
const size_t MAX_RELEASE_JSON = 32768;
const uint32_t STALL_MS = 20000;

SemaphoreHandle_t lock = nullptr;
// Guarded by lock.
const char* state = "idle";  // idle, checking, current, available, installing, restarting, error
String message;
String latest;
String assetUrl;
int progress = 0;
bool busy = false;

struct Job {
    bool install;
    String key;
    String url;
};

class Guard {
public:
    Guard() { xSemaphoreTake(lock, portMAX_DELAY); }
    ~Guard() { xSemaphoreGive(lock); }
};

// Reads a reply of unknown length without letting it fill the heap.
class CappedText : public StreamString {
public:
    size_t write(const uint8_t* data, size_t size) override {
        if (length() + size > MAX_RELEASE_JSON) return 0;
        return StreamString::write(data, size);
    }
    size_t write(uint8_t data) override { return write(&data, 1); }
};

void finish(const char* next, const String& text = String()) {
    Guard guard;
    state = next;
    message = text;
    busy = false;
}

String explain(int code, bool hasKey) {
    if (code < 0) return "Could not reach GitHub securely. Check that the device's Wi-Fi has internet.";
    if (code == 401) return "GitHub rejected the key. It may have expired. Save a new one.";
    if (code == 403 || code == 429) return "GitHub refused the request. The key may lack access, or there were too many checks. Try again later.";
    if (code == 404) {
        return hasKey ? "No release found. Publish one, and check that the key can read " ORHID_REPO "."
                      : "No release found. A private repository needs a GitHub key.";
    }
    return "GitHub answered with error " + String(code) + ".";
}

void prepare(HTTPClient& http, WiFiClientSecure& client) {
    client.setCACert(GITHUB_ROOTS);
    client.setHandshakeTimeout(20);
    http.setConnectTimeout(10000);
    http.setTimeout(15000);
    http.setReuse(false);
}

int apiGet(HTTPClient& http, WiFiClientSecure& client, const String& url, const char* accept, const String& key) {
    prepare(http, client);
    if (!http.begin(client, url)) return -1;
    http.addHeader("Accept", accept);
    http.addHeader("X-GitHub-Api-Version", "2022-11-28");
    if (key.length()) http.addHeader("Authorization", "Bearer " + key);
    return http.GET();
}

void runCheck(const Job& job) {
    CappedText body;
    {
        WiFiClientSecure client;
        HTTPClient http;
        const int code = apiGet(http, client, String(API_ROOT) + "latest", "application/vnd.github+json", job.key);
        if (code != HTTP_CODE_OK) return finish("error", explain(code, job.key.length()));
        if (http.writeToStream(&body) < 0) return finish("error", "The reply from GitHub was cut short. Try again.");
    }
    JsonDocument filter;
    filter["tag_name"] = true;
    filter["assets"][0]["name"] = true;
    filter["assets"][0]["url"] = true;
    filter["assets"][0]["state"] = true;
    JsonDocument doc;
    if (deserializeJson(doc, body.c_str(), DeserializationOption::Filter(filter))) {
        return finish("error", "Could not read the reply from GitHub.");
    }
    const char* tag = doc["tag_name"] | "";
    unsigned parts[3];
    if (!ReleaseRules::parseVersion(tag, parts)) return finish("error", "The latest release has no version tag like v1.2.3.");
    const String version = tag[0] == 'v' ? tag + 1 : tag;
    if (!ReleaseRules::isNewer(tag, ORHID_VERSION)) {
        { Guard guard; latest = version; assetUrl = ""; }
        return finish("current");
    }
    String url;
    for (JsonObjectConst asset : doc["assets"].as<JsonArrayConst>()) {
        if (!strcmp(asset["name"] | "", ASSET_NAME) && !strcmp(asset["state"] | "", "uploaded")) url = asset["url"] | "";
    }
    if (!url.length()) return finish("error", "Release " + version + " has no " + ASSET_NAME + ".");
    // The key is sent to this address, so it must be this repository's.
    if (!ReleaseRules::isAssetOf(url.c_str(), API_ROOT)) return finish("error", "Release " + version + " has an unexpected address.");
    { Guard guard; latest = version; assetUrl = url; }
    finish("available");
}

String download(HTTPClient& http) {
    const int size = http.getSize();
    if (size <= 0) return "GitHub did not give the size of the update.";
    std::unique_ptr<uint8_t[]> buffer(new (std::nothrow) uint8_t[4096]);
    if (!buffer) return "Not enough memory. Restart the device and try again.";
    if (!Update.begin(size, U_FLASH)) {
        return Update.isRunning() ? "Another update is in progress." : "The update does not fit on this device.";
    }
    WiFiClient* stream = http.getStreamPtr();
    int done = 0;
    uint32_t lastData = millis();
    while (done < size) {
        const int ready = stream->available();
        if (ready <= 0) {
            if (millis() - lastData > STALL_MS || (ready < 0 || !stream->connected())) {
                Update.abort();
                return "The download was interrupted. Nothing was changed.";
            }
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        const int want = min(min(ready, 4096), size - done);
        const int got = stream->read(buffer.get(), want);
        if (got <= 0) continue;
        lastData = millis();
        if (Update.write(buffer.get(), got) != static_cast<size_t>(got)) {
            Update.abort();
            return "Could not write the update. Nothing was changed.";
        }
        done += got;
        Guard guard;
        progress = static_cast<int>(done * 100LL / size);
    }
    // Checks the image's own hash before making it the one to start.
    if (!Update.end()) {
        Update.abort();
        return "The downloaded file is damaged. Nothing was changed.";
    }
    return "";
}

void runInstall(const Job& job) {
    String location;
    {
        WiFiClientSecure client;
        HTTPClient http;
        const int code = apiGet(http, client, job.url, "application/octet-stream", job.key);
        if (code == HTTP_CODE_FOUND || code == HTTP_CODE_TEMPORARY_REDIRECT) location = http.getLocation();
        else return finish("error", explain(code, job.key.length()));
    }
    if (!ReleaseRules::isDownloadHost(location.c_str())) return finish("error", "GitHub sent an unexpected download address.");
    String problem;
    {
        // The address is signed. The key must not be sent here.
        WiFiClientSecure client;
        HTTPClient http;
        prepare(http, client);
        const int code = http.begin(client, location) ? http.GET() : -1;
        problem = code == HTTP_CODE_OK ? download(http) : explain(code, job.key.length());
    }
    if (problem.length()) return finish("error", problem);
    // Stays busy: nothing else may start before the restart.
    { Guard guard; state = "restarting"; }
    UsbHid::postRelease();
    vTaskDelay(pdMS_TO_TICKS(2500));
    ESP.restart();
}

void worker(void* argument) {
    {
        std::unique_ptr<Job> job(static_cast<Job*>(argument));
        if (WiFi.status() != WL_CONNECTED) finish("error", "Join a Wi-Fi network with internet first.");
        else if (job->install) runInstall(*job);
        else runCheck(*job);
    }
    vTaskDelete(nullptr);
}

int start(bool install) {
    // Called from the web server's task, the only one that changes the key.
    std::unique_ptr<Job> job(new Job{install, Storage::githubKey(), String()});
    Guard guard;
    if (busy) return 409;
    if (install) {
        if (!assetUrl.length()) return 409;
        job->url = assetUrl;
    }
    // TLS needs a deep stack. Core 0 keeps it away from the HID task.
    if (xTaskCreatePinnedToCore(worker, "update", 12288, job.get(), 1, nullptr, 0) != pdPASS) return 503;
    job.release();
    busy = true;
    state = install ? "installing" : "checking";
    message = "";
    progress = 0;
    return 202;
}
}

void Updater::begin() { lock = xSemaphoreCreateMutex(); }
int Updater::check() { return start(false); }
int Updater::install() { return start(true); }

String Updater::statusJson() {
    JsonDocument doc;
    {
        Guard guard;
        doc["state"] = state;
        doc["message"] = message;
        doc["latest"] = latest;
        doc["progress"] = progress;
    }
    doc["version"] = ORHID_VERSION;
    doc["repo"] = ORHID_REPO;
    doc["key_saved"] = Storage::githubKey().length() > 0;
    String out;
    serializeJson(doc, out);
    return out;
}
