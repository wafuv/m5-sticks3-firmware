#include "games.h"

#include <M5Unified.h>
#include <Arduino.h>

namespace games {
namespace {

constexpr int W = 135, H = 240;
constexpr int FIELD_TOP = 36, FIELD_BOTTOM = 208;
constexpr uint32_t COL_BG = 0x141321;
constexpr uint32_t COL_LINE = 0x5C5569;
constexpr uint32_t COL_TEXT = 0xE2DBEE;
constexpr uint32_t COL_DIM = 0x8B84A0;
constexpr uint32_t COL_ACCENT = 0xCCBAFF;
constexpr uint32_t COL_GOOD = 0x7FB98A;
constexpr uint32_t COL_BAD = 0xFF9B9B;
constexpr uint32_t COL_WARN = 0xFFB36B;

M5Canvas cv(&M5.Display);
M5Canvas catCv(&M5.Display);
bool ready = false;
int current = -1;
uint32_t holdStart = 0;

struct State {
    int score = 0, best = 0, lives = 3, over = 0;
    uint32_t tick = 0;
    // geometry dash
    float px = 0, py = 0, vy = 0;
    int obsX = 0, obsY = 0, obsW = 0, obsH = 0, obsType = 0;
    bool passed = false;
    // flappy
    float by = 0, bv = 0;
    int pipeX = 0, gapY = 0;
    // snake
    int8_t sx[240] = {}, sy[240] = {};
    int slen = 0, sdir = 0, fx = 0, fy = 0;
    // breakout: ball bx/by2, paddle padX, bricks[rows][cols]
    float bx = 0, by2 = 0, bvx = 0, bvy = 0;
    int padX = 0, serveAt = 0;
    uint8_t bricks[4][9] = {};
    int bricksLeft = 0;
    // pong
    float ballX = 0, ballY = 0, pvx = 0, pvy = 0;
    int pyA = 0, pyB = 0, psA = 0, psB = 0;
    // catch
    int cupX = 0, itX = 0;
    float itY = 0;
    int itKind = 0, spawnAt = 0;
    // furry generator
    uint32_t fur = 0, ink = 0, blush = 0, bg = 0;
    int pattern = 0, eyes = 0, gear = 0, tilt = 0, serial = 0;
    String caption;
};
State s;

uint16_t c565(uint32_t rgb) {
    return ((rgb >> 19) & 0x1F) << 11 | ((rgb >> 10) & 0x3F) << 5 | ((rgb >> 3) & 0x1F);
}
uint16_t mix565(uint16_t a, uint16_t b, int t256) {
    const int r = ((a >> 11) & 31) * (256 - t256) / 256 + ((b >> 11) & 31) * t256 / 256;
    const int g = ((a >> 5) & 63) * (256 - t256) / 256 + ((b >> 5) & 63) * t256 / 256;
    const int bl = (a & 31) * (256 - t256) / 256 + (b & 31) * t256 / 256;
    return (r << 11) | (g << 5) | bl;
}
int rnd(int n) { return n > 0 ? random(0, n) : 0; }

void header(const char* name) {
    cv.fillScreen(COL_BG);
    cv.fillRect(0, 0, W, FIELD_TOP - 2, 0x1B1830);
    cv.drawFastHLine(0, FIELD_TOP - 2, W, COL_LINE);
    cv.setFont(&fonts::FreeSansBold12pt7b);
    cv.setTextSize(1);
    cv.setTextDatum(top_left);
    cv.setTextColor(COL_ACCENT);
    cv.setClipRect(4, 0, W - 30, FIELD_TOP - 2);
    cv.drawString(name, 6, 4);
    cv.clearClipRect();
    char buf[24];
    snprintf(buf, sizeof(buf), "%d", s.score);
    cv.setTextDatum(top_right);
    cv.setTextColor(COL_TEXT);
    cv.drawString(buf, W - 6, 4);
    cv.setTextDatum(top_left);
}

void footer(const char* hint) {
    cv.drawFastHLine(0, FIELD_BOTTOM + 4, W, COL_LINE);
    cv.setFont(&fonts::Font2);
    cv.setTextSize(1);
    cv.setTextDatum(bottom_center);
    cv.setTextColor(COL_DIM);
    cv.drawString(hint, W / 2, H - 3);
}

void gameOverPanel() {
    cv.fillRect(14, 84, W - 28, 74, 0x241F3D);
    cv.drawRoundRect(14, 84, W - 28, 74, 8, COL_LINE);
    cv.setFont(&fonts::FreeSansBold12pt7b);
    cv.setTextDatum(middle_center);
    cv.setTextColor(COL_BAD);
    cv.drawString("GAME OVER", W / 2, 102);
    cv.setFont(&fonts::Font2);
    cv.setTextColor(COL_TEXT);
    char buf[40];
    snprintf(buf, sizeof(buf), "Score %d   Best %d", s.score, s.best);
    cv.drawString(buf, W / 2, 124);
    cv.setTextColor(COL_DIM);
    cv.drawString("A: retry", W / 2, 144);
    cv.setTextDatum(top_left);
}

bool exitRequested(bool bothButtons) {
    if (bothButtons) {
        static uint32_t bothStart = 0;
        if (M5.BtnA.isPressed() && M5.BtnB.isPressed()) {
            if (!bothStart) bothStart = millis();
            if (millis() - bothStart > 800) { bothStart = 0; return true; }
        } else bothStart = 0;
        return false;
    }
    if (M5.BtnA.wasPressed()) holdStart = millis();
    if (M5.BtnA.isPressed() && holdStart && millis() - holdStart > 1100) return true;
    if (!M5.BtnA.isPressed()) holdStart = 0;
    return false;
}

// ---------------- Geometry Dash ----------------
void dashObstacle() {
    s.obsX = W + 20 + rnd(50);
    s.passed = false;
    s.obsType = rnd(3);
    if (s.obsType == 0) {
        s.obsW = 14 + rnd(14);
        s.obsH = 16 + rnd(26);
        s.obsY = FIELD_BOTTOM - s.obsH;
    } else if (s.obsType == 1) {
        s.obsW = 14 + rnd(12);
        s.obsH = 18 + rnd(30);
        s.obsY = FIELD_TOP + rnd(20);
    } else {
        s.obsW = 16;
        s.obsH = 18 + rnd(8);
        s.obsY = FIELD_BOTTOM - s.obsH;
    }
}
void dashStart() {
    s.score = 0; s.over = 0;
    s.px = 26; s.py = FIELD_BOTTOM - 14; s.vy = 0;
    s.obsX = W + 30; dashObstacle();
    s.tick = millis();
}
void dashUpdate() {
    const float speed = 2.0f + min(s.score * 0.10f, 2.4f);
    s.obsX -= speed;
    if (s.obsX < -30) dashObstacle();
    if (!s.passed && s.obsX + s.obsW < s.px) {
        s.passed = true;
        ++s.score;
        if (s.score > s.best) s.best = s.score;
    }
    s.vy += 0.42f;
    s.py += s.vy;
    if (s.py > FIELD_BOTTOM - 12) { s.py = FIELD_BOTTOM - 12; s.vy = 0; }
    if (s.py < FIELD_TOP + 4) { s.py = FIELD_TOP + 4; s.vy = 0; }
    if (s.px < s.obsX + s.obsW - 2 && s.px + 12 > s.obsX + 2 &&
        s.py < s.obsY + s.obsH - 1 && s.py + 12 > s.obsY + 1) s.over = 1;
}
void dashDraw() {
    header("Geometry Dash");
    for (int y = FIELD_TOP; y < FIELD_BOTTOM; y += 12) cv.drawFastHLine(0, y, W, 0x1E1A33);
    cv.drawFastHLine(0, FIELD_BOTTOM, W, COL_LINE);
    if (s.obsType == 2) {
        cv.fillTriangle(s.obsX, s.obsY + s.obsH, s.obsX + s.obsW / 2, s.obsY,
                        s.obsX + s.obsW, s.obsY + s.obsH, COL_WARN);
    } else {
        cv.fillRect(s.obsX, s.obsY, s.obsW, s.obsH, s.obsType == 0 ? COL_BAD : COL_WARN);
    }
    cv.fillRect(s.px, s.py, 12, 12, COL_ACCENT);
    cv.drawRect(s.px, s.py, 12, 12, 0xFFFFFF);
    footer("A: jump");
}

// ---------------- Flappy ----------------
void flappyStart() {
    s.score = 0; s.over = 0;
    s.by = 120; s.bv = 0;
    s.pipeX = W + 10;
    s.gapY = FIELD_TOP + 50 + rnd(FIELD_BOTTOM - FIELD_TOP - 110);
    s.tick = millis();
}
void flappyUpdate() {
    s.bv += 0.32f;
    s.by += s.bv;
    if (s.by < FIELD_TOP + 6) { s.by = FIELD_TOP + 6; s.bv = 0; }
    if (s.by > FIELD_BOTTOM - 10) { s.over = 1; return; }
    const float speed = 1.9f + min(s.score * 0.09f, 1.7f);
    s.pipeX -= speed;
    if (s.pipeX < -36) {
        s.pipeX = W + 5;
        s.gapY = FIELD_TOP + 46 + rnd(FIELD_BOTTOM - FIELD_TOP - 120);
        ++s.score;
        if (s.score > s.best) s.best = s.score;
    }
    if (s.pipeX < 40 && s.pipeX + 30 > 24 &&
        s.by + 8 > s.gapY && s.by + 2 < s.gapY + 44) s.over = 1;
}
void flappyDraw() {
    header("Flappy");
    const int gapB = s.gapY + 44;
    cv.fillRect(s.pipeX, FIELD_TOP, 30, s.gapY - FIELD_TOP, COL_GOOD);
    cv.fillRect(s.pipeX - 2, s.gapY - 4, 34, 6, COL_GOOD);
    cv.fillRect(s.pipeX, gapB, 30, FIELD_BOTTOM - gapB, COL_GOOD);
    cv.fillRect(s.pipeX - 2, gapB, 34, 6, COL_GOOD);
    const int y = s.by;
    cv.fillCircle(34, y + 5, 7, 0xFFE18C);
    cv.fillCircle(36, y + 3, 4, 0xFFF6D8);
    cv.fillCircle(37, y + 5, 1, COL_BG);
    cv.drawFastHLine(0, FIELD_BOTTOM, W, COL_LINE);
    footer("A: flap");
}

// ---------------- Snake ----------------
constexpr int CELL = 9;
constexpr int COLS = W / CELL;                    // 15
constexpr int ROWS = (FIELD_BOTTOM - FIELD_TOP) / CELL;  // 19
void snakePlace() {
    for (int t = 0; t < 80; ++t) {
        const int cx = rnd(COLS), cy = rnd(ROWS);
        bool freeCell = true;
        for (int i = 0; i < s.slen; ++i)
            if (s.sx[i] == cx && s.sy[i] == cy) { freeCell = false; break; }
        if (freeCell) { s.fx = cx; s.fy = cy; return; }
    }
    s.over = 1;
}
void snakeStart() {
    s.score = 0; s.over = 0;
    s.slen = 3; s.sdir = 1;
    for (int i = 0; i < s.slen; ++i) { s.sx[i] = 6 - i; s.sy[i] = 8; }
    snakePlace();
    s.tick = millis();
}
void snakeTurn(int delta) {
    const int dir = (s.sdir + delta + 4) % 4;
    if (dir != (s.sdir + 2) % 4) s.sdir = dir;
}
void snakeUpdate() {
    const uint32_t interval = max(70, 140 - s.score * 3);
    if (millis() - s.tick < interval) return;
    s.tick = millis();
    static const int8_t dx[4] = {0, 1, 0, -1};
    static const int8_t dy[4] = {-1, 0, 1, 0};
    const int nx = s.sx[0] + dx[s.sdir], ny = s.sy[0] + dy[s.sdir];
    if (nx < 0 || nx >= COLS || ny < 0 || ny >= ROWS) { s.over = 1; return; }
    const bool eat = nx == s.fx && ny == s.fy;
    const int check = eat ? s.slen : s.slen - 1;
    for (int i = 0; i < check; ++i)
        if (s.sx[i] == nx && s.sy[i] == ny) { s.over = 1; return; }
    for (int i = s.slen - 1; i > 0; --i) { s.sx[i] = s.sx[i - 1]; s.sy[i] = s.sy[i - 1]; }
    if (eat && s.slen < 230) ++s.slen;
    s.sx[0] = nx; s.sy[0] = ny;
    if (eat) {
        ++s.score;
        if (s.score > s.best) s.best = s.score;
        snakePlace();
    }
}
void snakeDraw() {
    header("Snake");
    cv.drawRect(0, FIELD_TOP, COLS * CELL, ROWS * CELL, COL_LINE);
    cv.fillRect(s.fx * CELL + 1, FIELD_TOP + s.fy * CELL + 1, CELL - 2, CELL - 2, COL_BAD);
    for (int i = s.slen - 1; i >= 0; --i)
        cv.fillRect(s.sx[i] * CELL + 1, FIELD_TOP + s.sy[i] * CELL + 1, CELL - 2, CELL - 2,
                    i == 0 ? COL_ACCENT : COL_GOOD);
    footer("A: left / B: right");
}

// ---------------- Breakout ----------------
constexpr int BRICK_W = 13, BRICK_H = 10, BRICK_GAP = 2;
void breakoutStart() {
    s.score = 0; s.lives = 3; s.over = 0; s.bricksLeft = 0;
    memset(s.bricks, 0, sizeof(s.bricks));
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 9; ++c) { s.bricks[r][c] = 1; ++s.bricksLeft; }
    s.padX = W / 2 - 14;
    s.serveAt = millis() + 600;
    s.tick = millis();
}
void breakoutServe() {
    const float a = (rnd(60) - 30) * 3.14159f / 180.0f;
    s.bvx = 1.5f * sinf(a);
    s.bvy = -1.8f;
    if (s.bvy > -1.1f) s.bvy = -1.1f;
}
void breakoutUpdate() {
    if (M5.BtnA.isPressed()) s.padX -= 2;
    if (M5.BtnB.isPressed()) s.padX += 2;
    s.padX = constrain(s.padX, 2, W - 30);
    if (millis() < s.serveAt) {
        s.bx = s.padX + 14; s.by2 = FIELD_BOTTOM - 16;
        return;
    }
    if (s.bvy == 0) breakoutServe();
    s.bx += s.bvx; s.by2 += s.bvy;
    if (s.bx < 4 || s.bx > W - 6) { s.bvx = -s.bvx; s.bx = constrain(s.bx, 4, W - 6); }
    if (s.by2 < FIELD_TOP + 4) { s.by2 = FIELD_TOP + 4; s.bvy = -s.bvy; }
    // paddle
    if (s.bvy > 0 && s.by2 + 4 > FIELD_BOTTOM - 14 && s.by2 < FIELD_BOTTOM - 6 &&
        s.bx > s.padX - 3 && s.bx < s.padX + 31) {
        s.by2 = FIELD_BOTTOM - 18;
        s.bvy = -fabsf(s.bvy) * 1.02f - 0.05f;
        s.bvx += (s.bx - (s.padX + 14)) * 0.06f;
        s.bvx = constrain(s.bvx, -2.6f, 2.6f);
    }
    // bricks
    const int top = FIELD_TOP + 8;
    if (s.bvy < 0) {
        const int c = (s.bx - 4) / (BRICK_W + BRICK_GAP);
        const int r = (s.by2 - top) / (BRICK_H + BRICK_GAP);
        if (r >= 0 && r < 4 && c >= 0 && c < 9 && s.bricks[r][c]) {
            s.bricks[r][c] = 0; --s.bricksLeft;
            s.bvy = -s.bvy;
            s.score += 10;
            if (s.score > s.best) s.best = s.score;
            if (!s.bricksLeft) { s.over = 2; return; }
        }
    }
    if (s.by2 > FIELD_BOTTOM + 6) {
        if (--s.lives <= 0) s.over = 1;
        else s.serveAt = millis() + 700;
    }
}
void breakoutDraw() {
    header("Breakout");
    const int top = FIELD_TOP + 8;
    static const uint32_t rowCol[4] = {COL_BAD, COL_WARN, COL_ACCENT, COL_GOOD};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 9; ++c)
            if (s.bricks[r][c])
                cv.fillRect(4 + c * (BRICK_W + BRICK_GAP), top + r * (BRICK_H + BRICK_GAP),
                            BRICK_W, BRICK_H, rowCol[r]);
    cv.fillRect(s.padX, FIELD_BOTTOM - 14, 28, 6, COL_ACCENT);
    if (millis() >= s.serveAt) cv.fillCircle(s.bx, s.by2, 3, COL_TEXT);
    else {
        cv.setFont(&fonts::Font2);
        cv.setTextDatum(middle_center);
        cv.setTextColor(COL_DIM);
        cv.drawString("serve...", W / 2, FIELD_BOTTOM - 40);
        cv.setTextDatum(top_left);
    }
    char buf[16];
    snprintf(buf, sizeof(buf), "x%d", s.lives);
    cv.setFont(&fonts::Font2);
    cv.setTextDatum(top_right);
    cv.setTextColor(COL_BAD);
    cv.drawString(buf, W - 20, FIELD_TOP + 2);
    cv.setTextDatum(top_left);
    footer("hold A/B: move");
}

