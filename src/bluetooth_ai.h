#pragma once

#include <Arduino.h>

namespace bluetoothAi {
constexpr size_t maxQuestionBytes = 240;
void start();
void poll();
void stopAdvertising();
bool connected();
const char* startupMessage();
int startupError();
bool sendQuestion(const String& text);
bool takeUpdate(String& text);
}
