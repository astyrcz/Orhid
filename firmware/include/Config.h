#pragma once

#define AP_IP_1 10
#define AP_IP_2 10
#define AP_IP_3 10
#define AP_IP_4 10
#define ORHID_VERSION "1.4.1"
// Updates come from the releases of this GitHub repository.
#define ORHID_REPO "astyrcz/Orhid"
#define ORHID_MAX_BODY 512
#define ORHID_HID_IDLE_MS 8000

#ifndef ORHID_AP_SSID
#define ORHID_AP_SSID "Orhid"
#endif

// Published with 1.1.0. Never start the access point with this password.
#define ORHID_REJECTED_AP_PASSWORD "remotehid"