// ---------------- Pong ----------------
constexpr int PADDLE_H = 26;
void pongServe(int dir) {
    const float a = (rnd(50) - 25) * 3.14159f / 180.0f;
    s.pvx = 1.7f * cosf(a) * dir;
    s.pvy = 1.7f * sinf(a);
    if (fabsf(s.pvx) < 0.7f) s.pvx = 0.7f * dir;
}
void pongStart() {
    s.score = 0; s.psA = 0; s.psB = 0; s.over = 0;
    s.ballX = W / 2; s.ballY = (FIELD_TOP + FIELD_BOTTOM) / 2;
    s.pyA = 90; s.pyB = 90;
    pongServe(random(0, 2) ? 1 : -1);
    s.tick = millis();
}
void pongUpdate() {
    if (M5.BtnA.isPressed()) s.pyA -= 2;
    if (M5.BtnB.isPressed()) s.pyA += 2;
    s.pyA = constrain(s.pyA, FIELD_TOP, FIELD_BOTTOM - PADDLE_H);
    // AI tracks ball with capped speed
    const int target = constrain(s.ballY - PADDLE_H / 2, FIELD_TOP, FIELD_BOTTOM - PADDLE_H);
    const int diff = target - s.pyB;
    s.pyB += constrain(diff, -1, 1) * (diff > 8 || diff < -8 ? 2 : 1);
    s.pyB = constrain(s.pyB, FIELD_TOP, FIELD_BOTTOM - PADDLE_H);

    s.ballX += s.pvx; s.ballY += s.pvy;
    if (s.ballY < FIELD_TOP + 3 || s.ballY > FIELD_BOTTOM - 3) {
        s.ballY = constrain(s.ballY, FIELD_TOP + 3, FIELD_BOTTOM - 3);
        s.pvy = -s.pvy;
    }
    // player paddle (left)
    if (s.pvx < 0 && s.ballX < 16 && s.ballX > 8 &&
        s.ballY > s.pyA - 3 && s.ballY < s.pyA + PADDLE_H + 3) {
        s.pvx = -s.pvx * 1.04f;
        s.pvy += (s.ballY - (s.pyA + PADDLE_H / 2)) * 0.05f;
        s.pvx = constrain(s.pvx, -2.8f, -0.8f);
        s.pvy = constrain(s.pvy, -2.4f, 2.4f);
    }
    // AI paddle (right)
    if (s.pvx > 0 && s.ballX > W - 20 && s.ballX < W - 12 &&
        s.ballY > s.pyB - 3 && s.ballY < s.pyB + PADDLE_H + 3) {
        s.pvx = -s.pvx * 1.04f;
        s.pvy += (s.ballY - (s.pyB + PADDLE_H / 2)) * 0.05f;
        s.pvx = constrain(s.pvx, 0.8f, 2.8f);
        s.pvy = constrain(s.pvy, -2.4f, 2.4f);
    }
    if (s.ballX < -6) {
        ++s.psB; s.score = s.psA;
        if (s.psB >= 5) { s.over = 1; return; }
        pongServe(1);
        s.ballX = W / 2; s.ballY = (FIELD_TOP + FIELD_BOTTOM) / 2;
    } else if (s.ballX > W + 6) {
        ++s.psA; s.score = s.psA;
        if (s.psA >= 5) { s.over = 1; return; }
        pongServe(-1);
        s.ballX = W / 2; s.ballY = (FIELD_TOP + FIELD_BOTTOM) / 2;
    }
}
void pongDraw() {
    header("Pong");
    cv.drawFastVLine(W / 2, FIELD_TOP, FIELD_BOTTOM - FIELD_TOP, COL_LINE);
    cv.fillRect(6, s.pyA, 5, PADDLE_H, COL_ACCENT);
    cv.fillRect(W - 11, s.pyB, 5, PADDLE_H, COL_BAD);
    cv.fillCircle(s.ballX, s.ballY, 3, COL_TEXT);
    char buf[16];
    snprintf(buf, sizeof(buf), "%d : %d", s.psA, s.psB);
    cv.setFont(&fonts::Font2);
    cv.setTextDatum(top_center);
    cv.setTextColor(COL_DIM);
    cv.drawString(buf, W / 2, FIELD_TOP + 16);
    cv.setTextDatum(top_left);
    footer("hold A: up / B: down");
}

