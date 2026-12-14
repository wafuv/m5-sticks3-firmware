#include <Arduino.h>
#include <M5Unified.h>
#include <Preferences.h>
#include <WiFi.h>
#include <atomic>
#include <cerrno>
#include <esp32-hal-uart.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_sntp.h>
#include <esp_system.h>
#include <esp_wifi.h>
#include <memory>
#include <sys/time.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include "weather_ca.h"

#include "bluetooth_ai.h"
#include "device_layout.h"
#include "infrared.h"
#include "weather.h"
#include "wifi_transfer.h"

namespace {

constexpr int screenWidth = 135;
constexpr int screenHeight = 240;
constexpr int center = screenWidth / 2;
constexpr uint32_t background = 0x141321;
constexpr uint32_t hourColor = 0xF5F0FF;
constexpr uint32_t minuteColor = 0xCCBAFF;
constexpr uint32_t dateColor = 0xE2DBEE;
constexpr uint32_t batteryPollMs = 5000;
constexpr uint32_t wifiIdleMs = 25000;
constexpr uint32_t weatherConnectionMs = 20000;

enum class View { Menu, Clock, Timer, Alarm, SetTime, Display, Power, Weather, Ir, IrCapture, IrFiles, IrManage,
                  IrRename, IrDelete, IrButtons, IrFavorites, IrWifi, IrBle, Motion, Mic, Speaker, Wifi, WifiName,
                  WifiPassword, WifiSaved, Settings, Ai, AiAsk, AiSetup, AIChat, Calculator, GameSelect,
                  GeometryDash, FlappyBird, Snake, UiFlow };
struct MenuItem { View view; const char* title; };
constexpr MenuItem menu[] = {
    {View::Clock, "Clock"}, {View::Weather, "Weather"}, {View::Ir, "IR remote"}, {View::IrFiles, "Files"},
    {View::Timer, "Timer"}, {View::Alarm, "Alarm"},
    {View::Wifi, "Wi-Fi"}, {View::Settings, "Settings"},
    {View::Motion, "Motion"}, {View::Mic, "Microphone"}, {View::Speaker, "Speaker"},
    {View::Ai, "Bluetooth AI"}, {View::Calculator, "Calculator"}, {View::AIChat, "AI"}, {View::GameSelect, "Games"},
    {View::IrWifi, "Wi-Fi remote"},
    {View::UiFlow, "Bruce"},
};
constexpr MenuItem settingsMenu[] = {
    {View::Wifi, "Wi-Fi"}, {View::Display, "Display"}, {View::Power, "Power saver"}, {View::SetTime, "Set time"},
};
size_t settingsIndex = 0;
View wifiBack = View::Menu, filesBack = View::Ir, irWifiBack = View::Ir;
constexpr size_t menuSize = sizeof(menu) / sizeof(*menu);
constexpr int timerChoices[] = {1, 3, 5, 10, 15, 25};

M5Canvas screen(&M5.Display);
View view = View::Menu;
struct MarqueeLine { uint32_t key = 0, started = 0; };
MarqueeLine marqueeLines[12];
size_t marqueeCount = 0;
uint32_t marqueeFrameTime = 0;
const esp_partition_t* uiFlowPartition = nullptr;
int32_t utcOffset = 0;
bool clockSet = false;
time_t lastMinute = -1;
int batteryLevel = -1;
bool batteryCharging = false;
bool wifiConnected = false;
bool wifiEnabled = true;
uint32_t lastBatteryPoll = 0;
Preferences settings;
size_t menuIndex = 0;
size_t timerIndex = 0;
uint32_t timerDeadline = 0;
bool timerRunning = false;
int alarmHour = 7, alarmMinute = 0;
bool alarmEnabled = false;
time_t lastAlarm = -1;
int editHour = 12, editMinute = 0, editField = 0;
bool dateKnown = false;
bool nightMode = false, autoBlank = false, blanked = false;
bool powerSaver = false;
uint32_t lastInput = 0, captureStarted = 0, lastSound = 0;
uint8_t ringCount = 0;
size_t irChoice = 0, irIndex = 0;
bool deleteSelected = false;
size_t irButton = 0, irButtons = 0, favoriteCursor = 0, sequenceCursor = 0;
uint32_t sequenceNext = 0, lastWeatherRequest = 0;
bool sequenceRunning = false, weatherRequested = false;
bool weatherWaitingForWifi = false;
bool weatherOffline = false, weatherForecastTab = false;
uint32_t weatherConnectionStarted = 0;
String favorites;
String irFile, status, aiText, wifiName, wifiPassword;
size_t aiOffset = 0, aiNext = 0;
enum class AiRequest { Idle, Waiting, Disconnected, TimedOut };
AiRequest aiRequest = AiRequest::Idle;
uint32_t aiSentAt = 0;
int wifiNetworks = WIFI_SCAN_FAILED;
int wifiIndex = 0;
struct WifiScan {
    int count = WIFI_SCAN_FAILED;
    int error = 0;
    std::unique_ptr<wifi_ap_record_t[]> records;
};
std::atomic<WifiScan*> wifiScanReady{nullptr};
std::unique_ptr<wifi_ap_record_t[]> wifiResults;
String selectedNetwork, editorText, pendingNetwork, pendingPassword, wifiNotice;
bool manualNetwork = false;
size_t editorGroup = 0, editorIndex = 0;
uint32_t wifiJoinStarted = 0;
uint32_t wifiLastNeeded = 0;
constexpr const char* editorKeys[] = {"<+-x", "abcdefghijklmnopqrstuvwxyz", "ABCDEFGHIJKLMNOPQRSTUVWXYZ", "0123456789",
    "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~", "абвгдеёжзийклмнопрстуфхцчшщъыьэюя", "АБВГДЕЁЖЗИЙКЛМНОПРСТУФХЦЧШЩЪЫЬЭЮЯ"};
constexpr const char* editorGroups[] = {"Actions", "Lowercase", "Uppercase", "Numbers", "Symbols", "Russian lower", "Russian upper"};
struct WifiProfile { char ssid[33]; char password[64]; };
constexpr size_t wifiProfileLimit = 8;
WifiProfile wifiProfiles[wifiProfileLimit]{};
size_t savedWifiIndex = 0;
bool reconnectAfterScan = false;
std::atomic_bool wifiSynced{false};
int16_t micSamples[480];
int micLevel = 0;
bool micPending = false;

// Calculator
String calcExpr = "0";
bool calcWaitingOperand = false;
double calcResult = 0;
uint32_t calcLastInput = 0;

// AI (local OpenRouter client)
String aiApiKey;
String aiModel = "nvidia/nemotron-3.5-super-vl:free";
String aiResponse = "";
String aiCurrentQuestion = "";
bool aiLoading = false;
bool aiWaitingResponse = false;
uint32_t aiRequestTime = 0;

// Games
size_t gameCursor = 0;
int gameScore = 0;
int gameHighScore = 0;
int gamePlayerX = 0;
float gamePlayerY = 0;
float gameVelY = 0;
int gameObstacleX = 0;
int gameObstacleY = 0;
int gameObstacleW = 0;
int gameObstacleH = 0;
int gameObstacleType = 0;
bool gameObstaclePassed = false;
uint32_t gameLastTick = 0;
bool gameOver = false;
int gameScroll = 0;
float gameBirdY = 0;
float gameBirdVelocity = 0;
uint32_t gameFlapAt = 0;
int gamePipeX = 0;
int gamePipeGapY = 0;
int gameSnakeDir = 0;
int gameFoodX = 0;
int gameFoodY = 0;
uint8_t gameSnakeBX[200], gameSnakeBY[200];
int gameSnakeLen = 0;

double evalCalc(const String& expr);
String aiAskOpenRouter(const String& question);
void drawCalculator();
void drawAIChat();
void drawGameSelect();
void drawGeometryDash();
void drawFlappyBird();
void drawSnake();
void placeSnakeFood();

size_t menuCount() { return uiFlowPartition ? menuSize : menuSize - 1; }

bool selectUiFlowBoot() {
    return uiFlowPartition && esp_ota_set_boot_partition(uiFlowPartition) == ESP_OK;
}

bool updateBattery() {
    lastBatteryPoll = millis();
    const int level = M5.Power.getBatteryLevel();
    const int percent = level >= 0 && level <= 100 ? level : -1;
    const bool charging = M5.Power.isCharging();
    const bool changed = percent != batteryLevel || charging != batteryCharging;
    batteryLevel = percent;
    batteryCharging = charging;
    return changed;
}

void drawBattery() {
    char label[5] = "--%";
    if (batteryLevel >= 0) {
        snprintf(label, sizeof(label), "%d%%", batteryLevel);
    }

    const uint32_t color = batteryLevel < 0 ? dateColor : batteryLevel <= 20 ? 0xFF9B9B :
        batteryLevel < 60 ? 0xFFE18C : 0x9DE5B0;

    if (powerSaver) {
        screen.fillEllipse(61, 10, 5, 6, 0x9DE5B0);
        screen.fillTriangle(61, 6, 66, 4, 65, 12, 0x9DE5B0);
        screen.drawLine(56, 18, 63, 8, background);
        screen.drawLine(59, 14, 63, 13, background);
    }
    if (wifiConnected) {
        screen.drawArc(43, 16, 9, 8, 225, 315, hourColor);
        screen.drawArc(43, 16, 5, 4, 225, 315, hourColor);
        screen.fillCircle(43, 16, 1, hourColor);
    }
    if (batteryCharging) {
        screen.fillTriangle(28, 4, 21, 12, 27, 12, 0xFFE18C);
        screen.fillTriangle(26, 19, 33, 10, 27, 10, 0xFFE18C);
    }

    screen.fillRoundRect(71, 4, 60, 17, 8, 0x2F283E);
    screen.drawRoundRect(77, 8, 14, 9, 2, color);
    screen.drawFastVLine(91, 10, 5, color);
    if (batteryLevel > 0) {
        const int fill = (batteryLevel * 10 + 99) / 100;
        screen.fillRect(79, 10, fill, 5, color);
    }

    screen.setTextDatum(middle_right);
    screen.setFont(&fonts::Font2);
    screen.setTextSize(1);
    screen.setTextColor(color);
    screen.drawString(label, 126, 12);
}

void beginMarqueeFrame() {
    marqueeCount = 0;
    marqueeFrameTime = millis();
}

void textLine(const String& text, int y, int width = 123, int x = center) {
    const int measured = screen.textWidth(text);
    if (measured <= width) {
        screen.drawString(text, x, y);
        return;
    }

    uint32_t key = 2166136261u ^ (static_cast<uint32_t>(view) << 16) ^ (y << 8) ^ x;
    for (size_t i = 0; i < text.length(); ++i) {
        key = (key ^ static_cast<uint8_t>(text[i])) * 16777619u;
    }
    const size_t slot = marqueeCount++;
    uint32_t started = marqueeFrameTime;
    if (slot < sizeof(marqueeLines) / sizeof(*marqueeLines)) {
        auto& line = marqueeLines[slot];
        if (line.key != key || line.started == 0) {
            line.key = key;
            line.started = marqueeFrameTime;
        }
        started = line.started;
    }
    constexpr uint32_t pauseMs = 850, msPerPixel = 40;
    const int distance = measured - width;
    const uint32_t phase = (marqueeFrameTime - started) % (2 * pauseMs + distance * msPerPixel);
    const int offset = phase <= pauseMs ? 0 : std::min(distance, static_cast<int>((phase - pauseMs) / msPerPixel));
    const auto datum = screen.getTextDatum();
    int clipX, clipY, clipWidth, clipHeight;
    screen.getClipRect(&clipX, &clipY, &clipWidth, &clipHeight);
    const int left = x - width / 2;
    const int height = screen.fontHeight() + 6;
    screen.setClipRect(left, y - height / 2, width, height);
    screen.setTextDatum(middle_left);
    screen.drawString(text, left - offset, y);
    screen.setTextDatum(datum);
    screen.setClipRect(clipX, clipY, clipWidth, clipHeight);
}

void drawMenu() {
    beginMarqueeFrame();
    screen.fillScreen(background);
    screen.fillCircle(132, 235, 70, 0x221A36);
    drawBattery();
    screen.setTextDatum(middle_center);
    screen.setTextSize(1);
    screen.setFont(&fonts::Font2);
    screen.setTextColor(dateColor);
    textLine("StickS3", 32);
    const size_t first = (menuIndex / 4) * 4;
    for (size_t i = first; i < first + 4 && i < menuCount(); ++i) {
        const int y = 55 + (i - first) * 35;
        screen.fillRoundRect(10, y, 115, 29, 11, i == menuIndex ? 0x584176 : 0x292335);
        if (i == menuIndex) screen.fillCircle(22, y + 14, 3, 0xDBC3FF);
        screen.setTextColor(i == menuIndex ? hourColor : dateColor);
        textLine(menu[i].title, y + 14, 94, 74);
    }
    screen.setTextColor(dateColor);
    textLine("M5: Open / B: Next", 214);
    screen.pushSprite(0, 0);
}

void drawClock(const tm* localTime) {
    beginMarqueeFrame();
    char date[20] = "Sync time via USB";
    char hours[3] = "--";
    char minutes[3] = "--";
    if (localTime != nullptr) {
        if (dateKnown) {
            strftime(date, sizeof(date), "%a, %d %b", localTime);
        } else {
            strcpy(date, "Manual time");
        }
        strftime(hours, sizeof(hours), "%H", localTime);
        strftime(minutes, sizeof(minutes), "%M", localTime);
    }

    screen.fillScreen(background);
    screen.fillCircle(130, 212, 78, 0x261E3B);
    screen.fillCircle(143, 226, 59, 0x32274D);
    screen.fillCircle(156, 239, 42, 0x3D305F);
    screen.fillRoundRect(13, 25, 109, 26, 13, 0x2F283E);
    drawBattery();

    screen.setTextDatum(middle_center);
    screen.setFont(&fonts::Font2);
    screen.setTextSize(1);
    screen.setTextColor(dateColor);
    textLine(date, 38, 101);

    screen.setFont(&fonts::FreeSansBold24pt7b);
    screen.setTextSize(1.9f, 1.8f);
    screen.setTextColor(hourColor);
    textLine(hours, 92);
    screen.setTextColor(minuteColor);
    textLine(minutes, 162);
    screen.setFont(&fonts::Font2);
    screen.setTextSize(1);
    screen.setTextColor(dateColor);
    textLine("M5: Back", 214);
    screen.pushSprite(0, 0);
}

void toolHeader(const char* title, const char* footer = "Hold M5: Back") {
    screen.fillScreen(background);
    drawBattery();
    screen.setTextDatum(middle_center);
    screen.setFont(&fonts::FreeSansBold12pt7b);
    screen.setTextSize(1);
    screen.setTextColor(hourColor);
    textLine(title, 42);
    screen.setFont(&fonts::Font2);
    screen.setTextColor(dateColor);
    textLine(footer, 220);
}

void startWifi() {
    if (wifiEnabled && !wifiName.isEmpty() && wifiNetworks != WIFI_SCAN_RUNNING) {
        wifiLastNeeded = millis();
        WiFi.mode(WIFI_STA);
        WiFi.setAutoReconnect(true);
        WiFi.begin(wifiName.c_str(), wifiPassword.c_str());
        wifiSynced = false;
        sntp_set_time_sync_notification_cb([](timeval*) { wifiSynced = true; });
        configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
    }
}

size_t savedWifiCount() {
    size_t count = 0;
    while (count < wifiProfileLimit && wifiProfiles[count].ssid[0]) ++count;
    return count;
}

bool validWifiProfile(const WifiProfile& profile) {
    return profile.ssid[0] && memchr(profile.ssid, '\0', sizeof(profile.ssid)) &&
           memchr(profile.password, '\0', sizeof(profile.password));
}

bool rememberWifi(const String& network, const String& password) {
    WifiProfile next[wifiProfileLimit]{};
    network.toCharArray(next[0].ssid, sizeof(next[0].ssid));
    password.toCharArray(next[0].password, sizeof(next[0].password));
    size_t target = 1;
    for (size_t i = 0; i < savedWifiCount() && target < wifiProfileLimit; ++i) {
        if (network != wifiProfiles[i].ssid) next[target++] = wifiProfiles[i];
    }
    if (memcmp(wifiProfiles, next, sizeof(next)) == 0) return true;
    if (settings.putBytes("wifi-profiles", next, sizeof(next)) != sizeof(next)) return false;
    memcpy(wifiProfiles, next, sizeof(next));
    savedWifiIndex = 0;
    return true;
}

void scanWifiTask(void* argument) {
    auto* result = static_cast<WifiScan*>(argument);
    vTaskDelay(pdMS_TO_TICKS(160));
    // Arduino's scan event handler owns the ESP-IDF result list.
    int count = WiFi.scanNetworks(false, false, false, 280);
    if (count == 0) count = WiFi.scanNetworks(false, false, true, 280);
    if (count >= 0) {
        count = std::min(count, 80);
        result->count = 0;
        if (count > 0) result->records.reset(new (std::nothrow) wifi_ap_record_t[count]);
        if (result->records) {
            int visible = 0;
            for (int i = 0; i < count; ++i) {
                const String ssid = WiFi.SSID(i);
                if (ssid.isEmpty()) continue;
                const auto authmode = WiFi.encryptionType(i);
                const auto* begin = result->records.get();
                if (std::any_of(begin, begin + visible, [&ssid, authmode](const wifi_ap_record_t& item) {
                    return item.authmode == authmode && ssid == reinterpret_cast<const char*>(item.ssid);
                })) continue;
                auto& ap = result->records[visible++];
                ssid.toCharArray(reinterpret_cast<char*>(ap.ssid), sizeof(ap.ssid));
                ap.authmode = authmode;
            }
            result->count = visible;
        } else if (count > 0) {
            result->count = WIFI_SCAN_FAILED;
            result->error = ESP_ERR_NO_MEM;
        }
    } else {
        result->error = count;
    }
    WiFi.scanDelete();
    wifiScanReady.store(result);
    vTaskDelete(nullptr);
}

void scanWifi() {
    if (!wifiEnabled || wifiNetworks == WIFI_SCAN_RUNNING || !pendingNetwork.isEmpty()) return;
    if (weather::loading()) { wifiNotice = "Weather is updating"; return; }
    if (!WiFi.mode(WIFI_STA)) { wifiNotice = "Wi-Fi unavailable"; return; }
    wifiLastNeeded = millis();
    WiFi.setAutoReconnect(false);
    reconnectAfterScan = !wifiName.isEmpty();
    if (WiFi.status() != WL_CONNECTED) esp_wifi_disconnect();
    wifiIndex = 0;
    wifiResults.reset();
    wifiNotice = "";
    auto* scan = new (std::nothrow) WifiScan;
    if (scan && xTaskCreate(scanWifiTask, "wifi-scan", 4096, scan, 1, nullptr) == pdPASS) {
        wifiNetworks = WIFI_SCAN_RUNNING;
    } else {
        delete scan;
        wifiNetworks = WIFI_SCAN_FAILED;
        wifiNotice = "Scan could not start";
        WiFi.setAutoReconnect(true);
        if (reconnectAfterScan) startWifi();
    }
}

bool joinWifi(const String& network, const String& password) {
    if (!wifiEnabled || network.isEmpty() || network.length() > 32 || password.length() > 63 || wifiNetworks == WIFI_SCAN_RUNNING ||
        (!password.isEmpty() && password.length() < 8) || !pendingNetwork.isEmpty()) return false;
    if (WiFi.status() == WL_CONNECTED && WiFi.SSID() == network) {
        if (network == wifiName) rememberWifi(network, wifiPassword);
        wifiNotice = "Already connected";
        return true;
    }
    WiFi.mode(wifiTransfer::accessPoint() ? WIFI_AP_STA : WIFI_STA);
    WiFi.setAutoReconnect(false);
    wifiResults.reset();
    wifiNetworks = WIFI_SCAN_FAILED;
    wifiIndex = 0;
    pendingNetwork = network;
    pendingPassword = password;
    wifiJoinStarted = millis();
    wifiNotice = "Connecting...";
    WiFi.disconnect(false, false);
    WiFi.begin(pendingNetwork.c_str(), pendingPassword.c_str());
    wifiSynced = false;
    sntp_set_time_sync_notification_cb([](timeval*) { wifiSynced = true; });
    configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
    return true;
}

void stopWifiRadio() {
    WiFi.setAutoReconnect(false);
    if (WiFi.getMode() != WIFI_OFF) WiFi.mode(WIFI_OFF);
    wifiResults.reset();
    wifiNetworks = WIFI_SCAN_FAILED;
    wifiIndex = std::min(wifiIndex, 1);
}

bool wifiJoinRemote(const String& ssid, const String& password) {
    String pass = password;
    if (pass.isEmpty()) {
        for (size_t i = 0; i < savedWifiCount(); ++i) {
            if (ssid == wifiProfiles[i].ssid) { pass = wifiProfiles[i].password; break; }
        }
    }
    return joinWifi(ssid, pass);
}

String wifiRemoteInfo() {
    String out = "current=";
    out += WiFi.status() == WL_CONNECTED ? WiFi.SSID() : (wifiName.isEmpty() ? "-" : wifiName);
    out += '\n';
    for (size_t i = 0; i < savedWifiCount(); ++i) out += "saved=" + String(wifiProfiles[i].ssid) + '\n';
    return out;
}

bool setWifiEnabled(bool enabled) {
    if (wifiEnabled == enabled) return true;
    if (settings.putBool("wifi-enabled", enabled) != 1) {
        wifiNotice = "Could not save setting";
        return false;
    }
    wifiEnabled = enabled;
    wifiIndex = 0;
    wifiNotice = "";
    if (enabled) {
        startWifi();
        if (wifiName.isEmpty() && wifiNetworks != WIFI_SCAN_RUNNING) scanWifi();
    } else {
        weatherWaitingForWifi = false;
        pendingNetwork = "";
        pendingPassword = "";
        wifiTransfer::stop();
        if (view == View::IrWifi) status = "Turn on Wi-Fi";
        if (wifiNetworks == WIFI_SCAN_RUNNING) esp_wifi_scan_stop();
        else stopWifiRadio();
    }
    return true;
}

void pollWifi() {
    if (auto* scan = wifiScanReady.exchange(nullptr)) {
        if (!wifiEnabled) {
            delete scan;
            stopWifiRadio();
            return;
        }
        wifiNetworks = scan->count;
        wifiResults = std::move(scan->records);
        if (wifiNetworks < 0) wifiNotice = String("Scan error ") + scan->error;
        else if (!wifiNetworks) wifiNotice = "No 2.4 GHz networks";
        WiFi.setAutoReconnect(true);
        if (reconnectAfterScan && WiFi.status() != WL_CONNECTED) startWifi();
        delete scan;
    }
    if (pendingNetwork.isEmpty()) return;
    if (WiFi.status() == WL_CONNECTED && WiFi.SSID() == pendingNetwork) {
        wifiName = pendingNetwork;
        wifiPassword = pendingPassword;
        WiFi.setAutoReconnect(true);
        const bool saved = rememberWifi(wifiName, wifiPassword);
        wifiNotice = saved ? "Connected" : "Connected, save error";
    } else if (millis() - wifiJoinStarted >= 18000) {
        WiFi.disconnect(false, false);
        startWifi();
        wifiNotice = "Connection failed";
    } else return;
    pendingNetwork = "";
    pendingPassword = "";
}

int visibleNetworks() { return std::max(0, wifiNetworks); }

int wifiRowCount() {
    if (!wifiEnabled) return 2;
    if (wifiNetworks == WIFI_SCAN_RUNNING || !pendingNetwork.isEmpty()) return 1;
    return visibleNetworks() + 4;
}

const char* editorCharacters() {
    if (view == View::IrRename) {
        if (editorGroup == 0) return "<-x";
        if (editorGroup == 4) return "-_";
    }
    return editorKeys[editorGroup];
}

size_t editorKeyCount() {
    size_t count = 0;
    for (const char* key = editorCharacters(); *key; ++key) {
        if ((static_cast<uint8_t>(*key) & 0xC0) != 0x80) ++count;
    }
    return count;
}

String editorKey() {
    const char* key = editorCharacters();
    for (size_t i = 0; i < editorIndex && *key; ++i) {
        ++key;
        while ((static_cast<uint8_t>(*key) & 0xC0) == 0x80) ++key;
    }
    const char* end = *key ? key + 1 : key;
    while ((static_cast<uint8_t>(*end) & 0xC0) == 0x80) ++end;
    String value;
    value.concat(key, end - key);
    return value;
}

bool isTextEditor(View current) {
    return current == View::WifiName || current == View::WifiPassword || current == View::AiAsk || current == View::AiSetup || current == View::IrRename;
}

void eraseEditorCharacter() {
    if (editorText.isEmpty()) return;
    size_t end = editorText.length() - 1;
    while (end && (static_cast<uint8_t>(editorText[end]) & 0xC0) == 0x80) --end;
    editorText.remove(end);
    status = "";
}

void brightness() {
    M5.Display.setBrightness(blanked ? 0 : powerSaver ? (nightMode ? 12 : 28) : nightMode ? 22 : 100);
}

void applyPowerSaver() {
    setCpuFrequencyMhz(powerSaver ? 80 : 240);
    wifiLastNeeded = millis();
    brightness();
}

void saveIdleWifi(uint32_t now) {
    if (!wifiEnabled || !powerSaver || WiFi.getMode() == WIFI_OFF) return;
    if (view == View::Wifi || view == View::WifiSaved || view == View::WifiName || view == View::WifiPassword ||
        view == View::IrWifi || wifiNetworks == WIFI_SCAN_RUNNING || !pendingNetwork.isEmpty() ||
        weatherWaitingForWifi || weather::loading()) {
        wifiLastNeeded = now;
    } else if (now - wifiLastNeeded >= wifiIdleMs && WiFi.mode(WIFI_OFF)) {
        wifiResults.reset();
        wifiIndex = 0;
        wifiNetworks = WIFI_SCAN_FAILED;
        wifiNotice = "";
    }
}

bool canFetchWeather() {
    return wifiEnabled && WiFi.status() == WL_CONNECTED && dateKnown;
}

void requestWeather() {
    if (weatherOffline) {
        status = "Offline mode";
        return;
    }
    if (!wifiEnabled) {
        status = "Wi-Fi is off";
        return;
    }
    if (weather::loading() || weatherWaitingForWifi) return;
    if (!canFetchWeather()) {
        if (WiFi.getMode() == WIFI_OFF && !wifiName.isEmpty()) startWifi();
        if (WiFi.getMode() == WIFI_OFF) {
            status = "Connect in Wi-Fi";
        } else {
            weatherWaitingForWifi = true;
            weatherConnectionStarted = millis();
            status = "Connecting...";
        }
        return;
    }
    status = "";
    lastWeatherRequest = millis();
    weatherRequested = true;
    weather::request();
}

void pollWeather(uint32_t now) {
    if (!weatherWaitingForWifi) return;
    if (canFetchWeather()) {
        weatherWaitingForWifi = false;
        requestWeather();
    } else if (now - weatherConnectionStarted >= weatherConnectionMs) {
        weatherWaitingForWifi = false;
        status = "Wi-Fi + date needed";
    }
}

String favoriteAt(size_t index) {
    int start = 0;
    while (index--) {
        const int end = favorites.indexOf('\n', start);
        if (end < 0) return String();
        start = end + 1;
    }
    const int end = favorites.indexOf('\n', start);
    return end < 0 ? String() : favorites.substring(start, end);
}

String favoriteKey(const String& name, size_t index) { return name + ':' + String(index); }

void toggleFavorite(const String& name, size_t index) {
    const String key = favoriteKey(name, index) + '\n';
    const int pos = ('\n' + favorites).indexOf('\n' + key);
    if (pos >= 0) {
        favorites.remove(pos, key.length());
        status = "Removed from favorites";
    } else if (favorites.length() + key.length() <= 1500) {
        favorites += key;
        status = "Added to favorites";
    } else {
        status = "Favorites full";
        return;
    }
    settings.putString("favorites", favorites);
}

bool finishIrFileEdit() {
    const String pending = settings.getString("ir-edit", "");
    if (pending.isEmpty()) return true;
    const int separator = pending.indexOf(':');
    const String oldName = pending.substring(0, separator);
    const String newName = pending.substring(separator + 1);
    bool oldExists;
    if (separator <= 0 || !infrared::fileExists(oldName, oldExists)) return false;
    // LittleFS commits rename and remove atomically. If the old name is gone,
    // finish the matching favorites update even after a reset.
    if (!oldExists) {
        const String prefix = oldName + ':';
        String updated;
        if (!updated.reserve(favorites.length())) return false;
        for (int start = 0, end; (end = favorites.indexOf('\n', start)) >= 0; start = end + 1) {
            const String key = favorites.substring(start, end);
            if (!key.startsWith(prefix)) {
                if (!updated.concat(key + '\n')) return false;
            } else if (!newName.isEmpty()) {
                if (!updated.concat(newName + key.substring(oldName.length()) + '\n')) return false;
            }
        }
        if (updated != favorites) {
            if (updated.isEmpty()) {
                if (!settings.remove("favorites")) return false;
            } else if (settings.putString("favorites", updated) != updated.length()) {
                return false;
            }
            favorites = std::move(updated);
        }
    }
    return settings.remove("ir-edit");
}

const char* editIrFile(const String& name, const String& newName) {
    if (!finishIrFileEdit()) return "Settings error";
    const bool affectsFavorites = name != newName && ('\n' + favorites).indexOf('\n' + name + ':') >= 0;
    if (affectsFavorites) {
        bool exists;
        if (!infrared::fileExists(name, exists)) return "Storage error";
        if (!exists) return "File missing";
        if (newName.length() > name.length()) {
            const String prefix = '\n' + name + ':';
            const String entries = '\n' + favorites;
            size_t size = favorites.length();
            for (int found = entries.indexOf(prefix); found >= 0; found = entries.indexOf(prefix, found + 1)) {
                size += newName.length() - name.length();
            }
            if (size >= 4000) return "Favorites full";
        }
        const String pending = name + ':' + newName;
        if (settings.putString("ir-edit", pending) != pending.length()) return "Settings error";
    }
    const auto result = infrared::editFile(name, newName);
    if (affectsFavorites && !finishIrFileEdit()) return "Favorites pending";
    switch (result) {
        case infrared::FileEdit::Ok: return nullptr;
        case infrared::FileEdit::InvalidName: return "Invalid name";
        case infrared::FileEdit::Missing: return "File missing";
        case infrared::FileEdit::NameInUse: return "Name already used";
        case infrared::FileEdit::StorageError: return "Storage error";
    }
    return "Storage error";
}

constexpr View irViews[] = {View::IrCapture, View::IrFiles, View::IrFavorites, View::IrWifi, View::IrBle};
constexpr const char* irLabels[] = {"Record", "Saved remotes", "Favorites", "Wi-Fi transfer", "Bluetooth transfer"};

void ring() {
    ringCount = 6;
    lastSound = millis() - 650;
}

void updateSound() {
    if (view == View::IrCapture && status.isEmpty()) return;
    if (ringCount && millis() - lastSound >= 650 && view != View::IrCapture && view != View::Mic) {
        M5.Speaker.tone(1600, 220);
        lastSound = millis();
        --ringCount;
    } else if (powerSaver && !ringCount && millis() - lastSound >= 500 &&
               M5.Speaker.isRunning() && !M5.Speaker.isPlaying()) {
        M5.Speaker.end();
    }
}

void changeView(View next) {
    const View previous = view;
    if (isTextEditor(view)) editorText = "";
    if (view == View::IrCapture) infrared::stopCapture();
    if (view == View::Mic) { M5.Mic.end(); micPending = false; }
    if ((view == View::Ai || view == View::AiAsk) && next != View::Ai && next != View::AiAsk) bluetoothAi::stopAdvertising();
    if (view == View::IrBle) bluetoothAi::stopAdvertising();
    if (view == View::IrWifi && wifiTransfer::stop()) startWifi();
    if (view == View::Weather && next != View::Weather) weatherWaitingForWifi = false;
    if (view == View::IrButtons) sequenceRunning = false;
    view = next;
    status = "";
    if (next == View::SetTime || next == View::Alarm) {
        const time_t local = time(nullptr) + utcOffset;
        tm fields{};
        gmtime_r(&local, &fields);
        editHour = next == View::Alarm ? alarmHour : clockSet ? fields.tm_hour : 12;
        editMinute = next == View::Alarm ? alarmMinute : clockSet ? fields.tm_min : 0;
        editField = 0;
    } else if (next == View::IrCapture) {
        M5.Speaker.end();
        if (!M5.Power.getExtOutput()) {
            if (!M5.Power.setExtOutput(true)) {
                status = "IR power error";
                return;
            }
            delay(25);
        }
        if (infrared::startCapture()) captureStarted = millis();
        else status = "Receiver error";
    } else if (next == View::IrFiles) {
        if (previous == View::Menu || previous == View::Ir) filesBack = previous;
        if (previous != View::IrManage && previous != View::IrRename && previous != View::IrDelete) irIndex = 0;
        irFile = infrared::fileAt(irIndex);
        if (irFile.isEmpty() && irIndex != 0) {
            irIndex = 0;
            irFile = infrared::fileAt(0);
        }
    } else if (next == View::IrManage || next == View::IrDelete) {
        deleteSelected = false;
    } else if (next == View::IrButtons) {
        irButton = 0;
        irButtons = infrared::buttonCount(irFile);
    } else if (next == View::IrFavorites) {
        favoriteCursor = 0;
    } else if (next == View::IrWifi) {
        irWifiBack = previous == View::Menu ? View::Menu : View::Ir;
        if (!wifiEnabled) status = "Turn on Wi-Fi";
        else if (wifiNetworks == WIFI_SCAN_RUNNING || !pendingNetwork.isEmpty()) status = "Wi-Fi busy";
        else if (!wifiTransfer::start()) status = "Wi-Fi error";
    } else if (isTextEditor(next)) {
        editorGroup = next == View::AiAsk ? 5 : 1;
        editorIndex = 0;
        editorText = next == View::IrRename ? irFile.substring(0, irFile.length() - 3) : String();
    } else if (next == View::Wifi) {
        wifiIndex = 0;
        if (previous == View::Settings || previous == View::Menu) {
            wifiBack = previous;
            if (wifiNetworks == WIFI_SCAN_FAILED) scanWifi();
        }
    } else if (next == View::WifiSaved) {
        savedWifiIndex = 0;
    } else if (next == View::Settings) {
        if (previous == View::Menu) settingsIndex = 0;
    } else if (next == View::Weather) {
        weatherForecastTab = false;
        if (!weatherRequested || !weather::report().valid || millis() - lastWeatherRequest >= 900000) requestWeather();
    } else if (next == View::Mic) {
        M5.Speaker.end();
        if (!M5.Mic.begin()) status = "Mic unavailable";
    } else if (next == View::Ai || next == View::IrBle) {
        bluetoothAi::start();
    } else if (next == View::Calculator) {
        calcExpr = "0";
        calcWaitingOperand = false;
        calcResult = 0;
        calcLastInput = millis();
    } else if (next == View::AiSetup) {
        editorGroup = 1;
        editorIndex = 0;
        editorText = aiApiKey;
    } else if (next == View::AIChat) {
        aiResponse = "";
        aiCurrentQuestion = "";
        aiLoading = false;
        aiWaitingResponse = false;
    } else if (next == View::GameSelect) {
        gameScore = 0;
        gameOver = false;
    } else if (next == View::GeometryDash) {
        gameOver = false;
        gameScore = 0;
        gameObstaclePassed = false;
        gamePlayerX = 30;
        gamePlayerY = 198;
        gameVelY = 0;
        gameObstacleX = 135;
        gameObstacleY = 0;
        gameObstacleW = 14;
        gameObstacleH = 14;
        gameObstacleType = 0;
        gameLastTick = millis();
        gameScroll = 0;
    } else if (next == View::FlappyBird) {
        gameOver = false;
        gameScore = 0;
        gameBirdY = 110;
        gameBirdVelocity = 0;
        gameFlapAt = 0;
        gamePipeX = 135;
        gamePipeGapY = 100;
        gameLastTick = millis();
    } else if (next == View::Snake) {
        gameOver = false;
        gameScore = 0;
        gameSnakeLen = 3;
        gameSnakeDir = 1;
        for (int i = 0; i < gameSnakeLen; ++i) {
            gameSnakeBX[i] = 5 - i;
            gameSnakeBY[i] = 9;
        }
        placeSnakeFood();
        gameLastTick = millis();
    }
}

void closeTextEditor() {
    if (view == View::AiAsk) changeView(View::Ai);
    else if (view == View::AiSetup) changeView(View::AIChat);
    else if (view == View::IrRename) changeView(View::IrManage);
    else if (view == View::WifiPassword && manualNetwork) {
        changeView(View::WifiName);
        editorText = selectedNetwork;
    } else changeView(View::Wifi);
}

void submitTextEditor() {
    if (view == View::AiAsk) {
        String text = editorText;
        text.trim();
        if (text.isEmpty()) status = "Write a question";
        else if (!aiApiKey.isEmpty() && wifiEnabled && WiFi.status() == WL_CONNECTED) {
            aiCurrentQuestion = text;
            aiWaitingResponse = true;
            aiResponse = aiAskOpenRouter(text);
            aiWaitingResponse = false;
            changeView(View::AIChat);
        } else if (!bluetoothAi::connected()) status = "Connect Android app or set API key";
        else if (aiRequest == AiRequest::Waiting || !bluetoothAi::sendQuestion(text)) status = "Phone is busy";
        else {
            changeView(View::Ai);
            aiText = "";
            aiOffset = 0;
            aiNext = 0;
            aiRequest = AiRequest::Waiting;
            aiSentAt = millis();
        }
    } else if (view == View::IrRename) {
        if (editorText.isEmpty()) {
            status = "Enter a file name";
        } else if (const char* error = editIrFile(irFile, editorText + ".ir")) {
            status = error;
        } else {
            changeView(View::IrFiles);
            status = "File renamed";
        }
    } else if (view == View::WifiName) {
        if (editorText.isEmpty()) status = "Enter a network name";
        else { selectedNetwork = editorText; changeView(View::WifiPassword); }
    } else if (view == View::AiSetup) {
        if (editorText.isEmpty()) status = "Enter API key";
        else {
            aiApiKey = editorText;
            settings.putString("ai-api-key", aiApiKey);
            status = "API key saved";
            changeView(View::AIChat);
        }
    } else if (editorText.length() < 8 && !(manualNetwork && editorText.isEmpty())) {
        status = "At least 8 characters";
    } else if (joinWifi(selectedNetwork, editorText)) changeView(View::Wifi);
    else status = "Connection in progress";
}

void updateTools(bool select, bool next) {
    switch (view) {
        case View::Timer:
            if (select) {
                timerRunning = !timerRunning;
                if (timerRunning) timerDeadline = millis() + 60000ul * timerChoices[timerIndex];
            }
            if (next && !timerRunning) timerIndex = (timerIndex + 1) % (sizeof(timerChoices) / sizeof(*timerChoices));
            break;
        case View::Alarm:
        case View::SetTime:
            if (next && editField == 0) editHour = (editHour + 1) % 24;
            if (next && editField == 1) editMinute = (editMinute + 1) % 60;
            if (next && editField == 2 && view == View::Alarm) {
                alarmEnabled = !alarmEnabled;
                settings.putBool("alarm-on", alarmEnabled);
            }
            if (select && ++editField >= (view == View::Alarm ? 3 : 2)) {
                if (view == View::Alarm) {
                    alarmHour = editHour;
                    alarmMinute = editMinute;
                    settings.putUInt("alarm-time", alarmHour * 60 + alarmMinute);
                    status = "Saved";
                    editField = 0;
                } else {
                    const time_t local = time(nullptr) + utcOffset;
                    const time_t today = clockSet ? local - local % 86400 : 1767225600;
                    timeval value{today + editHour * 3600 + editMinute * 60 - utcOffset, 0};
                    settimeofday(&value, nullptr);
                    clockSet = true;
                    changeView(View::Clock);
                }
            }
            break;
        case View::Display:
            if (select) { nightMode = !nightMode; settings.putBool("night", nightMode); brightness(); }
            if (next) { autoBlank = !autoBlank; settings.putBool("auto-blank", autoBlank); }
            break;
        case View::Power:
            if (select) {
                powerSaver = !powerSaver;
                settings.putBool("power-save", powerSaver);
                applyPowerSaver();
                if (!powerSaver && WiFi.getMode() == WIFI_OFF) startWifi();
            }
            break;
        case View::Weather:
            if (next) weatherForecastTab = !weatherForecastTab;
            if (select || (!weatherOffline && !powerSaver && !weather::report().valid && !weatherRequested && canFetchWeather())) requestWeather();
            break;
        case View::Settings:
            if (next) settingsIndex = (settingsIndex + 1) % (sizeof(settingsMenu) / sizeof(*settingsMenu));
            if (select) changeView(settingsMenu[settingsIndex].view);
            break;
        case View::Ir:
            if (next) irChoice = (irChoice + 1) % (sizeof(irViews) / sizeof(*irViews));
            if (select) changeView(irViews[irChoice]);
            break;
        case View::IrCapture:
            if (status.isEmpty()) {
                status = infrared::captureResult();
                if (status.isEmpty() && millis() - captureStarted >= 15000) {
                    infrared::stopCapture();
                    if (infrared::capturePulseCount()) status = "Signal incomplete";
                    else if (infrared::captureEdgeCount() > 0) status = "No complete signal";
                    else status = infrared::receiverLevel() == 0 ? "IR input held low" : "No signal";
                }
            } else if (select) {
                changeView(View::IrCapture);
            }
            break;
        case View::IrFiles:
            if (next) {
                irFile = infrared::fileAt(++irIndex);
                if (irFile.isEmpty()) { irIndex = 0; irFile = infrared::fileAt(irIndex); }
                status = "";
            }
            if (select && !irFile.isEmpty()) changeView(View::IrButtons);
            break;
        case View::IrManage:
            if (next) deleteSelected = !deleteSelected;
            if (select) changeView(deleteSelected ? View::IrDelete : View::IrRename);
            break;
        case View::IrDelete:
            if (next) deleteSelected = !deleteSelected;
            if (select && !deleteSelected) changeView(View::IrManage);
            else if (select) {
                if (const char* error = editIrFile(irFile, "")) {
                    status = error;
                    deleteSelected = false;
                } else {
                    changeView(View::IrFiles);
                    status = "File deleted";
                }
            }
            break;
        case View::IrButtons:
            if (sequenceRunning) {
                if (select || next) { sequenceRunning = false; status = "Stopped"; }
                else if (static_cast<int32_t>(millis() - sequenceNext) >= 0) {
                    if (!infrared::sendFile(irFile, sequenceCursor++)) { sequenceRunning = false; status = "Send error"; }
                    else if (sequenceCursor == irButtons) { sequenceRunning = false; status = "All sent"; }
                    else sequenceNext = millis() + 180;
                }
            } else if (next) { irButton = (irButton + 1) % (irButtons + 1); status = ""; }
            else if (select && irButton < irButtons) status = infrared::sendFile(irFile, irButton) ? "Sent" : "Send error";
            else if (select && irButtons) { sequenceRunning = true; sequenceCursor = 0; sequenceNext = millis(); }
            break;
        case View::IrFavorites:
            if (next && favoriteAt(++favoriteCursor).isEmpty()) favoriteCursor = 0;
            if (select) {
                const String key = favoriteAt(favoriteCursor);
                const int split = key.lastIndexOf(':');
                if (split > 0) status = infrared::sendFile(key.substring(0, split), key.substring(split + 1).toInt()) ? "Sent" : "Missing command";
            }
            break;
        case View::Speaker:
            if (select) {
                M5.Speaker.tone(1200, 300);
                lastSound = millis();
            }
            break;
        case View::IrWifi:
            if (select && !status.isEmpty()) {
                if (!wifiEnabled) status = "Turn on Wi-Fi";
                else if (wifiNetworks == WIFI_SCAN_RUNNING || !pendingNetwork.isEmpty()) status = "Wi-Fi busy";
                else status = wifiTransfer::start() ? "" : "Wi-Fi error";
            }
            break;
        case View::WifiSaved: {
            const size_t count = savedWifiCount();
            if (!count) break;
            if (next) savedWifiIndex = (savedWifiIndex + 1) % count;
            if (select) {
                const auto& profile = wifiProfiles[savedWifiIndex];
                if (joinWifi(profile.ssid, profile.password)) changeView(View::Wifi);
                else status = wifiEnabled ? "Wi-Fi busy" : "Turn on Wi-Fi";
            }
            break;
        }
        case View::Wifi: {
            const int rows = wifiRowCount();
            if (wifiIndex >= rows) wifiIndex = 0;
            if (next) wifiIndex = (wifiIndex + 1) % rows;
            if (!select) break;
            if (wifiIndex == 0) {
                setWifiEnabled(!wifiEnabled);
                break;
            }
            if (!wifiEnabled) {
                changeView(View::WifiSaved);
                break;
            }
            const int count = visibleNetworks();
            const int option = wifiIndex - 1;
            if (option == count + 2) {
                scanWifi();
            } else if (option == count + 1) {
                manualNetwork = true;
                changeView(View::WifiName);
            } else if (option == count) {
                changeView(View::WifiSaved);
            } else {
                const auto& network = wifiResults[option];
                selectedNetwork = reinterpret_cast<const char*>(network.ssid);
                manualNetwork = false;
                const auto security = network.authmode;
                if (selectedNetwork.isEmpty()) wifiNotice = "Hidden SSID";
                else if (WiFi.status() == WL_CONNECTED && WiFi.SSID() == selectedNetwork) wifiNotice = "Already connected";
                else if (security == WIFI_AUTH_OPEN) joinWifi(selectedNetwork, "");
                else if (security == WIFI_AUTH_WPA2_ENTERPRISE) wifiNotice = "Enterprise unsupported";
                else {
                    size_t remembered = 0;
                    while (remembered < savedWifiCount() && selectedNetwork != wifiProfiles[remembered].ssid) ++remembered;
                    if (remembered < savedWifiCount() && wifiProfiles[remembered].password[0]) {
                        joinWifi(selectedNetwork, wifiProfiles[remembered].password);
                    } else changeView(View::WifiPassword);
                }
            }
            break;
        }
        case View::WifiName:
        case View::WifiPassword:
        case View::IrRename:
        case View::AiAsk:
        case View::AiSetup: {
            const size_t limit = view == View::WifiName ? 32u : view == View::WifiPassword ? 63u :
                                 view == View::IrRename ? infrared::maxFileStemLength :
                                 view == View::AiSetup ? 128u : bluetoothAi::maxQuestionBytes;
            if (next) editorIndex = (editorIndex + 1) % editorKeyCount();
            if (select) {
                if (editorGroup == 0 && editorIndex == 0) submitTextEditor();
                else if (editorGroup == 0 && editorIndex == 1) eraseEditorCharacter();
                else if (editorGroup == 0 && editorIndex == editorKeyCount() - 1) closeTextEditor();
                else {
                    const String key = editorGroup == 0 ? String(" ") : editorKey();
                    if (editorText.length() + key.length() <= limit) editorText += key;
                    status = "";
                }
            }
            break;
        }
        case View::UiFlow:
            if (select) {
                if (selectUiFlowBoot()) ESP.restart();
                else status = "Bruce boot failed";
            }
            break;
        case View::Ai:
            if (select) changeView(View::AiAsk);
            if (next) aiOffset = aiNext < aiText.length() ? aiNext : 0;
            break;
        case View::Calculator: {
            static const char* calcKeys[] = {"7", "8", "9", "/", "4", "5", "6", "*", "1", "2", "3", "-", "0", ".", "=", "+", "C"};
            constexpr size_t calcKeyCount = sizeof(calcKeys) / sizeof(*calcKeys);
            if (next) {
                static size_t calcCursor = 0;
                calcCursor = (calcCursor + 1) % calcKeyCount;
            }
            if (select) {
                static size_t calcCursor = 0;
                const char* key = calcKeys[calcCursor];
                if (strcmp(key, "C") == 0) {
                    calcExpr = "0";
                    calcWaitingOperand = false;
                    calcResult = 0;
                } else if (strcmp(key, "=") == 0) {
                    calcResult = evalCalc(calcExpr);
                    calcExpr = String(calcResult);
                    calcWaitingOperand = true;
                } else if (strchr("+-*/.", key[0]) != nullptr) {
                    if (!calcWaitingOperand) {
                        calcExpr += key;
                        calcWaitingOperand = true;
                    }
                } else {
                    if (calcExpr == "0" || calcWaitingOperand) {
                        calcExpr = key;
                        calcWaitingOperand = false;
                    } else {
                        calcExpr += key;
                    }
                }
                calcLastInput = millis();
            }
            break;
        }
        case View::AIChat:
            if (select) {
                if (aiApiKey.isEmpty()) changeView(View::AiSetup);
                else changeView(View::AiAsk);
            }
            if (next && !aiResponse.isEmpty()) {
                aiResponse = "";
                aiCurrentQuestion = "";
            }
            break;
        case View::GameSelect: {
            static const View games[] = {View::GeometryDash, View::FlappyBird, View::Snake};
            constexpr size_t gameCount = sizeof(games) / sizeof(*games);
            if (next) gameCursor = (gameCursor + 1) % gameCount;
            if (select) changeView(games[gameCursor]);
            break;
        }
        case View::GeometryDash:
            if (gameOver) {
                if (select || next) changeView(view);
            } else if (select && gamePlayerY + 10 >= 208) {
                gameVelY = -6.8f;
            }
            break;
        case View::FlappyBird:
            if (gameOver) {
                if (select || next) changeView(view);
            } else if (select && millis() - gameFlapAt > 90) {
                gameBirdVelocity = -5.0f;
                gameFlapAt = millis();
            }
            break;
        case View::Snake:
            if (gameOver) {
                if (select || next) changeView(view);
            } else {
                if (select || next) {
                    const int dir = (gameSnakeDir + (select ? 3 : 1)) % 4;
                    if (dir != (gameSnakeDir + 2) % 4) gameSnakeDir = dir;
                }
            }
            break;
        default:
            break;
    }
}

void drawAi() {
    toolHeader("Bluetooth AI", "M5: Ask / B: More");
    if (aiText.isEmpty()) {
        const char* message = bluetoothAi::startupMessage();
        if (!message) message = bluetoothAi::connected() ? "Phone connected" : "Connect Android app";
        if (aiRequest == AiRequest::Waiting) message = "Waiting for phone...";
        else if (aiRequest == AiRequest::Disconnected) message = "Phone disconnected";
        else if (aiRequest == AiRequest::TimedOut) message = "No reply. Try again";
        textLine(message, 92);
        textLine("M5: Write question", 128);
        return;
    }
    screen.setFont(&fonts::efontJA_12);
    screen.setTextDatum(top_left);
    size_t start = aiOffset;
    for (int row = 0; row < 8 && start < aiText.length(); ++row) {
        size_t end = start;
        size_t wordBreak = start;
        while (end < aiText.length() && aiText[end] != '\n') {
            size_t next = end + 1;
            while (next < aiText.length() && (static_cast<uint8_t>(aiText[next]) & 0xC0) == 0x80) ++next;
            if (screen.textWidth(aiText.substring(start, next)) > 120 && end > start) {
                if (wordBreak > start) end = wordBreak;
                break;
            }
            if (aiText[end] == ' ') wordBreak = end;
            end = next;
        }
        screen.drawString(aiText.substring(start, end), 7, 68 + row * 16);
        start = end;
        while (start < aiText.length() && (aiText[start] == ' ' || aiText[start] == '\n')) ++start;
    }
    aiNext = start;
}

void drawWeatherIcon(int x, int y, int code) {
    const uint32_t cloud = 0xDAD3EE, sun = 0xFFE18C, rain = 0xA6C8FF;
    if (code <= 2) {
        const int offset = code ? -3 : 0;
        screen.fillCircle(x + offset, y - 2, 4, sun);
        screen.drawFastHLine(x - 8 + offset, y - 2, 2, sun);
        screen.drawFastHLine(x + 7 + offset, y - 2, 2, sun);
        screen.drawFastVLine(x + offset, y - 10, 2, sun);
        if (!code) {
            screen.drawFastVLine(x, y + 5, 2, sun);
            return;
        }
    }
    screen.fillCircle(x + 1, y - 2, 5, cloud);
    screen.fillCircle(x - 5, y + 1, 3, cloud);
    screen.fillCircle(x + 6, y + 1, 3, cloud);
    screen.fillRect(x - 5, y + 1, 12, 4, cloud);
    if (code >= 95) {
        screen.drawLine(x + 2, y + 5, x - 1, y + 10, sun);
        screen.drawLine(x - 1, y + 8, x + 3, y + 8, sun);
        screen.drawLine(x + 3, y + 8, x, y + 12, sun);
    } else if ((code >= 71 && code <= 77) || code == 85 || code == 86) {
        screen.fillCircle(x - 4, y + 8, 1, cloud);
        screen.fillCircle(x + 4, y + 8, 1, cloud);
    } else if (code >= 51) {
        screen.drawLine(x - 2, y + 6, x - 4, y + 9, rain);
        screen.drawLine(x + 5, y + 6, x + 3, y + 9, rain);
    } else if (code >= 45) {
        screen.drawFastHLine(x - 6, y + 8, 12, rain);
    }
}

void drawWeather() {
    toolHeader("Weather", "Hold B: Offline");
    screen.setFont(&fonts::efontJA_12);
    textLine(weather::location(), 64);
    screen.setFont(&fonts::Font2);
    screen.fillRoundRect(weatherForecastTab ? 72 : 10, 74, 53, 18, 8, 0x4A3966);
    textLine("Now", 83, 49, 36);
    textLine("5 days", 83, 49, 98);
    const auto report = weather::report();
    const char* message = weatherOffline ? "Offline mode" : weather::loading() ? "Updating..." :
                          !status.isEmpty() ? status.c_str() : weather::failed() ? "Refresh failed" : "";
    if (!report.valid) {
        textLine(*message ? message : "Connect Wi-Fi to load", 132);
        textLine("No saved forecast", 157);
    } else if (weatherForecastTab) {
        for (size_t i = 0; i < weather::forecastDays; ++i) {
            const auto& day = report.days[i];
            const int y = 104 + i * 18;
            textLine(day.date + 5, y, 44, 25);
            drawWeatherIcon(64, y - 1, day.code);
            char range[18];
            snprintf(range, sizeof(range), "%d / %d", day.low, day.high);
            textLine(range, y, 54, 104);
        }
    } else {
        drawWeatherIcon(34, 114, report.code);
        screen.setFont(&fonts::FreeSansBold12pt7b);
        textLine(String(report.temperature) + " C", 114, 75, 83);
        screen.setFont(&fonts::Font2);
        textLine(weather::description(report.code), 139);
        textLine("Feels " + String(report.feels) + " C", 159);
        textLine(String(report.days[0].low) + " / " + String(report.days[0].high) + " C", 177);
    }
    if (report.valid && (weatherOffline || weather::fromCache() || !wifiConnected || weather::failed())) {
        char cacheLabel[25];
        const time_t saved = static_cast<time_t>(report.fetchedAt) + utcOffset;
        tm fields{};
        gmtime_r(&saved, &fields);
        strftime(cacheLabel, sizeof(cacheLabel), weatherOffline ? "Offline %d.%m %H:%M" : "Saved %d.%m %H:%M", &fields);
        textLine(cacheLabel, 196);
    } else textLine(*message ? message : "M5: Refresh / B: Tab", 196);
}

void drawTool() {
    beginMarqueeFrame();
    char timeText[28];
    switch (view) {
        case View::Timer: {
            toolHeader("Timer");
            const uint32_t seconds = timerRunning ? (timerDeadline - millis() + 999) / 1000 : timerChoices[timerIndex] * 60;
            snprintf(timeText, sizeof(timeText), "%02lu:%02lu", static_cast<unsigned long>(seconds / 60), static_cast<unsigned long>(seconds % 60));
            textLine(timeText, 95);
            textLine(timerRunning ? "M5: Stop" : "M5: Start / B: Time", 166);
            break;
        }
        case View::Alarm:
        case View::SetTime:
            toolHeader(view == View::Alarm ? "Alarm" : "Set time");
            snprintf(timeText, sizeof(timeText), "%02d:%02d", editHour, editMinute);
            textLine(timeText, 83);
            textLine(editField == 0 ? "Hour" : editField == 1 ? "Minute" : alarmEnabled ? "Alarm on" : "Alarm off", 115);
            textLine("B: Change / M5: Next", 156);
            textLine(status, 182);
            break;
        case View::Display:
            toolHeader("Display");
            textLine(nightMode ? "M5: Night on" : "M5: Night off", 90);
            textLine(autoBlank ? "B: Auto-off 30s" : "B: Auto-off off", 127);
            break;
        case View::Power:
            toolHeader("Power saver");
            textLine(powerSaver ? "M5: Saver on" : "M5: Saver off", 88);
            textLine("Dimmer display", 122);
            textLine("Screen sleeps in 8s", 155);
            textLine("Wi-Fi sleeps when idle", 185);
            break;
        case View::Weather:
            drawWeather();
            break;
        case View::Settings:
            toolHeader("Settings");
            for (size_t i = 0; i < sizeof(settingsMenu) / sizeof(*settingsMenu); ++i) {
                const int y = 74 + i * 31;
                if (i == settingsIndex) screen.fillRoundRect(9, y - 12, 117, 25, 8, 0x4A3966);
                textLine(settingsMenu[i].title, y);
            }
            textLine("M5: Open / B: Next", 198);
            break;
        case View::Ir:
            toolHeader("IR remote");
            for (size_t i = 0; i < sizeof(irViews) / sizeof(*irViews); ++i) {
                const int y = 67 + i * 27;
                if (i == irChoice) screen.fillRoundRect(9, y - 11, 117, 23, 8, 0x4A3966);
                textLine(irLabels[i], y);
            }
            break;
        case View::IrCapture:
            toolHeader("Record IR");
            textLine(status.isEmpty() ? "Press remote button" : status, 95);
            if (!status.isEmpty()) textLine("M5: Record again", 145);
            else textLine("Aim from 30-60 cm", 145);
            break;
        case View::IrFiles:
            toolHeader(filesBack == View::Menu ? "Files" : "Saved IR");
            textLine(irFile.isEmpty() ? "No IR files" : irFile, 88);
            if (!irFile.isEmpty()) {
                textLine("M5: Open / B: Next", 122);
                textLine("Hold B: Manage file", 152);
            }
            textLine(status, 184);
            break;
        case View::IrManage:
        case View::IrDelete:
            toolHeader(view == View::IrManage ? "Manage IR" : "Delete IR file?");
            textLine(irFile, 75);
            textLine(view == View::IrManage ? (deleteSelected ? "Delete" : "Rename") :
                     (deleteSelected ? "Delete file" : "Cancel"), 122);
            textLine("M5: Select / B: Next", 159);
            textLine(status, 188);
            break;
        case View::IrButtons: {
            toolHeader("Remote", "Hold M5: Back");
            textLine(irFile, 66);
            if (sequenceRunning) {
                textLine(String(sequenceCursor) + " / " + String(irButtons), 110);
                textLine("M5 or B: Stop", 145);
            } else {
                const String key = favoriteKey(irFile, irButton) + '\n';
                const bool starred = ('\n' + favorites).indexOf('\n' + key) >= 0;
                screen.setFont(&fonts::efontJA_12);
                textLine(irButton < irButtons ? (starred ? "* " : "") + infrared::buttonAt(irFile, irButton) : String("Admin Abuse"), 102);
                screen.setFont(&fonts::Font2);
                textLine(irButton < irButtons ? "M5: Send / B: Next" : "Send all in file", 135);
                if (irButton < irButtons) textLine("Hold B: Favorite", 156);
                textLine(status, 182);
            }
            break;
        }
        case View::IrFavorites: {
            toolHeader("Favorites");
            const String key = favoriteAt(favoriteCursor);
            const int split = key.lastIndexOf(':');
            if (split > 0) {
                const String file = key.substring(0, split);
                const String button = infrared::buttonAt(file, key.substring(split + 1).toInt());
                textLine(file, 80);
                textLine(button.isEmpty() ? "Missing command" : button, 108);
                textLine("M5: Send / B: Next", 145);
                textLine(status, 178);
            } else textLine("No favorites yet", 100);
            break;
        }
        case View::IrWifi:
            toolHeader("Wi-Fi remote", "Hold M5: Back");
            if (status.isEmpty()) {
                const bool ap = wifiTransfer::accessPoint();
                const uint32_t netColor = ap ? 0xFFC978 : 0x7BFFB2;
                screen.fillCircle(13, 57, 4, netColor);
                screen.setTextColor(netColor);
                textLine(ap ? "Offline - own Wi-Fi" : "Online - same Wi-Fi", 57);
                screen.setTextColor(dateColor);
                textLine(ap ? "Join StickS3-IR - setup opens automatically" : "Open http://" + wifiTransfer::address() + " on same Wi-Fi", 76);
                const String link = "http://" + wifiTransfer::address() + "/?key=" + wifiTransfer::key();
                screen.qrcode(link.c_str(), 17, 88, 101, 3, true);
                textLine("Key " + wifiTransfer::key(), 196);
            } else {
                textLine(status, 100);
                textLine("M5: Try again", 133);
            }
            break;
        case View::IrBle:
            toolHeader("IR over BLE");
            if (const char* message = bluetoothAi::startupMessage()) textLine(message, 92);
            else {
                textLine("Open StickS3 AI", 88);
                textLine("Connect and use IR", 120);
            }
            break;
        case View::Motion: {
            toolHeader("Motion");
            float x, y, z;
            if (M5.Imu.getAccel(&x, &y, &z)) {
                snprintf(timeText, sizeof(timeText), "X %+.2f g", x); textLine(timeText, 82);
                snprintf(timeText, sizeof(timeText), "Y %+.2f g", y); textLine(timeText, 110);
                snprintf(timeText, sizeof(timeText), "Z %+.2f g", z); textLine(timeText, 138);
            } else textLine("Sensor unavailable", 100);
            break;
        }
        case View::Mic:
            toolHeader("Mic level");
            textLine(status.isEmpty() ? String(micLevel) + "%" : status, 92);
            screen.drawRoundRect(17, 119, 101, 14, 5, dateColor);
            if (micLevel > 0) screen.fillRect(19, 122, micLevel * 97 / 100, 8, minuteColor);
            break;
        case View::Speaker:
            toolHeader("Speaker");
            textLine("M5: Play test tone", 100);
            break;
        case View::Wifi: {
            toolHeader("Wi-Fi");
            textLine(!wifiEnabled ? String("Radio off") : wifiConnected ? WiFi.localIP().toString() : String("Disconnected"), 64);
            screen.fillRoundRect(7, 77, 121, 25, 8, wifiIndex == 0 ? 0x4A3966 : 0x292335);
            textLine(wifiEnabled ? "Wi-Fi On" : "Wi-Fi Off", 89, 72, 46);
            screen.fillRoundRect(90, 81, 32, 16, 8, wifiEnabled ? 0x9DE5B0 : 0x5C5569);
            screen.fillCircle(wifiEnabled ? 113 : 99, 89, 6, wifiEnabled ? 0x23392A : 0xE2DBEE);
            if (!wifiEnabled) {
                if (wifiIndex == 1) screen.fillRoundRect(7, 111, 121, 24, 8, 0x4A3966);
                textLine("Saved networks", 123);
            } else if (wifiNetworks == WIFI_SCAN_RUNNING) textLine("Scanning...", 126);
            else if (!pendingNetwork.isEmpty()) {
                textLine(pendingNetwork, 125);
                textLine("Connecting...", 151);
            } else {
                const int count = visibleNetworks();
                const int start = (std::max(0, wifiIndex - 1) / 3) * 3;
                for (int i = start; i < start + 3 && i <= count + 2; ++i) {
                    const int y = 119 + (i - start) * 23;
                    if (i + 1 == wifiIndex) screen.fillRoundRect(7, y - 10, 121, 21, 8, 0x4A3966);
                    if (i == count) textLine("Saved networks", y);
                    else if (i == count + 1) textLine("Enter network name", y);
                    else if (i == count + 2) textLine("Scan again", y);
                    else {
                        screen.setFont(&fonts::efontJA_12);
                        textLine(reinterpret_cast<const char*>(wifiResults[i].ssid), y);
                        screen.setFont(&fonts::Font2);
                    }
                }
            }
            textLine(wifiIndex == 0 ? "M5: Toggle / B: Next" : "M5: Select / B: Next", 184);
            if (pendingNetwork.isEmpty()) textLine(wifiNotice, 200);
            break;
        }
        case View::WifiSaved: {
            toolHeader("Saved Wi-Fi");
            const size_t count = savedWifiCount();
            if (!count) textLine("No saved networks", 113);
            const size_t start = (savedWifiIndex / 3) * 3;
            for (size_t i = start; i < start + 3 && i < count; ++i) {
                const int y = 81 + (i - start) * 33;
                if (i == savedWifiIndex) screen.fillRoundRect(7, y - 11, 121, 24, 8, 0x4A3966);
                screen.setFont(&fonts::efontJA_12);
                textLine(wifiProfiles[i].ssid, y);
                screen.setFont(&fonts::Font2);
            }
            if (count) textLine("M5: Connect / B: Next", 182);
            textLine(status, 201);
            break;
        }
        case View::WifiName:
        case View::WifiPassword:
        case View::IrRename:
        case View::AiAsk:
        case View::AiSetup: {
            const bool editingPassword = view == View::WifiPassword;
            const bool renamingFile = view == View::IrRename;
            toolHeader(view == View::AiSetup ? "AI API Key" :
                       view == View::AiAsk ? "Ask AI" : renamingFile ? "Rename IR file" :
                       editingPassword ? "Wi-Fi password" : "Network name",
                       editorText.isEmpty() ? "Hold M5: Back" : "Hold M5: Erase");
            screen.setFont(&fonts::efontJA_12);
            if (!editingPassword) {
                size_t start = 0;
                while (start < editorText.length() && screen.textWidth(editorText.c_str() + start) > 123) {
                    ++start;
                    while ((static_cast<uint8_t>(editorText[start]) & 0xC0) == 0x80) ++start;
                }
                const char* emptyHint = view == View::AiSetup ? "OpenRouter API key" :
                                        view == View::AiAsk ? "Write your question" :
                                        renamingFile ? "Enter a file name" : "Enter network SSID";
                textLine(editorText.isEmpty() ? String(emptyHint) : editorText.substring(start), 92);
            } else textLine(selectedNetwork, 67);
            screen.setFont(&fonts::Font2);
            if (editingPassword) {
                String mask;
                for (size_t i = 0; i < std::min<size_t>(editorText.length(), 12); ++i) mask += '*';
                const char* emptyHint = manualNetwork ? "Open network: empty" : "Enter password";
                textLine(editorText.isEmpty() ? String(emptyHint) : mask + " " + editorText.length(), 97);
            }
            screen.fillRoundRect(10, 112, 115, 34, 10, 0x4A3966);
            const char* actions[] = {view == View::AiSetup ? "Save" : view == View::AiAsk ? "Send" : editingPassword ? "Connect" : "Done",
                                     "Erase", renamingFile ? "Cancel" : "Space", "Cancel"};
            screen.setFont(&fonts::efontJA_12);
            textLine(editorGroup == 0 ? String(actions[editorIndex]) : editorKey(), 129);
            screen.setFont(&fonts::Font2);
            textLine(editorGroups[editorGroup], 158);
            textLine("B: Next / Hold: Set", 180);
            textLine(status, 201);
            break;
        }
        case View::UiFlow:
            toolHeader("Bruce");
            textLine("M5: Open Bruce", 91);
            textLine("Return to StickS3:", 128);
            textLine("flash otadata over USB", 150);
            textLine(status, 182);
            break;
        case View::Ai:
            drawAi();
            break;
        case View::Calculator:
            drawCalculator();
            break;
        case View::AIChat:
            drawAIChat();
            break;
        case View::GameSelect:
            drawGameSelect();
            break;
        case View::GeometryDash:
            drawGeometryDash();
            break;
        case View::FlappyBird:
            drawFlappyBird();
            break;
        case View::Snake:
            drawSnake();
            break;
        default:
            break;
    }
    screen.pushSprite(0, 0);
}

double evalCalc(const String& expr) {
    char buf[64];
    expr.toCharArray(buf, sizeof(buf));
    double a = 0, b = 0;
    char op = 0;
    int n = sscanf(buf, "%lf %c %lf", &a, &op, &b);
    if (n < 3) return a;
    switch (op) {
        case '+': return a + b;
        case '-': return a - b;
        case '*': return a * b;
        case '/': return b != 0 ? a / b : 0;
        default: return a;
    }
}

String aiAskOpenRouter(const String& question) {
    if (!wifiEnabled || WiFi.status() != WL_CONNECTED) return "Wi-Fi off";
    if (aiApiKey.isEmpty()) return "No API key";

    const char* models[] = {"nvidia/nemotron-3.5-super-vl:free", "openrouter/free"};
    for (size_t m = 0; m < 2; ++m) {
        WiFiClientSecure client;
        client.setCACert(weatherRootCa);
        client.setHandshakeTimeout(7);
        HTTPClient http;
        http.setConnectTimeout(8000);
        http.setTimeout(15000);

        if (!http.begin(client, "https://openrouter.ai/api/v1/chat/completions")) {
            http.end();
            continue;
        }
        http.addHeader("Content-Type", "application/json");
        http.addHeader("Authorization", "Bearer " + aiApiKey);
        http.addHeader("HTTP-Referer", "https://sticks3.local");
        http.addHeader("X-Title", "StickS3");

        JsonDocument doc;
        doc["model"] = models[m];
        JsonArray messages = doc.createNestedArray("messages");
        JsonObject msg = messages.createNestedObject();
        msg["role"] = "user";
        msg["content"] = question;
        String body;
        serializeJson(doc, body);

        int code = http.POST(body);
        String result;
        if (code == HTTP_CODE_OK) {
            String payload = http.getString();
            JsonDocument response;
            if (!deserializeJson(response, payload)) {
                const auto& choices = response["choices"];
                if (choices[0]["message"]["content"].is<const char*>()) {
                    result = choices["message"]["content"].as<const char*>();
                }
            }
        } else {
            result = "HTTP " + String(code);
        }
        http.end();
        client.stop();

        if (!result.isEmpty() && !result.startsWith("HTTP")) return result;
        delay(500);
    }
    return "All models unavailable";
}

void updateCalculator() {
    if (millis() - calcLastInput > 30000) calcLastInput = millis();
}

void drawCalculator() {
    toolHeader("Calculator", "M5: Press / B: Next");
    screen.setTextDatum(middle_center);
    screen.setFont(&fonts::Font2);
    screen.setTextSize(1.5f);
    screen.setTextColor(hourColor);
    textLine(calcExpr, 60);
    screen.setFont(&fonts::Font2);
    screen.setTextSize(1);
    screen.setTextColor(dateColor);
    if (calcResult != 0) {
        char buf[32];
        snprintf(buf, sizeof(buf), "= %g", calcResult);
        textLine(buf, 100);
    }
    static const char* calcKeys[] = {"7", "8", "9", "/", "4", "5", "6", "*", "1", "2", "3", "-", "0", ".", "=", "+", "C"};
    constexpr size_t calcKeyCount = sizeof(calcKeys) / sizeof(*calcKeys);
    static size_t calcCursor = 0;
    const int cols = 4;
    const int rows = 5;
    const int bw = 26, bh = 22;
    const int bx = 8, by = 130;
    for (size_t i = 0; i < calcKeyCount; ++i) {
        int cx = bx + (i % cols) * (bw + 4);
        int cy = by + (i / cols) * (bh + 4);
        bool active = (i == calcCursor);
        screen.fillRoundRect(cx, cy, bw, bh, 4, active ? 0x584176 : 0x292335);
        screen.setTextColor(active ? 0xDBC3FF : dateColor);
        screen.setTextDatum(middle_center);
        screen.drawString(calcKeys[i], cx + bw / 2, cy + bh / 2);
    }
    textLine(status, 214);
}

void drawAIChat() {
    toolHeader("AI Chat", "M5: Ask / B: Clear");
    screen.setFont(&fonts::Font2);
    screen.setTextSize(1);
    screen.setTextColor(dateColor);

    if (aiApiKey.isEmpty()) {
        textLine("No API key set.", 50);
        textLine("Open AI menu first.", 72);
        textLine("M5: Setup key", 120);
    } else if (aiWaitingResponse) {
        textLine("Asking OpenRouter...", 50);
        screen.setTextColor(0xFFE18C);
        textLine("Model: " + aiModel, 72);
    } else if (!aiResponse.isEmpty()) {
        textLine("Q: " + aiCurrentQuestion, 46);
        screen.setTextColor(hourColor);
        textLine("A: " + aiResponse, 70);
    } else {
        textLine("Ask a question.", 50);
        textLine("M5: Type & send", 72);
    }
    textLine(status, 201);
}

void drawGameSelect() {
    toolHeader("Games", "M5: Play / B: Next");
    static const char* titles[] = {"Geometry Dash", "Flappy Bird", "Snake"};
    static const char* hints[] = {"M5: Jump", "M5: Flap", "A: Left / B: Right"};
    screen.setFont(&fonts::FreeSansBold12pt7b);
    screen.setTextSize(1);
    screen.setTextColor(hourColor);
    textLine(titles[gameCursor], 100);
    screen.setFont(&fonts::Font2);
    screen.setTextSize(1);
    screen.setTextColor(dateColor);
    textLine(hints[gameCursor], 140);
    screen.fillCircle(gameCursor == 0 ? 40 : gameCursor == 1 ? 74 : 108, 185, 6, 0xDBC3FF);
    textLine(status, 214);
}

void updateGeometryDash() {
    if (gameOver) return;
    uint32_t now = millis();
    if (now - gameLastTick < 16) return;
    gameLastTick = now;

    const float speed = 2.2f + min(gameScore * 0.12f, 2.2f);
    gameObstacleX -= speed;
    if (gameObstacleX < -24) {
        gameObstacleX = 135 + random(30, 90);
        gameObstaclePassed = false;
        gameObstacleType = random(0, 2);
        if (gameObstacleType == 0) {
            gameObstacleH = 14 + random(0, 20);
            gameObstacleW = 12 + random(0, 8);
            gameObstacleY = 208 - gameObstacleH;
        } else {
            gameObstacleH = 12 + random(0, 10);
            gameObstacleW = 14 + random(0, 10);
            gameObstacleY = 80 + random(0, 70);
        }
    }
    if (!gameObstaclePassed && gameObstacleX + gameObstacleW < gamePlayerX) {
        gameObstaclePassed = true;
        ++gameScore;
        if (gameScore > gameHighScore) gameHighScore = gameScore;
    }

    gameVelY += 0.5f;
    gamePlayerY += gameVelY;
    if (gamePlayerY + 10 >= 208) { gamePlayerY = 198; gameVelY = 0; }
    if (gamePlayerY < 58) { gamePlayerY = 58; gameVelY = 0; }

    if (gamePlayerX < gameObstacleX + gameObstacleW && gamePlayerX + 10 > gameObstacleX &&
        gamePlayerY < gameObstacleY + gameObstacleH && gamePlayerY + 10 > gameObstacleY) {
        gameOver = true;
    }
}

void drawGeometryDash() {
    toolHeader("Geometry Dash", "M5: Jump");
    screen.drawFastHLine(0, 208, screenWidth, 0x5C5569);
    if (gameOver) {
        screen.setFont(&fonts::FreeSansBold12pt7b);
        screen.setTextColor(0xFF9B9B);
        textLine("Game Over", 60);
        screen.setFont(&fonts::Font2);
        screen.setTextColor(dateColor);
        char buf[32];
        snprintf(buf, sizeof(buf), "Score: %d  Best: %d", gameScore, gameHighScore);
        textLine(buf, 95);
        textLine("M5 or B: Restart", 130);
    } else {
        screen.fillRect(gamePlayerX, static_cast<int>(gamePlayerY), 10, 10, 0xDBC3FF);
        const uint32_t obstacleColor = gameObstacleType == 0 ? 0xFF9B9B : 0xFFB36B;
        screen.fillRect(gameObstacleX, gameObstacleY, gameObstacleW, gameObstacleH, obstacleColor);
        char buf[32];
        snprintf(buf, sizeof(buf), "Score: %d", gameScore);
        screen.setFont(&fonts::Font2);
        screen.setTextColor(dateColor);
        textLine(buf, 30);
    }
    textLine(status, 214);
}

void updateFlappyBird() {
    if (gameOver) return;
    uint32_t now = millis();
    if (now - gameLastTick < 16) return;
    gameLastTick = now;

    gameBirdVelocity += 0.45f;
    gameBirdY += gameBirdVelocity;
    if (gameBirdY < 62) { gameBirdY = 62; if (gameBirdVelocity < 0) gameBirdVelocity = 0; }
    if (gameBirdY + 10 > 208) { gameOver = true; return; }

    const float speed = 2.3f + min(gameScore * 0.1f, 1.6f);
    gamePipeX -= speed;
    if (gamePipeX < -34) {
        gamePipeX = 135;
        gamePipeGapY = 74 + random(0, 66);
        ++gameScore;
        if (gameScore > gameHighScore) gameHighScore = gameScore;
    }

    if (gamePipeX < 45 && gamePipeX + 30 > 35 &&
        gameBirdY + 8 > gamePipeGapY && gameBirdY + 2 < gamePipeGapY + 46) {
        gameOver = true;
    }
}

void drawFlappyBird() {
    toolHeader("Flappy Bird", "M5: Flap");
    screen.drawFastHLine(0, 208, screenWidth, 0x5C5569);
    if (gameOver) {
        screen.setFont(&fonts::FreeSansBold12pt7b);
        screen.setTextColor(0xFF9B9B);
        textLine("Game Over", 60);
        screen.setFont(&fonts::Font2);
        screen.setTextColor(dateColor);
        char buf[32];
        snprintf(buf, sizeof(buf), "Score: %d  Best: %d", gameScore, gameHighScore);
        textLine(buf, 95);
        textLine("M5 or B: Restart", 130);
    } else {
        const int gapBottom = gamePipeGapY + 46;
        screen.fillRect(gamePipeX, 62, 30, gamePipeGapY - 62, 0x9DE5B0);
        screen.fillRect(gamePipeX - 2, gamePipeGapY - 4, 34, 6, 0x9DE5B0);
        screen.fillRect(gamePipeX, gapBottom, 30, 208 - gapBottom, 0x9DE5B0);
        screen.fillRect(gamePipeX - 2, gapBottom, 34, 6, 0x9DE5B0);
        const int by = static_cast<int>(gameBirdY);
        screen.fillRect(35, by, 10, 10, 0xFFE18C);
        screen.fillRect(38, by + 2, 5, 3, 0xFFF6D8);
        screen.fillCircle(40, by + 4, 1, 0x141321);
        char buf[32];
        snprintf(buf, sizeof(buf), "Score: %d", gameScore);
        screen.setFont(&fonts::Font2);
        screen.setTextColor(dateColor);
        textLine(buf, 30);
    }
    textLine(status, 214);
}

void placeSnakeFood() {
    for (int tries = 0; tries < 60; ++tries) {
        const int cx = random(0, 16), cy = random(0, 19);
        bool freeCell = true;
        for (int i = 0; i < gameSnakeLen; ++i) {
            if (gameSnakeBX[i] == cx && gameSnakeBY[i] == cy) { freeCell = false; break; }
        }
        if (freeCell) {
            gameFoodX = cx;
            gameFoodY = cy;
            return;
        }
    }
    gameOver = true;
}

void updateSnake() {
    if (gameOver) return;
    uint32_t now = millis();
    const uint32_t interval = max(80, 150 - gameScore * 3);
    if (now - gameLastTick < interval) return;
    gameLastTick = now;

    static const int8_t dx[4] = {0, 1, 0, -1};
    static const int8_t dy[4] = {-1, 0, 1, 0};
    const int nx = gameSnakeBX[0] + dx[gameSnakeDir];
    const int ny = gameSnakeBY[0] + dy[gameSnakeDir];
    if (nx < 0 || nx >= 16 || ny < 0 || ny >= 19) { gameOver = true; return; }
    const bool eat = nx == gameFoodX && ny == gameFoodY;
    const int checkLen = eat ? gameSnakeLen : gameSnakeLen - 1;
    for (int i = 0; i < checkLen; ++i) {
        if (gameSnakeBX[i] == nx && gameSnakeBY[i] == ny) { gameOver = true; return; }
    }
    for (int i = gameSnakeLen - 1; i > 0; --i) {
        gameSnakeBX[i] = gameSnakeBX[i - 1];
        gameSnakeBY[i] = gameSnakeBY[i - 1];
    }
    if (eat && gameSnakeLen < 200) ++gameSnakeLen;
    gameSnakeBX[0] = nx;
    gameSnakeBY[0] = ny;
    if (eat) {
        ++gameScore;
        if (gameScore > gameHighScore) gameHighScore = gameScore;
        placeSnakeFood();
    }
}

void drawSnake() {
    toolHeader("Snake", "A: Left / B: Right");
    if (gameOver) {
        screen.setFont(&fonts::FreeSansBold12pt7b);
        screen.setTextColor(0xFF9B9B);
        textLine("Game Over", 60);
        screen.setFont(&fonts::Font2);
        screen.setTextColor(dateColor);
        char buf[32];
        snprintf(buf, sizeof(buf), "Score: %d  Best: %d", gameScore, gameHighScore);
        textLine(buf, 95);
        textLine("M5 or B: Restart", 130);
    } else {
        screen.drawRect(0, 60, 128, 160, 0x5C5569);
        screen.fillRect(gameFoodX * 8 + 1, 64 + gameFoodY * 8 + 1, 6, 6, 0xFF9B9B);
        for (int i = gameSnakeLen - 1; i >= 0; --i) {
            screen.fillRect(gameSnakeBX[i] * 8 + 1, 64 + gameSnakeBY[i] * 8 + 1, 6, 6,
                            i == 0 ? 0xDBC3FF : 0x7FB98A);
        }
        char buf[32];
        snprintf(buf, sizeof(buf), "Score: %d", gameScore);
        screen.setFont(&fonts::Font2);
        screen.setTextColor(dateColor);
        textLine(buf, 30);
    }
    textLine(status, 214);
}

void applyTimeCommand(const char* line) {
    if (strcmp(line, "BLE AI OPEN") == 0) {
        changeView(View::Ai);
        Serial.println("OK");
        return;
    }
    if (strcmp(line, "BLE AI STATUS") == 0) {
        const char* message = bluetoothAi::startupMessage();
        Serial.printf("BLE ready=%u connected=%u error=%d reset=%d uptime=%lu state=%s\n",
                      static_cast<unsigned>(message == nullptr), static_cast<unsigned>(bluetoothAi::connected()),
                      bluetoothAi::startupError(), static_cast<int>(esp_reset_reason()),
                      static_cast<unsigned long>(millis()), message ? message : "Ready");
        return;
    }
    if (strcmp(line, "BRUCE STATUS") == 0) {
        Serial.println(uiFlowPartition ? "BRUCE ready" : "BRUCE unavailable");
        return;
    }
    if (strcmp(line, "BRUCE BOOT") == 0) {
        if (selectUiFlowBoot()) {
            Serial.println("OK");
            delay(100);
            ESP.restart();
        } else Serial.println("ERR");
        return;
    }
    if (strcmp(line, "WIFI ON") == 0 || strcmp(line, "WIFI OFF") == 0) {
        Serial.println(setWifiEnabled(strcmp(line, "WIFI ON") == 0) ? "OK" : "ERR");
        return;
    }
    if (strcmp(line, "WIFI SCAN") == 0) {
        if (!wifiEnabled || view == View::IrWifi || !pendingNetwork.isEmpty()) Serial.println("ERR");
        else { scanWifi(); Serial.println("OK"); }
        return;
    }
    if (strcmp(line, "WIFI STATUS") == 0) {
        Serial.printf("WIFI connected=%u joining=%u networks=%d saved=%u enabled=%u radio=%u\n",
                      static_cast<unsigned>(WiFi.status() == WL_CONNECTED),
                      static_cast<unsigned>(!pendingNetwork.isEmpty()), wifiNetworks, static_cast<unsigned>(savedWifiCount()),
                      static_cast<unsigned>(wifiEnabled), static_cast<unsigned>(WiFi.getMode() != WIFI_OFF));
        return;
    }
    if (strcmp(line, "WEATHER STATUS") == 0) {
        const auto report = weather::report();
        Serial.printf("WEATHER valid=%u days=%u offline=%u cached=%u loading=%u failed=%u\n",
                      static_cast<unsigned>(report.valid), report.valid ? static_cast<unsigned>(weather::forecastDays) : 0u,
                      static_cast<unsigned>(weatherOffline), static_cast<unsigned>(weather::fromCache()),
                      static_cast<unsigned>(weatherWaitingForWifi || weather::loading()), static_cast<unsigned>(weather::failed()));
        return;
    }
    if (strcmp(line, "WEATHER REFRESH") == 0) {
        Serial.println(!weatherOffline && canFetchWeather() && weather::request() ? "OK" : "ERR");
        return;
    }
    if (strncmp(line, "WEATHER ", 8) == 0) {
        char* afterLat;
        const float lat = strtof(line + 8, &afterLat);
        if (afterLat == line + 8 || *afterLat != ' ') { Serial.println("ERR"); return; }
        char* afterLon;
        const float lon = strtof(afterLat + 1, &afterLon);
        const bool ok = afterLon != afterLat + 1 && *afterLon == ' ' && weather::configure(afterLon + 1, lat, lon);
        Serial.println(ok ? "OK" : "ERR");
        return;
    }
    if (strcmp(line, "STATUS") == 0) {
        Serial.printf("STICKS3 battery=%d charging=%u clock=%u\n",
                      batteryLevel, static_cast<unsigned>(batteryCharging), static_cast<unsigned>(clockSet));
        return;
    }
    if (strcmp(line, "IR RECORD") == 0) {
        changeView(View::IrCapture);
        Serial.println(status.isEmpty() ? "READY" : status);
        return;
    }
    if (strcmp(line, "IR RECORD STATUS") == 0) {
        Serial.printf("IR RX active=%u power=%u mv=%.0f level=%d edges=%d pulses=%u result=%s\n",
                      static_cast<unsigned>(view == View::IrCapture && status.isEmpty()),
                      static_cast<unsigned>(M5.Power.getExtOutput()),
                      M5.Power.getExtVoltage(m5::ext_PA),
                      infrared::receiverLevel(),
                      infrared::captureEdgeCount(),
                      static_cast<unsigned>(infrared::capturePulseCount()),
                      view != View::IrCapture ? "Idle" : status.isEmpty() ? "Waiting" : status.c_str());
        return;
    }
    if (strncmp(line, "IR ", 3) == 0) {
        char name[33], newName[33], extra;
        if (sscanf(line + 3, "DELETE %32s %c", name, &extra) == 1) {
            Serial.println(editIrFile(name, "") ? "ERR" : "OK");
            return;
        }
        if (sscanf(line + 3, "RENAME %32s %32s %c", name, newName, &extra) == 2) {
            Serial.println(editIrFile(name, newName) ? "ERR" : "OK");
            return;
        }
        infrared::serialCommand(line + 3);
        return;
    }
    if (strncmp(line, "WIFI ", 5) == 0) {
        String credentials(line + 5);
        const int separator = credentials.indexOf('\t');
        const String ssid = credentials.substring(0, max(0, separator));
        const String password = credentials.substring(separator + 1);
        if (ssid.isEmpty() || ssid.length() > 32 || password.length() > 63) {
            Serial.println("ERR");
            return;
        }
        Serial.println(joinWifi(ssid, password) ? "OK" : "ERR");
        return;
    }
    if (strncmp(line, "TIME ", 5) != 0) {
        Serial.println("ERR");
        return;
    }

    char* epochEnd;
    errno = 0;
    const long epoch = strtol(line + 5, &epochEnd, 10);
    if (errno == ERANGE || *epochEnd != ' ' ||
        epoch < 1704067200L || epoch > INT32_MAX - 86400) {
        Serial.println("ERR");
        return;
    }

    const char* offsetStart = epochEnd + 1;
    char* offsetEnd;
    const long offset = strtol(offsetStart, &offsetEnd, 10);
    if (errno == ERANGE || offsetEnd == offsetStart || *offsetEnd != '\0' ||
        offset < -50400 || offset > 50400) {
        Serial.println("ERR");
        return;
    }

    const timeval now = {static_cast<time_t>(epoch), 0};
    if (settimeofday(&now, nullptr) != 0) {
        Serial.println("ERR");
        return;
    }
    utcOffset = offset;
    if (settings.getInt("utc-offset", INT32_MIN) != utcOffset) settings.putInt("utc-offset", utcOffset);
    dateKnown = true;
    clockSet = true;
    lastMinute = -1;
    Serial.println("OK");
}

void readTimeCommand() {
    static char line[120];
    static size_t length = 0;
    static bool overflow = false;

    while (Serial.available()) {
        const char byte = Serial.read();
        if (byte == '\n') {
            line[length] = '\0';
            if (overflow) {
                Serial.println("ERR");
            } else if (length != 0) {
                applyTimeCommand(line);
            }
            length = 0;
            overflow = false;
        } else if (byte != '\r') {
            if (length < sizeof(line) - 1) {
                line[length++] = byte;
            } else {
                overflow = true;
            }
        }
    }
}

}  // namespace

