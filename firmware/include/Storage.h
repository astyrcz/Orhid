#pragma once
#include <Arduino.h>
#include <vector>

struct WifiCredential {
    String ssid;
    String password;
};

class Storage {
public:
    static void begin();
    static void factoryReset();

    static const String& deviceName();
    static const String& accessPointPassword();
    static const String& pairingToken();
    static String pairingTokenFormatted();
    static bool accessPointPasswordIsUserSet();
    static const String& controlPassword();
    static bool controlPasswordIsUserSet();
    static bool saveControlPassword(const String& password);
    static bool flashEncryptionEnabled();
    // True while a password derived from the MAC address is still in use.
    static bool usesDerivedCredentials();

    static std::vector<WifiCredential> networks();
    static bool canStoreNetwork(const String& ssid);
    static bool saveNetwork(const String& ssid, const String& password);
    static bool forgetNetwork(const String& ssid);
    static bool saveDeviceName(const String& name);
    static bool saveAccessPointPassword(const String& password);
    // Lets the device read releases of a private repository. Empty when not set.
    static const String& githubKey();
    static bool saveGithubKey(const String& key);
    static int wifiTxPower();
    static bool saveWifiTxPower(int power);

private:
    static void load();
    static String macDerivedSecret();
};