// ---------------- Catch ----------------
void catchSpawn() {
    s.itX = 10 + rnd(W - 20);
    s.itY = FIELD_TOP + 4;
    s.itKind = rnd(10) < 8 ? 0 : 1;   // 80% gift, 20% bomb
    s.spawnAt = millis() + 350 + rnd(700);
}
void catchStart() {
    s.score = 0; s.lives = 3; s.over = 0;
    s.cupX = W / 2 - 12;
    catchSpawn();
    s.tick = millis();
}
void catchUpdate() {
    if (M5.BtnA.isPressed()) s.cupX -= 2;
    if (M5.BtnB.isPressed()) s.cupX += 2;
    s.cupX = constrain(s.cupX, 2, W - 28);
    if (millis() >= s.spawnAt) {
        s.itY += 1 + min(s.score / 8, 3) * 0.4f;
        if (s.itY > FIELD_BOTTOM - 12) {
            if (s.itKind == 0) { --s.lives; }   // missed gift
            catchSpawn();
            if (s.lives <= 0) { s.over = 1; return; }
        }
        if (s.itX > s.cupX - 4 && s.itX < s.cupX + 28 && s.itY > FIELD_BOTTOM - 22 && s.itY < FIELD_BOTTOM - 4) {
            if (s.itKind == 0) {
                ++s.score;
                if (s.score > s.best) s.best = s.score;
            } else {
                s.lives -= 2;
                if (s.lives <= 0) { s.over = 1; return; }
            }
            catchSpawn();
        }
    }
}
void catchDraw() {
    header("Catch");
    // basket
    cv.drawFastHLine(s.cupX, FIELD_BOTTOM - 14, 26, COL_LINE);
    cv.fillRect(s.cupX, FIELD_BOTTOM - 12, 26, 3, COL_ACCENT);
    cv.fillRect(s.cupX + 2, FIELD_BOTTOM - 9, 3, 8, COL_ACCENT);
    cv.fillRect(s.cupX + 21, FIELD_BOTTOM - 9, 3, 8, COL_ACCENT);
    // item
    if (s.itKind == 0) cv.fillCircle(s.itX, s.itY, 4, 0xFF8AC2);
    else {
        cv.fillCircle(s.itX, s.itY, 4, COL_BAD);
        cv.fillCircle(s.itX - 2, s.itY - 2, 1, 0xFFFFFF);
        cv.fillCircle(s.itX + 2, s.itY + 2, 1, 0xFFFFFF);
    }
    char buf[12];
    snprintf(buf, sizeof(buf), "%d", s.lives);
    cv.setFont(&fonts::Font2);
    cv.setTextDatum(top_right);
    cv.setTextColor(COL_BAD);
    cv.drawString(buf, W - 20, FIELD_TOP + 2);
    cv.setTextDatum(top_left);
    footer("hold A: left / B: right");
}

