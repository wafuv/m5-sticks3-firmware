#pragma once

#include <Arduino.h>

namespace wifiTransfer {
using WifiJoinFn = bool (*)(const String& ssid, const String& password);
using WifiInfoFn = String (*)();
bool start();
bool stop();
void poll();
String address();
String key();
bool accessPoint();
void setWifiHandlers(WifiJoinFn join, WifiInfoFn info);
}
