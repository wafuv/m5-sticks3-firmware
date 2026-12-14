#include "weather.h"
#include "device_layout.h"
#include "weather_ca.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFiClientSecure.h>
#include <atomic>
#include <mutex>
#include <time.h>

namespace weather {
namespace {
std::mutex state;
std::atomic_bool busy{false}, failure{false}, cached{true};
String city = "Moscow";
float latitude = 55.7558f, longitude = 37.6173f;
Report latest{};
uint32_t locationVersion = 0;
struct Cache {
    float latitude, longitude;
    Report report;
};

void fetchForecast() {
    char url[310];
    Cache cache{};
    uint32_t version;
    {
        std::lock_guard<std::mutex> lock(state);
        version = locationVersion;
        cache.latitude = latitude;
        cache.longitude = longitude;
        snprintf(url, sizeof(url), "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
                 "&current=temperature_2m,apparent_temperature,weather_code"
                 "&daily=temperature_2m_max,temperature_2m_min,weather_code&timezone=auto&forecast_days=%u",
                 latitude, longitude, static_cast<unsigned>(forecastDays));
    }
    Report& result = cache.report;
    WiFiClientSecure tls;
    tls.setCACert(weatherRootCa);
    tls.setHandshakeTimeout(7);
    HTTPClient http;
    http.setConnectTimeout(5000);
    http.setTimeout(5000);
    if (http.begin(tls, url) && http.GET() == HTTP_CODE_OK && http.getSize() <= 8192) {
        JsonDocument forecast;
        const String payload = http.getString();
        if (payload.length() <= 8192 && !deserializeJson(forecast, payload)) {
            const auto current = forecast["current"].as<JsonObjectConst>();
            const auto daily = forecast["daily"].as<JsonObjectConst>();
            if (current["temperature_2m"].is<float>() && current["weather_code"].is<int>() &&
                current["apparent_temperature"].is<float>()) {
                result.temperature = lroundf(current["temperature_2m"].as<float>());
                result.feels = lroundf(current["apparent_temperature"].as<float>());
                result.code = current["weather_code"].as<int>();
                result.fetchedAt = time(nullptr);
                for (size_t i = 0; i < forecastDays; ++i) {
                    const char* date = daily["time"][i] | "";
                    if (strlen(date) != 10 || date[4] != '-' || date[7] != '-' ||
                        !daily["weather_code"][i].is<int>() || !daily["temperature_2m_max"][i].is<float>() ||
                        !daily["temperature_2m_min"][i].is<float>()) break;
                    auto& day = result.days[i];
                    memcpy(day.date, date, sizeof(day.date));
                    day.code = daily["weather_code"][i].as<int>();
                    day.high = lroundf(daily["temperature_2m_max"][i].as<float>());
                    day.low = lroundf(daily["temperature_2m_min"][i].as<float>());
                }
                result.valid = result.days[forecastDays - 1].date[0] != '\0';
            }
        }
    }
    http.end();
    {
        std::lock_guard<std::mutex> lock(state);
        if (version == locationVersion) {
            if (result.valid) {
                latest = result;
                cached = false;
                Preferences prefs;
                if (prefs.begin("weather", false, customSettingsPartition())) {
                    prefs.putBytes("forecast-v1", &cache, sizeof(cache));
                }
            }
            failure = !result.valid;
        }
    }
}

void fetch(void*) {
    fetchForecast();
    busy = false;
    vTaskDelete(nullptr);
}
}

void begin() {
    Preferences prefs;
    if (!prefs.begin("weather", true, customSettingsPartition())) return;
    city = prefs.getString("place", "Moscow");
    latitude = prefs.getFloat("lat", 55.7558f);
    longitude = prefs.getFloat("lon", 37.6173f);
    Cache cache{};
    if (prefs.getBytesLength("forecast-v1") == sizeof(cache) &&
        prefs.getBytes("forecast-v1", &cache, sizeof(cache)) == sizeof(cache) &&
        cache.latitude == latitude && cache.longitude == longitude && cache.report.valid) {
        latest = cache.report;
    }
}

bool configure(const String& name, float lat, float lon) {
    if (name.isEmpty() || name.length() > 35 || !isfinite(lat) || !isfinite(lon) || abs(lat) > 90 || abs(lon) > 180) return false;
    std::lock_guard<std::mutex> lock(state);
    Preferences prefs;
    if (!prefs.begin("weather", false, customSettingsPartition())) return false;
    if (!prefs.putString("place", name) || !prefs.putFloat("lat", lat) || !prefs.putFloat("lon", lon)) return false;
    if (latitude != lat || longitude != lon) {
        latest = {};
        cached = true;
        ++locationVersion;
    }
    city = name;
    latitude = lat;
    longitude = lon;
    failure = false;
    return true;
}

String location() {
    std::lock_guard<std::mutex> lock(state);
    return city;
}

bool request() {
    if (busy.exchange(true)) return false;
    if (xTaskCreate(fetch, "weather", 12288, nullptr, 1, nullptr) == pdPASS) return true;
    busy = false;
    failure = true;
    return false;
}

Report report() {
    std::lock_guard<std::mutex> lock(state);
    return latest;
}
bool loading() { return busy; }
bool failed() { return failure; }
bool fromCache() { return cached; }

const char* description(int code) {
    if (code == 0) return "Clear";
    if (code <= 2) return "Partly cloudy";
    if (code == 3) return "Overcast";
    if (code <= 48) return "Fog";
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) return "Snow";
    if (code >= 95) return "Thunderstorm";
    return "Rain";
}
}