// ---------------- Furry generator ----------------
struct Preset { uint32_t fur, ink, blush, bg; int pattern, eyes, gear, tilt; };
const Preset presets[] = {
    {0xF9F9F9, 0x161225, 0xFF466D, 0xD9CBFF, 0, 0, 2, 0},   // classic
    {0xB8C5FF, 0x221939, 0xD5458F, 0x2A285C, 2, 1, 3, -8},   // night
    {0xFFDFEC, 0x54213F, 0xE93E75, 0xFFC0D9, 1, 2, 1, 0},     // berry
    {0xE4FFEF, 0x133838, 0xF44A79, 0x9FEDD0, 0, 0, 0, 8},     // mint
};
const char* captions[] = {"", "кот.exe", "мяу.exe", "furry.exe", "good cat", "кот на максималках"};

void furryRandomize() {
    const Preset& p = presets[rnd(4)];
    s.fur = c565(p.fur); s.ink = c565(p.ink); s.blush = c565(p.blush); s.bg = c565(p.bg);
    s.pattern = rnd(4) == 3 ? 3 : p.pattern;      // sometimes transparent
    if (s.pattern == 0 && rnd(2)) s.pattern = rnd(2) ? 0 : 2;
    s.eyes = rnd(3);
    s.gear = rnd(4);
    s.tilt = (rnd(3) - 1) * 8;
    s.caption = captions[rnd(6)];
    ++s.serial;
}
void furryStart() {
    s.score = 0; s.over = 0;
    s.serial = 0;
    furryRandomize();
    s.tick = millis();
}

