#include "hacker.h"
#include <Arduino.h>
#include <M5Unified.h>
#include <esp_random.h>

namespace hacker {
namespace {

constexpr int W = 135, H = 240;
constexpr int COLS = 15, ROWS = 20;
constexpr int CW = 9, CH = 12;
constexpr uint32_t COL_BG = 0x020A04;
constexpr uint32_t COL_GREEN = 0x39FF6A;
constexpr uint32_t COL_DIM = 0x1E7A38;
constexpr uint32_t COL_WHITE = 0xD8FFE4;
constexpr uint32_t COL_AMBER = 0xFFB36B;
constexpr uint32_t COL_RED = 0xFF6B6B;

const char GLYPHS[] = "0123456789ABCDEF$#@%&*+=<>/\\|{}[]()~^";
constexpr size_t GLYPH_COUNT = sizeof(GLYPHS) - 1;

M5Canvas cv(&M5.Display);
bool ready = false;
uint32_t started = 0;

struct Column {
    int y = 0;          // head row
    int speed = 1;      // cells per tick-ish
    uint32_t next = 0;  // next advance time
    char trail[12] = {};
};
Column cols[COLS];

const char* LOG_LINES[] = {
    "ESTABLISHING UPLINK .......... OK",
    "NODE 10.66.6.7 ............... ONLINE",
    "SPOOFING MAC ADDRESS ......... OK",
    "BYPASSING FIREWALL ........... OK",
    "CRACKING WPA HANDSHAKE ....... OK",
    "INJECTING PAYLOAD ............ OK",
    "ESCALATING PRIVILEGES ........ ROOT",
    "DECRYPTING VAULT ............. OK",
    "WIPING LOGS .................. OK",
    "PERSISTING BACKDOOR .......... OK",
};
constexpr size_t LOG_COUNT = sizeof(LOG_LINES) / sizeof(*LOG_LINES);
constexpr uint32_t LOG_MS = 420;
constexpr uint32_t PHASE1_MS = 3200;
constexpr uint32_t PHASE2_MS = PHASE1_MS + LOG_COUNT * LOG_MS + 900;

void reset() {
    started = millis();
    for (int i = 0; i < COLS; ++i) {
        cols[i].y = -random(0, ROWS * 2);
        cols[i].speed = 1 + random(0, 3);
        cols[i].next = started + random(0, 400);
        memset(cols[i].trail, ' ', sizeof(cols[i].trail));
    }
}

char glyph() { return GLYPHS[esp_random() % GLYPH_COUNT]; }

void drawRain(uint32_t now) {
    cv.fillScreen(COL_BG);
    cv.setFont(&fonts::Font2);
    cv.setTextSize(1);
    cv.setTextDatum(top_left);
    for (int c = 0; c < COLS; ++c) {
        Column& col = cols[c];
        if (now >= col.next) {
            col.next = now + 60 + random(0, 90);
            memmove(col.trail + 1, col.trail, sizeof(col.trail) - 1);
            col.trail[0] = glyph();
            col.y += col.speed;
            if (col.y > ROWS + (int)sizeof(col.trail)) {
                col.y = -random(0, ROWS);
                memset(col.trail, ' ', sizeof(col.trail));
            }
        }
        const int x = c * CW + 1;
        for (int t = 0; t < (int)sizeof(col.trail); ++t) {
            const int ry = col.y - t;
            if (ry < 0 || ry >= ROWS) continue;
            cv.setTextColor(t == 0 ? COL_WHITE : (t < 3 ? COL_GREEN : COL_DIM));
            char s[2] = { col.trail[t], 0 };
            cv.drawString(s, x, ry * CH + 2);
        }
    }
    cv.setTextColor(COL_GREEN);
    cv.drawString("> root@sticks3:~$ ./breach.sh --target mainframe", 4, H - 16);
}

void drawLog(uint32_t now) {
    cv.fillScreen(COL_BG);
    cv.setFont(&fonts::Font2);
    cv.setTextSize(1);
    cv.setTextDatum(top_left);
    const uint32_t t = now - started - PHASE1_MS;
    size_t shown = t / LOG_MS + 1;
    if (shown > LOG_COUNT) shown = LOG_COUNT;
    for (size_t i = 0; i < shown; ++i) {
        const uint32_t lineT = t - i * LOG_MS;
        const bool fresh = lineT < 120;
        cv.setTextColor(i == shown - 1 && fresh ? COL_WHITE : COL_GREEN);
        cv.drawString(LOG_LINES[i], 4, 24 + i * 14);
    }
    const int barY = 24 + LOG_COUNT * 14 + 8;
    cv.drawRect(4, barY, W - 8, 10, COL_DIM);
    const int pt = (int)t - (int)(LOG_COUNT * LOG_MS);
    const int pct = constrain(pt * 100 / 900, 0, 100);
    const int fill = (W - 10) * pct / 100;
    if (fill > 0) cv.fillRect(5, barY + 1, fill, 8, pct >= 100 ? COL_GREEN : COL_AMBER);
    char pctBuf[8];
    snprintf(pctBuf, sizeof(pctBuf), "%d%%", max(0, pct));
    cv.setTextColor(COL_AMBER);
    cv.drawString(pctBuf, W - 4 - cv.textWidth(pctBuf), barY + 12);
}

void drawDone(uint32_t now) {
    cv.fillScreen(COL_BG);
    const bool blink = (now / 500) % 2 == 0;
    cv.setFont(&fonts::FreeSansBold12pt7b);
    cv.setTextSize(1);
    cv.setTextDatum(middle_center);
    cv.setTextColor(COL_GREEN);
    cv.drawString("ACCESS GRANTED", W / 2, 84);
    cv.setFont(&fonts::Font2);
    cv.setTextSize(1);
    cv.setTextDatum(top_left);
    cv.setTextColor(COL_DIM);
    cv.drawString("uid=0(root) gid=0(root)", 10, 116);
    cv.drawString("welcome back, operator.", 10, 130);
    cv.setTextColor(COL_AMBER);
    char buf[48];
    snprintf(buf, sizeof(buf), "session: %08lX", (unsigned long)(esp_random() & 0xFFFFFFFF));
    cv.drawString(buf, 10, 148);
    if (blink) {
        cv.setTextColor(COL_WHITE);
        cv.drawString("> _", 10, 176);
    }
    cv.setTextColor(COL_DIM);
    cv.setTextDatum(middle_center);
    cv.drawString("B: exit   M5: restart", W / 2, H - 14);
}

}  // namespace

void begin() {
    if (!ready) {
        cv.createSprite(W, H);
        ready = true;
    }
    reset();
}

bool frame() {
    if (!ready) begin();
    const uint32_t now = millis();
    if (M5.BtnB.wasPressed()) return true;
    if (M5.BtnA.wasPressed()) { reset(); return false; }
    if (now - started < PHASE1_MS) drawRain(now);
    else if (now - started < PHASE2_MS) drawLog(now);
    else drawDone(now);
    cv.pushSprite(0, 0);
    return false;
}

}  // namespace hacker
