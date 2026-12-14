#pragma once

#include <Arduino.h>

namespace wifiTransfer {
bool start();
bool stop();
void poll();
String address();
String key();
bool accessPoint();
}