void star4(int cx, int cy, int r, uint16_t color, M5Canvas& c) {
    c.drawLine(cx - r, cy, cx + r, cy, color);
    c.drawLine(cx, cy - r, cx, cy + r, color);
    c.fillCircle(cx, cy, max(1, r / 3), color);
}
void heart(int cx, int cy, int r, uint16_t color, M5Canvas& c) {
    c.fillCircle(cx - r / 2, cy - r / 3, r / 2, color);
    c.fillCircle(cx + r / 2, cy - r / 3, r / 2, color);
    c.fillTriangle(cx - r, cy, cx + r, cy, cx, cy + r, color);
}

void drawCat(uint16_t fur, uint16_t ink, uint16_t blush, int eyes, int gear, M5Canvas& c) {
    // canvas is 120x120, cat centered ~ (60,62)
    const uint16_t innerEar = mix565(fur, 0xFFFFFF, 90);
    // tail
    for (int i = 0; i < 8; ++i)
        c.fillCircle(88 + i / 3, 88 - i * 3, 6 - i / 4, fur);
    // body
    c.fillEllipse(60, 76, 30, 34, fur);
    // head
    c.fillCircle(60, 42, 24, fur);
    // ears
    c.fillTriangle(40, 30, 32, 6, 54, 22, fur);
    c.fillTriangle(80, 30, 88, 6, 66, 22, fur);
    c.fillTriangle(41, 27, 36, 13, 50, 22, innerEar);
    c.fillTriangle(79, 27, 84, 13, 70, 22, innerEar);
    // outline accents
    c.drawCircle(60, 42, 24, ink);
    // eyes
    if (eyes == 0) {  // classic
        c.fillCircle(51, 40, 3, ink);
        c.fillCircle(69, 40, 3, ink);
        c.fillCircle(52, 39, 1, 0xFFFFFF);
        c.fillCircle(70, 39, 1, 0xFFFFFF);
    } else if (eyes == 1) {  // wink
        c.drawCircle(51, 40, 4, ink);
        c.drawLine(65, 40, 73, 40, ink);
    } else {  // love
        heart(51, 40, 7, blush, c);
        heart(69, 40, 7, blush, c);
    }
    // blush cheeks
    c.fillEllipse(44, 50, 5, 3, blush);
    c.fillEllipse(76, 50, 5, 3, blush);
    // nose + mouth
    c.fillTriangle(58, 48, 62, 48, 60, 51, ink);
    c.drawLine(60, 51, 60, 54, ink);
    c.drawLine(60, 54, 55, 57, ink);
    c.drawLine(60, 54, 65, 57, ink);
    // whiskers
    for (int i = -1; i <= 1; ++i) {
        c.drawLine(38, 48 + i * 4, 24, 46 + i * 5, ink);
        c.drawLine(82, 48 + i * 4, 96, 46 + i * 5, ink);
    }
    // gear
    if (gear == 1) {  // bow on right ear
        c.fillTriangle(74, 20, 62, 14, 72, 28, blush);
        c.fillTriangle(74, 20, 84, 12, 78, 30, blush);
        c.fillCircle(74, 21, 3, c565(0xFFFFFF));
    } else if (gear == 2) {  // glasses
        c.drawCircle(51, 40, 8, ink);
        c.drawCircle(69, 40, 8, ink);
        c.drawLine(59, 40, 61, 40, ink);
        c.drawLine(43, 38, 36, 34, ink);
        c.drawLine(77, 38, 84, 34, ink);
    } else if (gear == 3) {  // sparkles
        star4(30, 22, 6, 0xFFE27C, c);
        star4(92, 16, 7, 0xFFE27C, c);
        star4(96, 60, 4, 0xFFE27C, c);
    }
}

