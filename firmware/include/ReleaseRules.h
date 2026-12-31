#pragma once
#include <stdio.h>
#include <string.h>
#include <strings.h>

// Rules for GitHub releases, kept free of Arduino code so they can be tested on a computer.
namespace ReleaseRules {

// Accepts "1.3.60" and "v1.3.60", nothing else.
inline bool parseVersion(const char* text, unsigned (&out)[3]) {
    if (!text) return false;
    if (*text == 'v') text++;
    if (strspn(text, "0123456789.") != strlen(text)) return false;
    int used = 0;
    return sscanf(text, "%5u.%5u.%5u%n", &out[0], &out[1], &out[2], &used) == 3 && !text[used];
}

inline bool isNewer(const char* candidate, const char* current) {
    unsigned a[3];
    unsigned b[3];
    if (!parseVersion(candidate, a) || !parseVersion(current, b)) return false;
    for (int i = 0; i < 3; i++) {
        if (a[i] != b[i]) return a[i] > b[i];
    }
    return false;
}

// GitHub answers a download with a redirect to its file storage. Go nowhere else.
inline bool isDownloadHost(const char* url) {
    static const char scheme[] = "https://";
    static const char domain[] = ".githubusercontent.com";
    if (!url || strncmp(url, scheme, sizeof(scheme) - 1)) return false;
    const char* host = url + sizeof(scheme) - 1;
    const size_t length = strcspn(host, "/?#");
    const size_t tail = sizeof(domain) - 1;
    return host[length] == '/' && length > tail && !memchr(host, '@', length) && !memchr(host, ':', length) &&
           !strncmp(host + length - tail, domain, tail);
}

// GitHub ignores case in repository names but answers with the name as it was created.
inline bool isAssetOf(const char* url, const char* releasesRoot) {
    const size_t length = strlen(releasesRoot);
    return !strncasecmp(url, releasesRoot, length) && !strncmp(url + length, "assets/", 7);
}

// Fine-grained and classic GitHub keys use only these characters.
inline bool isPlausibleKey(const char* key) {
    const size_t length = strlen(key);
    return length >= 20 && length <= 255 &&
           strspn(key, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") == length;
}
}
