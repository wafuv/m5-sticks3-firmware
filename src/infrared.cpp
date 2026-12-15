#include "infrared.h"
#include "device_layout.h"

#include <LittleFS.h>
#include <Preferences.h>
#include <driver/gpio.h>
#include <driver/pcnt.h>
#include <driver/rmt.h>
#include <freertos/ringbuf.h>
#include <memory>
#include <mutex>

namespace infrared {
namespace {

constexpr auto rx = RMT_CHANNEL_4;
constexpr auto tx = RMT_CHANNEL_0;
constexpr auto receiverPin = GPIO_NUM_42;
constexpr auto receiverCounter = PCNT_UNIT_0;
constexpr size_t maxPulses = 1024;
constexpr uint16_t captureGapUs = 20000;
constexpr uint32_t maxSignalUs = 500000;
constexpr uint32_t captureFrequency = 38000;
constexpr char header[] = "Filetype: IR signals file";

struct Signal {
    uint32_t frequency = 0;
    float duty = 0;
    size_t count = 0;
    uint16_t pulses[maxPulses];
};

RingbufHandle_t receiveBuffer = nullptr;
size_t capturePeakPulses = 0;
bool receiverCounterReady = false;
bool transmitterReady = false;
bool mounted = false;
std::recursive_mutex fileMutex;

bool storage() {
    std::lock_guard<std::recursive_mutex> lock(fileMutex);
    if (mounted) {
        return true;
    }
    Preferences settings;
    if (!settings.begin("stick-tools", false, customSettingsPartition())) {
        return false;
    }
    mounted = LittleFS.begin(!settings.getBool("ir-formatted", false), "/littlefs", 10, "irfs");
    if (mounted) {
        settings.putBool("ir-formatted", true);
        LittleFS.mkdir("/ir");
        LittleFS.remove("/ir.pending");
    }
    return mounted;
}

bool validName(const String& name) {
    if (name.length() < 4 || name.length() > maxFileStemLength + 3 || !name.endsWith(".ir")) {
        return false;
    }
    for (size_t i = 0; i + 3 < name.length(); ++i) {
        const char c = name[i];
        if (!isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') {
            return false;
        }
    }
    return true;
}

String pathFor(const String& name) {
    return String("/ir/") + name;
}

bool encodeParsed(const String& protocol, uint32_t address, uint32_t command, Signal& signal) {
    uint32_t bits;
    bool samsung = false;
    if (protocol == "NEC" && address <= 255 && command <= 255) {
        bits = address | ((address ^ 255) << 8) | (command << 16) | ((command ^ 255) << 24);
    } else if (protocol == "NECext" && address <= 65535 && command <= 65535) {
        bits = address | (command << 16);
    } else if (protocol == "Samsung32" && address <= 255 && command <= 255) {
        samsung = true;
        bits = address | (address << 8) | (command << 16) | ((command ^ 255) << 24);
    } else {
        return false;
    }
    signal.frequency = 38000;
    signal.duty = 0.33f;
    signal.pulses[signal.count++] = samsung ? 4500 : 9000;
    signal.pulses[signal.count++] = 4500;
    for (unsigned bit = 0; bit < 32; ++bit) {
        signal.pulses[signal.count++] = 560;
        signal.pulses[signal.count++] = (bits & (1UL << bit)) ? 1690 : 560;
    }
    signal.pulses[signal.count++] = 560;
    return true;
}

bool hexPayload(const String& field, uint32_t& result) {
    unsigned values[4];
    char extra;
    if (sscanf(field.c_str(), "%2x %2x %2x %2x %c", &values[0], &values[1], &values[2], &values[3], &extra) != 4) {
        return false;
    }
    result = values[0] | (values[1] << 8) | (values[2] << 16) | (values[3] << 24);
    return true;
}

bool readSignal(const char* data, Signal& signal) {
    bool hasHeader = false;
    bool raw = false;
    bool version = false;
    bool parsed = false;
    String protocol;
    uint32_t address = 0, command = 0;
    bool hasAddress = false, hasCommand = false;
    size_t entries = 0;
    const char* cursor = data;

    while (*cursor) {
        const char* newline = strchr(cursor, '\n');
        const char* end = newline ? newline : cursor + strlen(cursor);
        const char* contentEnd = end;
        while (contentEnd > cursor && isspace(static_cast<unsigned char>(contentEnd[-1]))) {
            --contentEnd;
        }
        const size_t size = contentEnd - cursor;
        if (size == strlen(header) && strncmp(cursor, header, size) == 0) {
            hasHeader = true;
        } else if (size == 10 && strncmp(cursor, "Version: 1", size) == 0) {
            version = true;
        } else if (size > 6 && strncmp(cursor, "name: ", 6) == 0) {
            ++entries;
        } else if (size == 9 && strncmp(cursor, "type: raw", size) == 0) {
            raw = true;
        } else if (size == 12 && strncmp(cursor, "type: parsed", size) == 0) {
            parsed = true;
        } else if (size > 10 && strncmp(cursor, "protocol: ", 10) == 0) {
            protocol = String(cursor + 10).substring(0, size - 10);
        } else if (size > 9 && strncmp(cursor, "address: ", 9) == 0) {
            hasAddress = hexPayload(String(cursor + 9).substring(0, size - 9), address);
        } else if (size > 9 && strncmp(cursor, "command: ", 9) == 0) {
            hasCommand = hexPayload(String(cursor + 9).substring(0, size - 9), command);
        } else if (size > 11 && strncmp(cursor, "frequency: ", 11) == 0) {
            char* next;
            const auto frequency = strtoul(cursor + 11, &next, 10);
            if (next != contentEnd || frequency < 20000 || frequency > 100000) {
                return false;
            }
            signal.frequency = frequency;
        } else if (size > 12 && strncmp(cursor, "duty_cycle: ", 12) == 0) {
            char* next;
            const float duty = strtof(cursor + 12, &next);
            if (next != contentEnd || !(duty > 0 && duty <= 0.5f)) {
                return false;
            }
            signal.duty = duty;
        } else if (size > 6 && strncmp(cursor, "data: ", 6) == 0) {
            if (signal.count != 0) {
                return false;
            }
            const char* pulse = cursor + 6;
            uint32_t total = 0;
            while (pulse < contentEnd) {
                char* next;
                const auto duration = strtoul(pulse, &next, 10);
                if (next == pulse || next > contentEnd || duration == 0 || duration > 32767 ||
                    signal.count == maxPulses || (total += duration) > maxSignalUs) {
                    return false;
                }
                signal.pulses[signal.count++] = duration;
                pulse = next;
            }
        }
        cursor = newline ? newline + 1 : end;
    }
    if (!hasHeader || !version || entries != 1 || raw == parsed) return false;
    if (parsed) return signal.count == 0 && hasAddress && hasCommand && encodeParsed(protocol, address, command, signal);
    return signal.frequency && signal.duty && signal.count >= 3;
}

int nextButton(const String& text, int start) {
    const int line = text.indexOf("\nname: ", start);
    return line < 0 ? -1 : line + 1;
}

int findButton(const String& text, size_t index) {
    int start = nextButton(text, 0);
    while (start >= 0 && index-- > 0) start = nextButton(text, start);
    return start;
}

bool readButton(const String& text, int start, Signal& signal) {
    if (start < 0) return false;
    const int end = nextButton(text, start);
    String block = String(header) + "\nVersion: 1\n";
    block += text.substring(start, end < 0 ? text.length() : end);
    return readSignal(block.c_str(), signal);
}

bool saveFile(const String& name, const char* data, size_t length) {
    std::lock_guard<std::recursive_mutex> lock(fileMutex);
    if (!validName(name) || !storage() || LittleFS.exists(pathFor(name))) {
        return false;
    }
    auto file = LittleFS.open("/ir.pending", FILE_WRITE);
    const bool written = file && file.write(reinterpret_cast<const uint8_t*>(data), length) == length;
    file.close();
    if (written && LittleFS.rename("/ir.pending", pathFor(name))) {
        return true;
    }
    LittleFS.remove("/ir.pending");
    return false;
}

String saveCapture(const Signal& signal) {
    std::lock_guard<std::recursive_mutex> lock(fileMutex);
    if (!storage()) {
        return "Storage error";
    }
    char name[16];
    for (unsigned index = 1; index <= 999; ++index) {
        snprintf(name, sizeof(name), "remote%03u.ir", index);
        if (LittleFS.exists(pathFor(name))) {
            continue;
        }
        String text = String(header) + "\nVersion: 1\n#\nname: Recorded\ntype: raw\nfrequency: 38000\nduty_cycle: 0.33\ndata:";
        for (size_t i = 0; i < signal.count; ++i) {
            text += ' ';
            text += signal.pulses[i];
        }
        text += '\n';
        return saveFile(name, text.c_str(), text.length()) ? String(name) : String("Save failed");
    }
    return "Storage full";
}

}  // namespace

bool startCapture() {
    if (!receiveBuffer) {
        rmt_config_t config = RMT_DEFAULT_CONFIG_RX(receiverPin, rx);
        config.clk_div = 80;
        config.mem_block_num = 4;
        config.rx_config.filter_ticks_thresh = 80;
        config.rx_config.idle_threshold = captureGapUs;
        if (rmt_config(&config) != ESP_OK || rmt_driver_install(rx, 4096, 0) != ESP_OK) {
            return false;
        }
        rmt_get_ringbuf_handle(rx, &receiveBuffer);
        if (!receiveBuffer) {
            rmt_driver_uninstall(rx);
            return false;
        }
        // Count input edges for diagnosis while RMT records pulse timings.
        pcnt_config_t counter{};
        counter.pulse_gpio_num = receiverPin;
        counter.ctrl_gpio_num = PCNT_PIN_NOT_USED;
        counter.neg_mode = PCNT_COUNT_INC;
        counter.pos_mode = PCNT_COUNT_DIS;
        counter.counter_h_lim = INT16_MAX;
        counter.counter_l_lim = INT16_MIN;
        counter.unit = receiverCounter;
        counter.channel = PCNT_CHANNEL_0;
        receiverCounterReady = pcnt_unit_config(&counter) == ESP_OK &&
                               pcnt_set_filter_value(receiverCounter, 80) == ESP_OK &&
                               pcnt_filter_enable(receiverCounter) == ESP_OK;
    }
    if (gpio_set_pull_mode(receiverPin, GPIO_PULLUP_ONLY) != ESP_OK) return false;
    if (!gpio_get_level(receiverPin)) {
        const uint32_t started = millis();
        while (!gpio_get_level(receiverPin) && millis() - started < 500) delay(5);
    }
    size_t bytes;
    while (auto* discarded = xRingbufferReceive(receiveBuffer, &bytes, 0)) {
        vRingbufferReturnItem(receiveBuffer, discarded);
    }
    capturePeakPulses = 0;
    if (rmt_rx_start(rx, true) != ESP_OK) return false;
    if (receiverCounterReady) {
        pcnt_counter_clear(receiverCounter);
        pcnt_counter_resume(receiverCounter);
    }
    return true;
}

void stopCapture() {
    if (receiverCounterReady) pcnt_counter_pause(receiverCounter);
    if (receiveBuffer) {
        rmt_rx_stop(rx);
    }
}

String captureResult() {
    if (!receiveBuffer) {
        return String();
    }
    size_t bytes;
    auto* items = static_cast<rmt_item32_t*>(xRingbufferReceive(receiveBuffer, &bytes, 0));
    if (!items) {
        return String();
    }
    Signal signal;
    signal.frequency = captureFrequency;
    signal.duty = 0.33f;
    bool mark = false;
    bool tooLong = false;
    bool endOfSignal = false;
    uint32_t total = 0;
    const size_t count = bytes / sizeof(*items);
    for (size_t i = 0; i < count && !endOfSignal; ++i) {
        const unsigned durations[] = {items[i].duration0, items[i].duration1};
        const bool levels[] = {items[i].level0 != 0, items[i].level1 != 0};
        for (int j = 0; j < 2; ++j) {
            if (durations[j] == 0 || durations[j] >= captureGapUs) {
                endOfSignal = true;
                break;
            }
            if (signal.count == 0 && levels[j]) continue;
            const bool nextMark = !levels[j];
            total += durations[j];
            if (signal.count > 0 && nextMark == mark) {
                const auto duration = signal.pulses[signal.count - 1] + durations[j];
                if (duration > 32767) tooLong = true;
                else signal.pulses[signal.count - 1] = duration;
            } else if (signal.count < maxPulses) {
                signal.pulses[signal.count++] = durations[j];
            } else {
                tooLong = true;
            }
            mark = nextMark;
        }
    }
    vRingbufferReturnItem(receiveBuffer, items);
    capturePeakPulses = std::max(capturePeakPulses, signal.count);
    if (tooLong || total > maxSignalUs || signal.count < 5) {
        return String();
    }
    stopCapture();
    return saveCapture(signal);
}

size_t capturePulseCount() { return capturePeakPulses; }

int captureEdgeCount() {
    int16_t count = 0;
    return receiverCounterReady && pcnt_get_counter_value(receiverCounter, &count) == ESP_OK ? count : -1;
}

int receiverLevel() { return receiveBuffer ? gpio_get_level(receiverPin) : -1; }

String fileAt(size_t index) {
    std::lock_guard<std::recursive_mutex> lock(fileMutex);
    if (!storage()) {
        return String();
    }
    auto folder = LittleFS.open("/ir");
    for (auto file = folder.openNextFile(); file; file = folder.openNextFile()) {
        if (!file.isDirectory() && validName(file.name())) {
            if (index-- == 0) {
                return String(file.name());
            }
        }
    }
    return String();
}

String loadFile(const String& name) {
    std::lock_guard<std::recursive_mutex> lock(fileMutex);
    if (!validName(name) || !storage()) {
        return String();
    }
    auto file = LittleFS.open(pathFor(name));
    if (!file || file.size() > maxFileSize) {
        return String();
    }
    return file.readString();
}

bool fileExists(const String& name, bool& exists) {
    std::lock_guard<std::recursive_mutex> lock(fileMutex);
    if (!validName(name) || !storage()) return false;
    exists = LittleFS.exists(pathFor(name));
    return true;
}

FileEdit editFile(const String& name, const String& newName) {
    std::lock_guard<std::recursive_mutex> lock(fileMutex);
    if (!validName(name) || (!newName.isEmpty() && !validName(newName))) return FileEdit::InvalidName;
    if (!storage()) return FileEdit::StorageError;
    const String source = pathFor(name);
    if (!LittleFS.exists(source)) return FileEdit::Missing;
    if (name == newName) return FileEdit::Ok;
    if (newName.isEmpty()) return LittleFS.remove(source) ? FileEdit::Ok : FileEdit::StorageError;
    const String target = pathFor(newName);
    if (LittleFS.exists(target)) return FileEdit::NameInUse;
    return LittleFS.rename(source, target) ? FileEdit::Ok : FileEdit::StorageError;
}

bool importFile(const String& name, const String& data) {
    if ((!data.startsWith(header) && !data.startsWith("\xef\xbb\xbf" "Filetype: IR signals file")) || data.length() > maxFileSize ||
        (data.indexOf("\nVersion: 1\n") < 0 && data.indexOf("\nVersion: 1\r\n") < 0)) return false;
    std::unique_ptr<Signal> signal(new (std::nothrow) Signal);
    if (!signal) return false;
    size_t count = 0;
    for (int start = findButton(data, 0); start >= 0; start = nextButton(data, start)) {
        signal->frequency = 0;
        signal->duty = 0;
        signal->count = 0;
        if (++count > 128 || !readButton(data, start, *signal)) return false;
    }
    return count && saveFile(name, data.c_str(), data.length());
}

bool saveNote(const String& text) {
    std::lock_guard<std::recursive_mutex> lock(fileMutex);
    if (!storage() || text.length() > 4000) return false;
    auto file = LittleFS.open("/notes.txt", FILE_WRITE);
    if (!file) return false;
    file.print(text);
    file.close();
    return true;
}

String loadNote() {
    std::lock_guard<std::recursive_mutex> lock(fileMutex);
    if (!storage()) return String();
    auto file = LittleFS.open("/notes.txt", FILE_READ);
    if (!file) return String();
    String text = file.readString();
    file.close();
    return text;
}

size_t fsTotalBytes() {
    std::lock_guard<std::recursive_mutex> lock(fileMutex);
    return storage() ? LittleFS.totalBytes() : 0;
}

size_t fsUsedBytes() {
    std::lock_guard<std::recursive_mutex> lock(fileMutex);
    return storage() ? LittleFS.usedBytes() : 0;
}

String buttonAt(const String& name, size_t index) {
    const String text = loadFile(name);
    const int start = findButton(text, index);
    if (start < 0) return String();
    const int end = text.indexOf('\n', start);
    String label = text.substring(start + 6, end < 0 ? text.length() : end);
    label.trim();
    return label;
}

size_t buttonCount(const String& name) {
    const String text = loadFile(name);
    size_t count = 0;
    for (int start = findButton(text, 0); start >= 0; start = nextButton(text, start)) ++count;
    return count;
}

bool sendSignal(const Signal& signal) {
    if (!transmitterReady) {
        rmt_config_t config = RMT_DEFAULT_CONFIG_TX(GPIO_NUM_46, tx);
        config.clk_div = 80;
        config.tx_config.carrier_en = true;
        config.tx_config.carrier_freq_hz = captureFrequency;
        config.tx_config.carrier_duty_percent = 33;
        transmitterReady = rmt_config(&config) == ESP_OK && rmt_driver_install(tx, 0, 0) == ESP_OK;
    }
    const uint32_t period = 80000000 / signal.frequency;
    const uint32_t on = period * signal.duty;
    if (!transmitterReady || rmt_set_tx_carrier(tx, true, on, period - on, RMT_CARRIER_LEVEL_HIGH) != ESP_OK) {
        return false;
    }
    rmt_item32_t items[(maxPulses + 1) / 2]{};
    for (size_t i = 0; i < signal.count; i += 2) {
        auto& item = items[i / 2];
        item.level0 = 1;
        item.duration0 = signal.pulses[i];
        if (i + 1 < signal.count) {
            item.duration1 = signal.pulses[i + 1];
        }
    }
    return rmt_write_items(tx, items, (signal.count + 1) / 2, true) == ESP_OK;
}

bool sendFile(const String& name, size_t button) {
    const String text = loadFile(name);
    Signal signal;
    if (!readButton(text, findButton(text, button), signal)) {
        return false;
    }
    return sendSignal(signal);
}

bool sendParsed(const String& protocol, uint32_t address, uint32_t command) {
    Signal signal;
    if (!encodeParsed(protocol, address, command, signal)) {
        return false;
    }
    return sendSignal(signal);
}

void serialCommand(const char* command) {
    if (strcmp(command, "LIST") == 0) {
        for (size_t index = 0;; ++index) {
            const String name = fileAt(index);
            if (name.isEmpty()) {
                break;
            }
            Serial.println(name);
        }
        Serial.println("END");
        return;
    }

    char name[33];
    unsigned size;
    char extra;
    if (sscanf(command, "BUTTONS %32s %c", name, &extra) == 1 && validName(name)) {
        const String data = loadFile(name);
        if (data.isEmpty()) { Serial.println("ERR"); return; }
        for (int start = findButton(data, 0); start >= 0; start = nextButton(data, start)) {
            const int end = data.indexOf('\n', start);
            String label = data.substring(start + 6, end < 0 ? data.length() : end);
            label.trim();
            Serial.println("BUTTON " + label);
        }
        Serial.println("END");
        return;
    }
    if (sscanf(command, "PUT %32s %u %c", name, &size, &extra) == 2 &&
        validName(name) && size > 0 && size <= maxFileSize && storage() && !LittleFS.exists(pathFor(name))) {
        std::unique_ptr<char[]> data(new (std::nothrow) char[size + 1]);
        if (!data) {
            Serial.println("ERR");
            return;
        }
        Serial.println("READY");
        const size_t received = Serial.readBytes(data.get(), size);
        data[received] = '\0';
        const bool valid = received == size && !memchr(data.get(), '\0', size);
        Serial.println(valid && importFile(name, String(data.get())) ? "OK" : "ERR");
        return;
    }
    if (sscanf(command, "GET %32s %c", name, &extra) == 1 && validName(name) && storage()) {
        const String data = loadFile(name);
        if (!data.isEmpty()) {
            Serial.printf("DATA %u\n", static_cast<unsigned>(data.length()));
            Serial.write(reinterpret_cast<const uint8_t*>(data.c_str()), data.length());
            return;
        }
    }
    Serial.println("ERR");
}

}  // namespace infrared