void furryDraw() {
    cv.fillScreen(s.bg);
    // background pattern
    if (s.pattern == 0 || s.pattern == 2) {  // dots / stars
        const uint16_t dot = mix565(s.bg, 0xFFFFFF, 70);
        for (int y = 12; y < H; y += 20)
            for (int x = 12; x < W; x += 20) {
                if (s.pattern == 0) cv.fillCircle(x, y, 1, dot);
                else if ((x + y) % 40 == 24) star4(x, y, 3, dot, cv);
            }
    } else if (s.pattern == 1) {  // solid overlay band
        cv.fillRect(0, 0, W, 8, mix565(s.bg, s.ink, 24));
    }
    // cat sprite (tilt approximated by horizontal shift)
    catCv.fillScreen(s.bg);
    drawCat(s.fur, s.ink, s.blush, s.eyes, s.gear, catCv);
    cv.pushImage(W / 2 - 60 + s.tilt, 56, 120, 120, catCv.getBuffer(), true);
    // header-ish labels
    cv.setFont(&fonts::Font2);
    cv.setTextSize(1);
    cv.setTextDatum(top_left);
    cv.setTextColor(s.ink);
    char buf[32];
    snprintf(buf, sizeof(buf), "cat #%02d", s.serial);
    cv.drawString(buf, 6, 4);
    cv.setTextDatum(top_right);
    cv.drawString("FURRY", W - 6, 4);
    cv.setTextDatum(top_left);
    if (!s.caption.isEmpty()) {
        cv.setFont(&fonts::FreeSansBold12pt7b);
        cv.setTextDatum(bottom_center);
        cv.drawString(s.caption, W / 2, H - 4);
        cv.setTextDatum(top_left);
    }
    footer("A: new cat");
}

