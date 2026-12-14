#include "wifi_transfer.h"
#include "infrared.h"
#include "weather.h"

#include <WebServer.h>
#include <WiFi.h>
#include <WiFiUdp.h>

namespace wifiTransfer {
namespace {
WebServer server(80);
WiFiUDP dnsServer;
bool running = false, hotspot = false, routes = false, dnsActive = false;
String sessionKey, uploadName, uploadData;
bool uploadValid = false, uploaded = false;
WifiJoinFn wifiJoinFn = nullptr;
WifiInfoFn wifiInfoFn = nullptr;

String lastSend = "Idle";

struct SendJob { String name; int button; };
SendJob sendJobs[4];
uint8_t sendHead = 0, sendTail = 0;
bool sendActive = false;
String sendName;
int sendButton = -1;
size_t sendIndex = 0, sendTotal = 0;
uint32_t sendNext = 0;

String parameter() { return String("?key=") + sessionKey; }

bool allowed() {
    return running && server.hasArg("key") && server.arg("key") == sessionKey;
}

bool authorize() {
    if (allowed()) return true;
    server.send(403, "text/plain", "Open the transfer address with the key shown on StickS3.");
    return false;
}

bool validRemoteName(const String& name) {
    if (name.length() < 4 || name.length() > 32 || !name.endsWith(".ir")) return false;
    for (size_t i = 0; i + 3 < name.length(); ++i) {
        const char c = name[i];
        if (!isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') return false;
    }
    return true;
}

bool enqueueSend(const String& name, int button) {
    if (!validRemoteName(name)) { lastSend = "Bad name"; return false; }
    if (button >= 0 && static_cast<size_t>(button) >= infrared::buttonCount(name)) {
        lastSend = "No such button";
        return false;
    }
    const uint8_t next = (sendTail + 1) & 3;
    if (next == sendHead) { lastSend = "Queue full"; return false; }
    sendJobs[sendTail] = {name, button};
    sendTail = next;
    lastSend = "Queued";
    return true;
}

void sendStep() {
    if (!sendActive) return;
    const int button = sendButton < 0 ? static_cast<int>(sendIndex) : sendButton;
    if (!infrared::sendFile(sendName, button)) {
        sendActive = false;
        lastSend = "Send error";
        return;
    }
    ++sendIndex;
    if (sendIndex >= sendTotal) {
        sendActive = false;
        lastSend = sendButton < 0 ? "Sent all" : "Sent";
        return;
    }
    sendNext = millis() + 250;
}

void startNextSend() {
    if (sendHead == sendTail) return;
    const SendJob job = sendJobs[sendHead];
    sendHead = (sendHead + 1) & 3;
    sendName = job.name;
    sendButton = job.button;
    sendIndex = 0;
    sendTotal = job.button < 0 ? infrared::buttonCount(job.name) : 1;
    if (!sendTotal) { lastSend = "Empty file"; startNextSend(); return; }
    sendActive = true;
    sendNext = millis();
}

String listing() {
    String result;
    for (size_t i = 0;; ++i) {
        const String name = infrared::fileAt(i);
        if (name.isEmpty()) return result;
        result += name + '\n';
    }
}

void pollDns() {
    if (!dnsActive) return;
    const int size = dnsServer.parsePacket();
    if (size <= 0 || size > 512) return;
    uint8_t buf[512];
    const int len = dnsServer.read(buf, sizeof(buf));
    if (len < 12) return;
    // Only answer plain queries (QR=0, no recursion desired handling needed).
    if (buf[2] != 0x01 || buf[3] != 0x00) return;
    // Find end of question section.
    size_t pos = 12;
    while (pos < static_cast<size_t>(len) && buf[pos] != 0) pos += buf[pos] + 1;
    pos += 5;  // null + qtype + qclass
    if (pos > static_cast<size_t>(len)) return;
    const uint16_t qdcount = (buf[4] << 8) | buf[5];
    if (qdcount != 1) return;

    const IPAddress ip = WiFi.softAPIP();
    uint8_t resp[512];
    memcpy(resp, buf, pos);                 // header + question echoed
    resp[2] = 0x81; resp[3] = 0x80;         // standard response, no error
    resp[6] = 0; resp[7] = 1;               // ancount = 1
    resp[8] = resp[9] = resp[10] = resp[11] = 0;
    const size_t ans = pos;
    resp[ans + 0] = 0xC0; resp[ans + 1] = 0x0C;  // pointer to qname
    resp[ans + 2] = 0; resp[ans + 3] = 1;        // A
    resp[ans + 4] = 0; resp[ans + 5] = 1;        // IN
    resp[ans + 6] = 0; resp[ans + 7] = 0;
    resp[ans + 8] = 0; resp[ans + 9] = 60;       // TTL 60s
    resp[ans + 10] = 0; resp[ans + 11] = 4;      // rdlength
    resp[ans + 12] = ip[0]; resp[ans + 13] = ip[1];
    resp[ans + 14] = ip[2]; resp[ans + 15] = ip[3];
    dnsServer.beginPacket(dnsServer.remoteIP(), dnsServer.remotePort());
    dnsServer.write(resp, ans + 16);
    dnsServer.endPacket();
}

String htmlEscape(const String& text) {
    String out;
    out.reserve(text.length());
    for (size_t i = 0; i < text.length(); ++i) {
        const char c = text[i];
        if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '&') out += "&amp;";
        else if (c == '"') out += "&quot;";
        else out += c;
    }
    return out;
}

String urlEncode(const String& text) {
    String out;
    out.reserve(text.length() * 3);
    for (size_t i = 0; i < text.length(); ++i) {
        const char c = text[i];
        if (isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.') out += c;
        else {
            char hex[4];
            snprintf(hex, sizeof(hex), "%%%02X", static_cast<unsigned char>(c));
            out += hex;
        }
    }
    return out;
}

String wifiSection() {
    if (!wifiJoinFn) return "";
    String page = "<h2>Wi-Fi network</h2>";
    if (wifiInfoFn) {
        const String info = wifiInfoFn();
        for (int start = 0; start >= 0;) {
            const int end = info.indexOf('\n', start);
            String line = info.substring(start, end < 0 ? info.length() : end);
            line.trim();
            start = end < 0 ? -1 : end + 1;
            if (line.startsWith("current=")) page += "<p>Current: <b>" + htmlEscape(line.substring(8)) + "</b></p>";
            else if (line.startsWith("saved=")) {
                const String ssid = line.substring(6);
                page += "<p>" + htmlEscape(ssid) + " <a class=send href='/wificonn" + parameter() +
                    "&amp;ssid=" + urlEncode(ssid) + "'>Connect</a></p>";
            }
        }
    }
    page += "<form method=post action='/wifijoin" + parameter() +
        "'><input name=ssid placeholder='Network name (SSID)' required maxlength=32>" +
        "<input name=pass type=password placeholder='Password (empty for open)' maxlength=63>" +
        "<button>Connect</button></form>";
    return page;
}

void setupRoutes() {
    server.on("/", HTTP_GET, [] {
        if (!authorize()) return;
        String page = "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
            "<title>StickS3 Remote</title><style>body{background:#161420;color:#eee8fa;font:17px system-ui;max-width:38rem;margin:2rem auto;padding:0 1rem}"
            "a{color:#d8baff} form,ul{background:#292339;padding:1rem;border-radius:16px} li{margin:.5rem 1rem}button{padding:.5rem 1rem}input{margin:.4rem}"
            ".send{display:inline-block;margin-left:.6rem;padding:.2rem .7rem;border-radius:8px;background:#4A3966;color:#dbc3ff;text-decoration:none;font-size:.85rem}"
            ".del{color:#ff9b9b}</style>"
            "<h1>StickS3 Remote</h1><p><a href='/status" + parameter() + "'>Status</a> &middot; last send: " + lastSend + "</p>"
            "<form method=post enctype=multipart/form-data action='/upload" + parameter() +
            "'><input aria-label='IR file' name=ir type=file accept='.ir' required><button>Upload</button></form><h2>Files</h2><ul>";
        for (size_t i = 0;; ++i) {
            const String name = infrared::fileAt(i);
            if (name.isEmpty()) break;
            page += "<li><a href='/file" + parameter() + "&amp;name=" + name + "'>" + name + "</a>"
                "<a class=send href='/send" + parameter() + "&amp;name=" + name + "'>Send all</a>"
                "<a class='send del' href='/delete" + parameter() + "&amp;name=" + name + "'>Del</a>";
            const size_t buttons = infrared::buttonCount(name);
            for (size_t b = 0; b < buttons; ++b) {
                const String label = infrared::buttonAt(name, b);
                page += "<div class=send style='display:block;margin:.2rem 0 .2rem 1rem'>"
                    "<a href='/send" + parameter() + "&amp;name=" + name + "&amp;button=" + String(b) +
                    "'>" + htmlEscape(label.isEmpty() ? String("Button ") + (b + 1) : label) + "</a></div>";
            }
            page += "</li>";
        }
        page += "</ul>";
        const String names = listing();
        if (!names.isEmpty()) {
            page += "<h2>Send file</h2><form method=get action='/send" + parameter() +
                "'><select name=name>";
            for (int start = 0; start >= 0;) {
                const int end = names.indexOf('\n', start);
                const String name = names.substring(start, end < 0 ? names.length() : end);
                start = end < 0 ? -1 : end + 1;
                if (!name.isEmpty()) page += "<option>" + htmlEscape(name) + "</option>";
            }
            page += "</select><button>Send</button></form>";
        }
        page += "<h2>Send IR code</h2><form method=get action='/sendraw" + parameter() +
            "'><select name=proto><option>NEC<option>NECext<option>Samsung32</select>" +
            "<input name=addr placeholder='Address' required size=8>" +
            "<input name=cmd placeholder='Command' required size=8>" +
            "<button>Transmit</button></form>" + wifiSection() +
            "<h2>Weather location</h2><form method=post action='/weather" + parameter() +
            "'><input name=city placeholder='City' required maxlength=35><input name=lat type=number step=any placeholder='Latitude' required>"
            "<input name=lon type=number step=any placeholder='Longitude' required><button>Save location</button></form>";
        server.send(200, "text/html; charset=utf-8", page);
    });
    server.on("/list", HTTP_GET, [] {
        if (authorize()) server.send(200, "text/plain", listing());
    });
    server.on("/status", HTTP_GET, [] {
        if (!authorize()) return;
        size_t count = 0;
        for (size_t i = 0;; ++i) if (infrared::fileAt(i).isEmpty()) break; else ++count;
        String out = "mode=" + String(hotspot ? "AP" : "STA") + "\nip=" + address() +
            "\nfiles=" + String(count) +
            "\nsend=" + lastSend + "\nactive=" + String(sendActive ? 1 : 0) +
            "\nqueue=" + String((sendTail - sendHead) & 3) + "\n";
        server.send(200, "text/plain", out);
    });
    server.on("/send", HTTP_GET, [] {
        if (!authorize()) return;
        const String name = server.arg("name");
        const String button = server.arg("button");
        int index = -1;
        if (!button.isEmpty()) {
            char* end = nullptr;
            index = strtol(button.c_str(), &end, 10);
            if (end == button.c_str() || *end) index = -2;
        }
        if (index == -2 || !enqueueSend(name, index)) {
            server.send(400, "text/plain", lastSend);
            return;
        }
        server.send(200, "text/plain", "OK " + lastSend);
    });
    server.on("/delete", HTTP_GET, [] {
        if (!authorize()) return;
        const String name = server.arg("name");
        const bool ok = validRemoteName(name) && infrared::editFile(name, "") == infrared::FileEdit::Ok;
        server.send(ok ? 200 : 400, "text/plain", ok ? "Deleted" : "Failed");
    });
    server.on("/file", HTTP_GET, [] {
        if (!authorize()) return;
        const String name = server.arg("name");
        const String data = infrared::loadFile(name);
        if (data.isEmpty()) { server.send(404); return; }
        server.sendHeader("Content-Disposition", "attachment; filename=\"" + name + '"');
        server.send(200, "application/octet-stream", data);
    });
    server.on("/upload", HTTP_POST, [] {
        if (!authorize()) return;
        if (uploaded) {
            server.sendHeader("Location", "/" + parameter());
            server.send(303);
        } else server.send(400, "text/plain", "Could not save this IR file. Check its name, size and protocol, or rename a duplicate.");
    }, [] {
        auto& payload = server.upload();
        if (payload.status == UPLOAD_FILE_START) {
            uploadData = "";
            uploaded = false;
            uploadValid = allowed();
            uploadName = payload.filename;
            for (size_t i = 0; i + 3 < uploadName.length(); ++i) {
                const char c = uploadName[i];
                if (!isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_' && c != '.') uploadName.setCharAt(i, '_');
            }
        } else if (payload.status == UPLOAD_FILE_WRITE && uploadValid) {
            uploadValid = uploadData.length() + payload.currentSize <= infrared::maxFileSize &&
                !memchr(payload.buf, '\0', payload.currentSize) &&
                uploadData.concat(reinterpret_cast<const char*>(payload.buf), payload.currentSize);
        } else if (payload.status == UPLOAD_FILE_END) {
            uploaded = uploadValid && infrared::importFile(uploadName, uploadData);
            uploadData = "";
        } else if (payload.status == UPLOAD_FILE_ABORTED) {
            uploadData = "";
            uploadValid = false;
        }
    });
    server.on("/sendraw", HTTP_GET, [] {
        if (!authorize()) return;
        const String proto = server.arg("proto");
        char* addrEnd;
        char* cmdEnd;
        const unsigned long addr = strtoul(server.arg("addr").c_str(), &addrEnd, 0);
        const unsigned long cmd = strtoul(server.arg("cmd").c_str(), &cmdEnd, 0);
        if (addrEnd == server.arg("addr").c_str() || *addrEnd || cmdEnd == server.arg("cmd").c_str() || *cmdEnd ||
            !infrared::sendParsed(proto, addr, cmd)) {
            server.send(400, "text/plain", "Bad IR code");
            return;
        }
        lastSend = "Raw " + proto;
        server.send(200, "text/plain", "OK " + lastSend);
    });
    server.on("/wificonn", HTTP_GET, [] {
        if (!authorize()) return;
        const String ssid = server.arg("ssid");
        const bool ok = wifiJoinFn && wifiJoinFn(ssid, "");
        server.send(ok ? 200 : 400, "text/plain", ok ? "Connecting" : "Join failed");
    });
    server.on("/wifijoin", HTTP_POST, [] {
        if (!authorize()) return;
        const String ssid = server.arg("ssid"), pass = server.arg("pass");
        const bool ok = wifiJoinFn && wifiJoinFn(ssid, pass);
        server.send(ok ? 200 : 400, "text/plain", ok ? "Connecting" : "Join failed - check name and password");
    });
    server.on("/weather", HTTP_POST, [] {
        if (!authorize()) return;
        const String lat = server.arg("lat"), lon = server.arg("lon");
        char* latEnd;
        char* lonEnd;
        const float latitude = strtof(lat.c_str(), &latEnd), longitude = strtof(lon.c_str(), &lonEnd);
        if (latEnd == lat.c_str() || *latEnd || lonEnd == lon.c_str() || *lonEnd ||
            !weather::configure(server.arg("city"), latitude, longitude)) { server.send(400); return; }
        server.sendHeader("Location", "/" + parameter());
        server.send(303);
    });
    server.onNotFound([] {
        if (hotspot) {
            server.sendHeader("Location", "http://" + address() + "/?key=" + sessionKey);
            server.send(302, "text/plain", "Opening StickS3 setup...");
        } else server.send(404, "text/plain", "Not found");
    });
}

void pollQueue() {
    if (!sendActive) {
        if (sendHead != sendTail) startNextSend();
        return;
    }
    if (static_cast<int32_t>(millis() - sendNext) >= 0) sendStep();
}
}

bool start() {
    if (running) return true;
    if (!routes) { setupRoutes(); routes = true; }
    sessionKey = String(10000000 + esp_random() % 90000000);
    hotspot = WiFi.status() != WL_CONNECTED;
    if (hotspot && (!WiFi.mode(WIFI_AP_STA) || !WiFi.softAP("StickS3-IR", sessionKey.c_str()))) {
        hotspot = false;
        return false;
    }
    server.begin();
    if (hotspot && !dnsActive) {
        dnsActive = dnsServer.begin(53);
    }
    running = true;
    return true;
}

bool stop() {
    if (!running) return false;
    server.stop();
    running = false;
    uploadValid = false;
    uploadData = "";
    sendActive = false;
    sendHead = sendTail = 0;
    if (hotspot) {
        WiFi.softAPdisconnect(true);
        if (dnsActive) { dnsServer.stop(); dnsActive = false; }
    }
    const bool wasHotspot = hotspot;
    hotspot = false;
    return wasHotspot;
}

void poll() {
    pollDns();
    if (running) { server.handleClient(); pollQueue(); }
}
String address() { return (hotspot ? WiFi.softAPIP() : WiFi.localIP()).toString(); }
String key() { return sessionKey; }
bool accessPoint() { return hotspot; }
void setWifiHandlers(WifiJoinFn join, WifiInfoFn info) {
    wifiJoinFn = join;
    wifiInfoFn = info;
}
}
