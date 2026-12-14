#pragma once

#include <Arduino.h>

namespace weather {
constexpr size_t forecastDays = 5;
struct Day { char date[11]; int code; int high; int low; };
struct Report {
    bool valid;
    int temperature, feels, code;
    Day days[forecastDays];
    uint32_t fetchedAt;
};
void begin();
bool configure(const String& name, float latitude, float longitude);
String location();
bool request();
Report report();
bool loading();
bool failed();
bool fromCache();
const char* description(int code);
}
