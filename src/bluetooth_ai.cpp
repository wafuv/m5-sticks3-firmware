#include "bluetooth_ai.h"
#include "infrared.h"

#include <BLEDevice.h>
#include <BLESecurity.h>
#include <atomic>
#include <esp_bt.h>
#include <esp_bt_main.h>
#include <freertos/queue.h>
#include <mutex>

namespace bluetoothAi {
namespace {

constexpr char serviceId[] = "423a17d0-4098-49f4-9c19-f301c6928d71";
constexpr char textId[] = "423a17d1-4098-49f4-9c19-f301c6928d71";
constexpr char fileId[] = "423a17d2-4098-49f4-9c19-f301c6928d71";
constexpr char questionId[] = "423a17d3-4098-49f4-9c19-f301c6928d71";
constexpr size_t maxBytes = 1200;
struct Message {
    char text[maxBytes + 1];
};

QueueHandle_t messages = nullptr;
BLEAdvertising* advertising = nullptr;
enum class Startup { Idle, Starting, Ready, Failed };
std::atomic<Startup> startup{Startup::Idle};
std::atomic<int> errorCode{ESP_OK};
uint32_t startupStarted = 0;
bool visible = false, advertisingActive = false;
std::atomic_bool phoneConnected{false};
std::atomic_bool connectionChanged{false};
std::mutex questionMutex;
String question;
size_t questionCursor = 0;

class QuestionReader : public BLECharacteristicCallbacks {
    void onRead(BLECharacteristic* characteristic) override {
        uint8_t bytes[20];
        size_t length = 1;
        {
            std::lock_guard<std::mutex> lock(questionMutex);
            if (question.isEmpty()) {
                bytes[0] = 'I';
            } else if (questionCursor == question.length()) {
                bytes[0] = 'E';
                question = "";
                questionCursor = 0;
            } else {
                bytes[0] = questionCursor == 0 ? 'S' : 'D';
                const size_t count = std::min<size_t>(sizeof(bytes) - 1, question.length() - questionCursor);
                memcpy(bytes + 1, question.c_str() + questionCursor, count);
                questionCursor += count;
                length += count;
            }
        }
        characteristic->setValue(bytes, length);
    }
};

class Receiver : public BLECharacteristicCallbacks {
    Message message{};
    size_t position = 0;

    void onWrite(BLECharacteristic* characteristic) override {
        const auto packet = characteristic->getValue();
        if (packet.empty()) {
            return;
        }
        if (packet[0] == 'S') {
            position = 0;
        } else if (packet[0] != 'D' && packet[0] != 'E') {
            return;
        }
        const auto count = packet.size() - 1;
        if (count > maxBytes - position) {
            position = 0;
            return;
        }
        memcpy(message.text + position, packet.data() + 1, count);
        position += count;
        if (packet[0] == 'E') {
            message.text[position] = '\0';
            xQueueOverwrite(messages, &message);
            position = 0;
        }
    }
};

class Connection : public BLEServerCallbacks {
    void onConnect(BLEServer*) override {
        phoneConnected = true;
        connectionChanged = true;
    }

    void onDisconnect(BLEServer*) override {
        phoneConnected = false;
        {
            std::lock_guard<std::mutex> lock(questionMutex);
            question = "";
            questionCursor = 0;
        }
        connectionChanged = true;
    }
};

class FileTransfer : public BLECharacteristicCallbacks {
    String filename, incoming, outgoing;
    size_t cursor = 0;
    char result = 'E';
    bool ready = false;
    std::atomic<char> job{0};

    void onWrite(BLECharacteristic* characteristic) override {
        // While a job is pending, the main loop owns the file buffers.
        if (job.load()) return;
        const auto packet = characteristic->getValue();
        if (packet.empty()) return;
        const auto size = packet.size() - 1;
        const char* data = packet.data() + 1;
        switch (packet[0]) {
            case 'S':
                filename = incoming = outgoing = "";
                cursor = 0;
                result = 'E';
                ready = true;
                break;
            case 'N':
                ready = ready && filename.length() + size <= 32 && !memchr(data, 0, size) && filename.concat(data, size);
                break;
            case 'D':
                ready = ready && incoming.length() + size <= infrared::maxFileSize &&
                        !memchr(data, 0, size) && incoming.concat(data, size);
                break;
            case 'E':
            case 'G':
            case 'L':
                if (ready) {
                    outgoing = "";
                    cursor = 0;
                    ready = false;
                    job.store(packet[0]);
                } else {
                    result = 'X';
                }
                break;
            default:
                result = 'X';
                ready = false;
        }
    }

