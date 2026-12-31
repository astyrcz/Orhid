#pragma once
#include <Arduino.h>
class AsyncWebServerRequest;
bool sendEmbeddedFile(AsyncWebServerRequest* request, const char* path);