void setup() {
    uartSetDebug(nullptr);
    esp_log_level_set("*", ESP_LOG_NONE);
    auto config = M5.config();
    M5.begin(config);
    M5.Speaker.setVolume(96);
    M5.Display.setRotation(0);
    uiFlowPartition = customSettingsPartition() ?
        esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, "factory") : nullptr;
    settings.begin("stick-config", false, customSettingsPartition());
    WiFi.persistent(false);
    // The SDK requires Wi-Fi modem sleep while the Bluetooth controller is enabled.
    WiFi.setSleep(true);
    wifiEnabled = settings.getBool("wifi-enabled", true);
    nightMode = settings.getBool("night", false);
    autoBlank = settings.getBool("auto-blank", false);
    powerSaver = settings.getBool("power-save", false);
    weatherOffline = settings.getBool("weather-off", false);
    favorites = settings.getString("favorites");
    finishIrFileEdit();
    alarmEnabled = settings.getBool("alarm-on", false);
    const unsigned alarmTime = settings.getUInt("alarm-time", 420) % 1440;
    alarmHour = alarmTime / 60;
    alarmMinute = alarmTime % 60;
    utcOffset = settings.getInt("utc-offset", 10800);
    aiApiKey = settings.getString("ai-api-key", "");
    wifiName = settings.getString("wifi-ssid");
    wifiPassword = settings.getString("wifi-password");
    WifiProfile profile{};
    if (settings.getBytesLength("wifi-profiles") == sizeof(wifiProfiles) &&
        settings.getBytes("wifi-profiles", wifiProfiles, sizeof(wifiProfiles)) == sizeof(wifiProfiles) &&
        validWifiProfile(wifiProfiles[0])) {
        size_t count = 0;
        while (count < wifiProfileLimit && validWifiProfile(wifiProfiles[count])) ++count;
        for (size_t i = count; i < wifiProfileLimit; ++i) wifiProfiles[i] = {};
        wifiName = wifiProfiles[0].ssid;
        wifiPassword = wifiProfiles[0].password;
    } else if (settings.getBytesLength("wifi-profile") == sizeof(profile) &&
        settings.getBytes("wifi-profile", &profile, sizeof(profile)) == sizeof(profile) &&
        validWifiProfile(profile)) {
        wifiName = profile.ssid;
        wifiPassword = profile.password;
    }
    if (!validWifiProfile(wifiProfiles[0])) {
        for (auto& saved : wifiProfiles) saved = {};
        if (!wifiName.isEmpty() && wifiName.length() <= 32 && wifiPassword.length() <= 63) {
            wifiName.toCharArray(wifiProfiles[0].ssid, sizeof(wifiProfiles[0].ssid));
            wifiPassword.toCharArray(wifiProfiles[0].password, sizeof(wifiProfiles[0].password));
        }
    }
    weather::begin();
    wifiTransfer::setWifiHandlers(wifiJoinRemote, wifiRemoteInfo);
    applyPowerSaver();
    lastInput = millis();

    screen.setColorDepth(16);
    screen.createSprite(screenWidth, screenHeight);
    updateBattery();
    drawMenu();
    Serial.setRxBufferSize(8192);
    Serial.begin(115200);
    startWifi();
    if (uiFlowPartition) {
        esp_ota_img_states_t state;
        if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
            state == ESP_OTA_IMG_PENDING_VERIFY) {
            esp_ota_mark_app_valid_cancel_rollback();
        }
    }
}

