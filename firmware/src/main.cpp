#include <Arduino.h>
#include <LittleFS.h>
#include "Config.h"
#include "Storage.h"
#include "Updater.h"
#include "UsbHid.h"
#include "WifiManager.h"
#include "WebServer.h"

namespace {
String serialLine;

void printBootIdentity() {
    Serial.println();
    Serial.println("Orhid " ORHID_VERSION);
    if (Storage::controlPasswordIsUserSet()) {
        Serial.println("App password: stored on the device.");
    } else {
        Serial.print("Temporary sign-in token: ");
        Serial.println(Storage::pairingTokenFormatted());
        Serial.println("Set your own password in Settings.");
    }
    Serial.print("Access point: ");
    Serial.println(Storage::deviceName());
    if (Storage::accessPointPasswordIsUserSet()) {
        Serial.println("Access point password: stored on the device.");
    } else {
        Serial.print("Temporary access point password: ");
        Serial.println(Storage::accessPointPassword());
        Serial.println("Hotspot is for setup. Join your router from the control panel.");
    }
    Serial.printf("Control panel: LAN IP or http://%u.%u.%u.%u on the access point.\n",
                  AP_IP_1, AP_IP_2, AP_IP_3, AP_IP_4);
    Serial.print("Flash encryption: ");
    Serial.println(Storage::flashEncryptionEnabled() ? "on" : "off");
    Serial.println("Factory reset: factory-reset CONFIRM");
}

void pollFactoryReset() {
    while (Serial.available() > 0) {
        char c = static_cast<char>(Serial.read());
        if (c == '\r' || c == '\n') {
            serialLine.trim();
            if (serialLine == "factory-reset CONFIRM") {
                Serial.println("Erasing saved settings.");
                Storage::factoryReset();
                delay(50);
                ESP.restart();
            } else {
                printBootIdentity();
            }
            serialLine = "";
        } else if (serialLine.length() < 80) {
            serialLine += c;
        }
    }
}
}

void setup() {
    Serial.begin(115200);
    Storage::begin();
    if (!LittleFS.begin(false, "/littlefs", 10, "spiffs")) {
        Serial.println("LittleFS mount failed. Retrying default partition.");
        if (!LittleFS.begin(false)) Serial.println("LittleFS mount failed. Reflash the filesystem image.");
        else Serial.println("LittleFS mounted on retry.");
    } else {
        Serial.println("LittleFS mounted.");
    }
    UsbHid::begin();
    Serial.println();
    Serial.println("Orhid boot");
    Serial.println("USB HID started");
    WifiManager::begin();
    Updater::begin();
    RemoteWebServer::begin();
    printBootIdentity();
}

void loop() {
    WifiManager::tick();
    RemoteWebServer::tick();
    pollFactoryReset();
    vTaskDelay(1);
}
