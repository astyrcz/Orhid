"""Embed data/ in the firmware as gzip arrays (src/WebFiles.cpp).

PlatformIO runs this before every build (extra_scripts in platformio.ini).
It also runs by hand: python3 tools/embed_web.py
"""
import gzip
import os
import re

FILES = [
    ("index.html", "text/html", ["/", "/index.html", "/hotspot-detect.html", "/compact.html", "/classic.html"]),
    ("icon.png", "image/png", ["/icon.png"]),
    ("css/app.css", "text/css", ["/css/app.css"]),
    ("js/app.js", "text/javascript", ["/js/app.js"]),
    ("js/mobile.js", "text/javascript", ["/js/mobile.js"]),
    ("js/gate.js", "text/javascript", ["/js/gate.js"]),
]

HEADER = """// Generated from data/ by tools/embed_web.py. Do not edit.
#include "WebFiles.h"
#include <ESPAsyncWebServer.h>
#include <string.h>

"""

FOOTER = """
bool sendEmbeddedFile(AsyncWebServerRequest* request, const char* path) {
    if (!request || !path) return false;
    for (const auto& file : kFiles) {
        if (strcmp(file.path, path) == 0) {
            AsyncWebServerResponse* response = request->beginResponse(200, file.type, file.data, file.len);
            response->addHeader("Content-Encoding", "gzip");
            response->addHeader("Cache-Control", "no-cache");
            request->send(response);
            return true;
        }
    }
    return false;
}
"""


def generate(root):
    out = [HEADER]
    table = []
    for name, mime, paths in FILES:
        with open(os.path.join(root, "data", name), "rb") as handle:
            packed = gzip.compress(handle.read(), 9, mtime=0)
        symbol = "kWeb_" + re.sub(r"\W", "_", name)
        out.append("static const uint8_t %s[] = {\n" % symbol)
        for start in range(0, len(packed), 16):
            out.append("  " + ", ".join("0x%02x" % b for b in packed[start:start + 16]) + ",\n")
        out.append("};\n\n")
        for path in paths:
            table.append('    {"%s", "%s", %s, sizeof(%s)},\n' % (path, mime, symbol, symbol))
    out.append("struct EmbeddedFile { const char* path; const char* type; const uint8_t* data; size_t len; };\n")
    out.append("static const EmbeddedFile kFiles[] = {\n" + "".join(table) + "};\n")
    out.append(FOOTER)
    text = "".join(out)
    target = os.path.join(root, "src", "WebFiles.cpp")
    current = None
    if os.path.exists(target):
        with open(target, encoding="utf-8") as handle:
            current = handle.read()
    if current != text:
        with open(target, "w", encoding="utf-8") as handle:
            handle.write(text)
    print("embed_web: %s" % ("up to date" if current == text else "updated src/WebFiles.cpp"))


try:
    Import("env")  # noqa: F821 - provided by PlatformIO
    generate(env["PROJECT_DIR"])  # noqa: F821
except NameError:
    generate(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