// ---------------- dispatch ----------------
void inputDash() {
    if (s.over) { if (M5.BtnA.wasClicked()) dashStart(); }
    else if (M5.BtnA.wasClicked() && (s.py >= FIELD_BOTTOM - 13 || s.vy > 0)) s.vy = -6.4f;
}
void inputFlappy() {
    if (s.over) { if (M5.BtnA.wasClicked()) flappyStart(); }
    else if (M5.BtnA.wasClicked()) {
        static uint32_t lastFlap = 0;
        if (millis() - lastFlap > 90) { s.bv = -4.6f; lastFlap = millis(); }
    }
}
void inputSnake() {
    if (s.over) { if (M5.BtnA.wasClicked()) snakeStart(); }
    else {
        if (M5.BtnA.wasClicked()) snakeTurn(-1);
        if (M5.BtnB.wasClicked()) snakeTurn(1);
    }
}
void inputBreakout() {
    if (s.over) { if (M5.BtnA.wasClicked()) breakoutStart(); }
    else if (millis() < s.serveAt && M5.BtnA.wasClicked()) s.serveAt = millis();
}
void inputPong() {
    if (s.over) { if (M5.BtnA.wasClicked()) pongStart(); }
}
void inputCatch() {
    if (s.over) { if (M5.BtnA.wasClicked()) catchStart(); }
}
void inputFurry() {
    if (M5.BtnA.wasClicked()) furryRandomize();
}