void loop() {
    M5.update();
    bluetoothAi::poll();
    readTimeCommand();
    wifiTransfer::poll();
    pollWifi();

    if (view == View::GeometryDash) updateGeometryDash();
    else if (view == View::FlappyBird) updateFlappyBird();
    else if (view == View::Snake) updateSnake();
    else if (view == View::Calculator) updateCalculator();

    const uint32_t now = millis();
    static uint32_t lastDraw = 0;
    if (wifiSynced.exchange(false)) {
        clockSet = dateKnown = true;
        lastMinute = -1;
    }
    pollWeather(now);
    saveIdleWifi(now);

    if (timerRunning && static_cast<int32_t>(now - timerDeadline) >= 0) {
        timerRunning = false;
        ring();
    }
    if (clockSet && alarmEnabled) {
        const time_t minute = (time(nullptr) + utcOffset) / 60;
        if (minute != lastAlarm && minute % 1440 == alarmHour * 60 + alarmMinute) {
            lastAlarm = minute;
            ring();
        }
    }
    bool redraw = now - lastBatteryPoll >= (powerSaver ? 15000u : batteryPollMs) && updateBattery();
    const bool connected = WiFi.status() == WL_CONNECTED;
    if (connected != wifiConnected) {
        wifiConnected = connected;
        redraw = true;
    }
    if (bluetoothAi::takeUpdate(aiText)) {
        aiOffset = aiNext = 0;
        aiRequest = AiRequest::Idle;
        redraw = redraw || view == View::Ai;
    } else if (aiRequest == AiRequest::Waiting) {
        if (!bluetoothAi::connected()) aiRequest = AiRequest::Disconnected;
        else if (now - aiSentAt >= 90000) aiRequest = AiRequest::TimedOut;
        redraw = redraw || (view == View::Ai && aiRequest != AiRequest::Waiting);
    }
    const bool wake = M5.BtnA.wasPressed() || M5.BtnB.wasPressed() || ringCount;
    static bool suppressClick = false;
    if (wake) {
        lastInput = now;
        if (blanked) {
            blanked = false;
            for (auto& line : marqueeLines) line = {};
            M5.Display.wakeup();
            brightness();
            suppressClick = !ringCount;
            redraw = true;
        } else if (ringCount && (M5.BtnA.wasPressed() || M5.BtnB.wasPressed())) {
            ringCount = 0;
            M5.Speaker.stop();
            suppressClick = true;
        }
    } else if ((autoBlank || powerSaver) && !blanked && view != View::IrCapture &&
               !sequenceRunning && now - lastInput >= (powerSaver ? 8000u : 30000u)) {
        blanked = true;
        M5.Display.sleep();
    }
    updateSound();

    bool select = M5.BtnA.wasClicked();
    bool next = M5.BtnB.wasClicked();
    if (suppressClick && (M5.BtnA.wasReleased() || M5.BtnB.wasReleased())) {
        suppressClick = select = next = false;
    }
    if (M5.BtnA.wasHold() && !suppressClick && view != View::Menu) {
        if (isTextEditor(view)) {
            if (editorText.isEmpty()) closeTextEditor();
            else eraseEditorCharacter();
        }
        else if (view == View::IrDelete) changeView(View::IrManage);
        else if (view == View::IrButtons || view == View::IrManage) changeView(View::IrFiles);
        else if (view == View::IrFiles) changeView(filesBack);
        else if (view == View::IrCapture || view == View::IrFavorites || view == View::IrBle) changeView(View::Ir);
        else if (view == View::IrWifi) changeView(irWifiBack);
        else if (view == View::WifiSaved) changeView(View::Wifi);
        else if (view == View::Wifi) changeView(wifiBack);
        else if (view == View::Display || view == View::Power || view == View::SetTime) changeView(View::Settings);
        else changeView(View::Menu);
        redraw = true;
    } else if (M5.BtnB.wasHold() && isTextEditor(view) && !suppressClick) {
        const size_t groups = view == View::WifiPassword || view == View::IrRename ? 5 : sizeof(editorKeys) / sizeof(*editorKeys);
        editorGroup = (editorGroup + 1) % groups;
        editorIndex = 0;
        redraw = true;
    } else if (M5.BtnB.wasHold() && view == View::IrFiles && !irFile.isEmpty() && !suppressClick) {
        changeView(View::IrManage);
        redraw = true;
    } else if (M5.BtnB.wasHold() && view == View::Weather && !suppressClick) {
        weatherOffline = !weatherOffline;
        settings.putBool("weather-off", weatherOffline);
        weatherWaitingForWifi = false;
        status = "";
        if (!weatherOffline) requestWeather();
        redraw = true;
    } else if (M5.BtnB.wasHold() && view == View::Wifi && !suppressClick) {
        changeView(View::WifiSaved);
        redraw = true;
    } else if (M5.BtnB.wasHold() && view == View::IrButtons && !sequenceRunning && irButton < irButtons && !suppressClick) {
        toggleFavorite(irFile, irButton);
        redraw = true;
    } else if (view == View::Menu) {
        if (next) { menuIndex = (menuIndex + 1) % menuCount(); redraw = true; }
        if (select) { changeView(menu[menuIndex].view); redraw = true; }
    } else if (view == View::Clock) {
        if (select) { changeView(View::Menu); redraw = true; }
    } else {
        updateTools(select, next);
        redraw = redraw || select || next;
    }

    if (view == View::Mic && status.isEmpty() && !M5.Mic.isRecording()) {
        if (micPending) {
            int peak = 0;
            for (const int16_t sample : micSamples) peak = max(peak, abs(static_cast<int>(sample)));
            micLevel = min(100, peak * 100 / 32767);
        }
        micPending = M5.Mic.record(micSamples, sizeof(micSamples) / sizeof(*micSamples), 16000, false);
    }

    if (blanked) {
        delay(powerSaver ? 35 : 20);
        return;
    }

    redraw = redraw || (marqueeCount && now - marqueeFrameTime >= (powerSaver ? 125u : 65u));

    if (view == View::Menu) {
        if (redraw) {
            drawMenu();
        }
    } else if (view == View::Clock && clockSet) {
        const time_t local = time(nullptr) + utcOffset;
        const time_t minute = local / 60;
        if (redraw || minute != lastMinute) {
            tm fields;
            gmtime_r(&local, &fields);
            drawClock(&fields);
            lastMinute = minute;
        }
    } else if (view == View::Clock && redraw) {
        drawClock(nullptr);
    } else if (view != View::Clock && (redraw || now - lastDraw >= (powerSaver ? 850u : 300u))) {
        drawTool();
        lastDraw = now;
    }
    delay(20);
}