    void onRead(BLECharacteristic* characteristic) override {
        uint8_t bytes[20];
        size_t length = 1;
        bytes[0] = 'P';
        if (!job.load()) {
            bytes[0] = result;
            if (cursor < outgoing.length()) {
                const size_t count = std::min<size_t>(sizeof(bytes) - 1, outgoing.length() - cursor);
                bytes[0] = 'D';
                memcpy(bytes + 1, outgoing.c_str() + cursor, count);
                cursor += count;
                length += count;
            }
        }
        characteristic->setValue(bytes, length);
    }

public:
    void poll() {
        const char command = job.load();
        if (!command) return;

        switch (command) {
            case 'E':
                result = infrared::importFile(filename, incoming) ? 'K' : 'X';
                break;
            case 'G':
                outgoing = infrared::loadFile(filename);
                result = outgoing.isEmpty() ? 'X' : 'E';
                break;
            case 'L':
                for (size_t i = 0; outgoing.length() < infrared::maxFileSize - 35; ++i) {
                    const String name = infrared::fileAt(i);
                    if (name.isEmpty() || !outgoing.concat(name + '\n')) break;
                }
                result = 'E';
                break;
        }
        incoming = "";
        job.store(0);
    }
};

FileTransfer transfer;

esp_err_t enableBluetooth() {
    // Arduino's btStart waits indefinitely if controller initialization fails.
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
        esp_bt_controller_config_t config = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
        const auto result = esp_bt_controller_init(&config);
        if (result != ESP_OK) return result;
    }
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED) {
        const auto result = esp_bt_controller_enable(ESP_BT_MODE_BLE);
        if (result != ESP_OK) return result;
    }
    if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_UNINITIALIZED) {
        const auto result = esp_bluedroid_init();
        if (result != ESP_OK) return result;
    }
    if (esp_bluedroid_get_status() != ESP_BLUEDROID_STATUS_ENABLED) return esp_bluedroid_enable();
    return ESP_OK;
}

void initializeService(void*) {
    const auto result = enableBluetooth();
    if (result != ESP_OK) {
        errorCode = result;
        startup = Startup::Failed;
        vTaskDelete(nullptr);
        return;
    }

    BLEDevice::init("StickS3 AI");
    BLEDevice::setEncryptionLevel(ESP_BLE_SEC_ENCRYPT);
    static BLESecurity security;
    security.setAuthenticationMode(ESP_LE_AUTH_REQ_SC_BOND);
    security.setCapability(ESP_IO_CAP_NONE);
    security.setInitEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
    security.setRespEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
    auto* server = BLEDevice::createServer();
    static Connection connection;
    server->setCallbacks(&connection);
    auto* service = server->createService(serviceId);
    auto* text = service->createCharacteristic(textId, BLECharacteristic::PROPERTY_WRITE);
    text->setAccessPermissions(ESP_GATT_PERM_WRITE_ENCRYPTED);
    static Receiver receiver;
    text->setCallbacks(&receiver);
    auto* files = service->createCharacteristic(fileId, BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);
    files->setAccessPermissions(ESP_GATT_PERM_READ_ENCRYPTED | ESP_GATT_PERM_WRITE_ENCRYPTED);
    files->setCallbacks(&transfer);
    auto* prompts = service->createCharacteristic(questionId, BLECharacteristic::PROPERTY_READ);
    prompts->setAccessPermissions(ESP_GATT_PERM_READ_ENCRYPTED);
    static QuestionReader reader;
    prompts->setCallbacks(&reader);
    service->start();
    advertising = BLEDevice::getAdvertising();
    advertising->addServiceUUID(serviceId);
    advertising->setScanResponse(true);
    startup = Startup::Ready;
    vTaskDelete(nullptr);
}

}  // namespace

void start() {
    visible = true;
    if (startup != Startup::Idle) return;
    messages = xQueueCreate(1, sizeof(Message));
    if (messages) {
        startupStarted = millis();
        startup = Startup::Starting;
        if (xTaskCreate(initializeService, "ble-start", 6144, nullptr, 1, nullptr) == pdPASS) return;
        vQueueDelete(messages);
        messages = nullptr;
    }
    errorCode = ESP_ERR_NO_MEM;
    startup = Startup::Failed;
}

void poll() {
    if (startup != Startup::Ready) return;
    transfer.poll();
    if (connectionChanged.exchange(false)) advertisingActive = false;
    const bool shouldAdvertise = visible && !phoneConnected;
    if (shouldAdvertise && !advertisingActive) {
        advertising->start();
        advertisingActive = true;
    } else if (!shouldAdvertise && advertisingActive) {
        advertising->stop();
        advertisingActive = false;
    }
}

void stopAdvertising() { visible = false; }

bool connected() { return phoneConnected; }

const char* startupMessage() {
    switch (startup.load()) {
        case Startup::Idle:
        case Startup::Starting:
            return millis() - startupStarted >= 10000 ? "Bluetooth start timeout" : "Starting Bluetooth...";
        case Startup::Failed: return "Bluetooth start failed";
        case Startup::Ready: return nullptr;
    }
    return "Bluetooth unavailable";
}

int startupError() { return errorCode; }

bool sendQuestion(const String& text) {
    if (text.isEmpty() || text.length() > maxQuestionBytes) return false;
    std::lock_guard<std::mutex> lock(questionMutex);
    if (!phoneConnected || !question.isEmpty()) return false;
    question = text;
    questionCursor = 0;
    return !question.isEmpty();
}

bool takeUpdate(String& text) {
    Message message;
    if (!messages || xQueueReceive(messages, &message, 0) != pdTRUE) {
        return false;
    }
    text = message.text;
    return true;
}

}  // namespace bluetoothAi
