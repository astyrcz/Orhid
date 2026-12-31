#pragma once
#include <Arduino.h>

// Installs firmware from the latest release of ORHID_REPO on GitHub.
class Updater {
public:
    static void begin();
    static String statusJson();
    // Both return an HTTP status: 202 when the work has started.
    static int check();
    static int install();
};