struct Entry { const char* name; const char* hint; bool isFurry; bool bothExit;
               void (*start)(); void (*update)(); void (*draw)(); void (*input)(); };
const Entry entries[] = {
    {"Geometry Dash", "A: jump", false, false, dashStart, dashUpdate, dashDraw, inputDash},
    {"Flappy", "A: flap", false, false, flappyStart, flappyUpdate, flappyDraw, inputFlappy},
    {"Snake", "A: left / B: right", false, false, snakeStart, snakeUpdate, snakeDraw, inputSnake},
    {"Breakout", "hold A/B: move", false, true, breakoutStart, breakoutUpdate, breakoutDraw, inputBreakout},
    {"Pong", "hold A: up / B: down", false, true, pongStart, pongUpdate, pongDraw, inputPong},
    {"Catch", "hold A: left / B: right", false, true, catchStart, catchUpdate, catchDraw, inputCatch},
    {"Furry Generator", "A: new cat", true, false, furryStart, nullptr, furryDraw, inputFurry},
};

}  // namespace

void begin() {
    if (!ready) {
        cv.createSprite(W, H);
        catCv.createSprite(120, 120);
        catCv.setColorDepth(16);
        ready = true;
    }
}

int count() { return sizeof(entries) / sizeof(*entries); }
const char* title(int index) { return entries[index].name; }
const char* hint(int index) { return entries[index].hint; }
bool furry(int index) { return entries[index].isFurry; }

void start(int index) {
    if (!ready) begin();
    current = index;
    entries[index].start();
}

bool frame() {
    if (current < 0 || !ready) return true;
    const Entry& e = entries[current];
    if (exitRequested(e.bothExit)) return true;
    if (e.input) e.input();
    if (e.update && !s.over) e.update();
    e.draw();
    if (s.over) gameOverPanel();
    cv.pushSprite(0, 0);
    return false;
}

}  // namespace games
