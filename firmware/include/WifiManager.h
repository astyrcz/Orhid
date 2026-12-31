#pragma once
#include <Arduino.h>

class WifiManager {
public:
    static void begin();
    static void tick();
    static String statusJson();
    static String savedJson();
    static String scanJson(bool startNew = false);
    static int connectSta(const String& ssid, const String& password, bool save);
    static int connectSaved(const String& ssid);
    static int forget(const String& ssid);
    static int renameDevice(const String& name);
    static int changeApPassword(const String& currentPassword, const String& nextPassword);
    static int setTxPower(int tenthsDbm);
    static int requestFactoryReset(const String& currentPassword);
};
