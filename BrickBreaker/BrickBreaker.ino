/*
  Brick Breaker for ESP32 + 1.3" 128x64 I2C OLED (SH1106)

  The module in use is the blue 4-pin "IIC ADDRESS SELECT 0x78 / 0x7A" board
  with an NFP1315-45AY panel. That is an SH1106 controller (not SSD1306) at
  7-bit I2C address 0x3C (0x78 >> 1). Moving the address resistor to the 0x7A
  pads makes it 0x3D.

  Default wiring (ESP32 DevKit):
    OLED VCC  -> 3V3          OLED GND -> GND
    OLED SCL  -> GPIO 22      OLED SDA -> GPIO 21
    LEFT  button -> GPIO 32 and GND (internal pull-up)
    RIGHT button -> GPIO 33 and GND (internal pull-up)
    Optional: potentiometer wiper -> GPIO 34 (ends to 3V3 / GND)
    Optional: passive buzzer      -> GPIO 25 and GND

  ONE_BUTTON mode (default): uses only the BOOT button on the ESP32 board,
  so you don't need to wire any buttons. (The board's EN button is the reset
  line, so a program can't read it.)
    Hold BOOT    -> paddle moves right
    Release BOOT -> paddle moves left
    Tap BOOT to start / launch the ball. Pause isn't available in this mode.
  Set ONE_BUTTON to 0 to use the two external buttons below instead.

  Controls (two-button mode):
    LEFT / RIGHT move the paddle (or turn the pot if USE_POT is 1).
    Press either button to launch the ball / start / continue.
    Hold both buttons for 1 second to pause / unpause.

  Library: U8g2 by olikraus (Arduino Library Manager: "U8g2").
*/

#include <Arduino.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <Preferences.h>
#include <math.h>

// ---------------------------------------------------------------- config ---
#define PIN_SDA        21
#define PIN_SCL        22
#define ONE_BUTTON     1      // 1 = play with the on-board BOOT button only
#define PIN_BOOT       0      // BOOT button on ESP32 DevKit boards
#define PIN_LEFT       32
#define PIN_RIGHT      33
#define PIN_POT        34
#define PIN_BUZZER     25     // set to -1 if you have no buzzer
#define USE_POT        0      // 1 = paddle follows the potentiometer
#define OLED_ADDR      0x3C   // 0x3D if the address resistor was moved
#define I2C_CLOCK      800000 // drop to 400000 if the screen glitches

// If your screen shows a 2-pixel garbage column on the edge or nothing at
// all, your module may really be an SSD1306: swap these two lines.
U8G2_SH1106_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE);
// U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE);

// ------------------------------------------------------------- geometry ---
static const int SCR_W = 128;
static const int SCR_H = 64;
static const int PLAY_TOP = 8;          // HUD is rows 0..6, line at 7

static const int COLS = 12;
static const int ROWS = 6;
static const int BRICK_W = 10;
static const int BRICK_H = 5;
static const int GRID_X = (SCR_W - COLS * BRICK_W) / 2;   // 4
static const int GRID_Y = 11;

static const int PADDLE_Y = 59;
static const int PADDLE_H = 3;
static const int PADDLE_W_NORMAL = 18;
static const int PADDLE_W_WIDE = 28;
static const float PADDLE_SPEED = 2.4f;

static const int BALL = 2;               // ball is BALL x BALL pixels
static const int MAX_BALLS = 3;
static const float BASE_SPEED = 1.15f;   // pixels per tick
static const float MAX_SPEED = 2.4f;
static const float MAX_ANGLE = 1.05f;    // ~60 degrees off vertical

static const int MAX_DROPS = 4;
static const uint32_t TICK_US = 16667;   // 60 Hz game logic
static const uint32_t WIDE_TICKS = 60 * 15;

// ---------------------------------------------------------------- levels ---
// '.' empty   '1' one hit   '2' two hits   '3' three hits   '#' unbreakable
static const char *const LEVELS[][ROWS] = {
  { "............",
    "111111111111",
    "111111111111",
    "111111111111",
    "111111111111",
    "............" },
  { "222222222222",
    "1..1..1..1..",
    "111111111111",
    "..1..1..1..1",
    "111111111111",
    "............" },
  { ".....22.....",
    "....2112....",
    "...211112...",
    "..21111112..",
    ".2111111112.",
    "############" },
  { "3.3.3..3.3.3",
    "222222222222",
    "1#1#1..1#1#1",
    "111111111111",
    "............",
    "##........##" },
  { "#2222222222#",
    "#1111111111#",
    "#1..3333..1#",
    "#1..3333..1#",
    "#1111111111#",
    "....####...." },
  { "3..3..3..3..",
    ".2..2..2..2.",
    "..1..1..1..1",
    "1..1..1..1..",
    ".2..2..2..2.",
    "..3..3..3..3" },
  { "333333333333",
    "2#2#2##2#2#2",
    "111111111111",
    "222222222222",
    "1#1#1..1#1#1",
    "333333333333" },
};
static const int NUM_LEVELS = sizeof(LEVELS) / sizeof(LEVELS[0]);

// ----------------------------------------------------------------- state ---
enum State { ST_TITLE, ST_SERVE, ST_PLAY, ST_CLEAR, ST_OVER, ST_PAUSE };
enum DropKind { DROP_WIDE, DROP_MULTI, DROP_LIFE, DROP_SLOW, DROP_KINDS };

struct Ball { float x, y, vx, vy; bool alive; };
struct Drop { float x, y; uint8_t kind; bool alive; };

static uint8_t bricks[ROWS][COLS];   // remaining hits, 9 = unbreakable
static int bricksLeft;
static Ball balls[MAX_BALLS];
static Drop drops[MAX_DROPS];
static float paddleX;
static int paddleW = PADDLE_W_NORMAL;
static uint32_t wideTicks;
static float ballSpeed;
static int level, lives;
static uint32_t score, highScore;
static State state = ST_TITLE, stateBeforePause;
static uint32_t stateTicks;            // ticks since entering current state
static uint32_t tickCount;
static const char *banner;             // short HUD message
static uint32_t bannerTicks;

static Preferences prefs;

// ---------------------------------------------------------------- input ---
static bool leftHeld, rightHeld, anyPressed, pauseCombo;
static bool prevAny;
static uint32_t bothHeldTicks;

static void readInput() {
#if ONE_BUTTON
  bool held = digitalRead(PIN_BOOT) == LOW;
  rightHeld = held;
  leftHeld = !held;
  anyPressed = held && !prevAny;
  prevAny = held;
  pauseCombo = false;
  return;
#endif
  leftHeld = digitalRead(PIN_LEFT) == LOW;
  rightHeld = digitalRead(PIN_RIGHT) == LOW;
  bool any = leftHeld || rightHeld;
  anyPressed = any && !prevAny;   // rising edge
  prevAny = any;

  pauseCombo = false;
  if (leftHeld && rightHeld) {
    if (++bothHeldTicks == 60) pauseCombo = true;
  } else {
    bothHeldTicks = 0;
  }
}

// ---------------------------------------------------------------- sound ---
static void beep(uint16_t freq, uint16_t ms) {
#if PIN_BUZZER >= 0
  tone(PIN_BUZZER, freq, ms);
#else
  (void)freq; (void)ms;
#endif
}

// ----------------------------------------------------------------- game ---
static void setBanner(const char *msg) { banner = msg; bannerTicks = 90; }

static void enterState(State s) { state = s; stateTicks = 0; }

static void loadLevel(int n) {
  const char *const *rows = LEVELS[n % NUM_LEVELS];
  bricksLeft = 0;
  for (int r = 0; r < ROWS; r++) {
    for (int c = 0; c < COLS; c++) {
      char ch = rows[r][c];
      uint8_t v = 0;
      if (ch >= '1' && ch <= '3') v = ch - '0';
      else if (ch == '#') v = 9;
      bricks[r][c] = v;
      if (v && v != 9) bricksLeft++;
    }
  }
}

static void resetServe() {
  for (int i = 0; i < MAX_BALLS; i++) balls[i].alive = false;
  for (int i = 0; i < MAX_DROPS; i++) drops[i].alive = false;
  paddleW = PADDLE_W_NORMAL;
  wideTicks = 0;
  paddleX = (SCR_W - paddleW) / 2.0f;
  // Each pass through the level list makes the ball start faster.
  ballSpeed = BASE_SPEED + 0.08f * level;
  if (ballSpeed > MAX_SPEED - 0.4f) ballSpeed = MAX_SPEED - 0.4f;
  balls[0].alive = true;
  enterState(ST_SERVE);
}

static void newGame() {
  level = 0;
  lives = 3;
  score = 0;
  loadLevel(level);
  resetServe();
  setBanner("LEVEL 1");
}

static void setVelocity(Ball &b, float angle, float speed) {
  b.vx = speed * sinf(angle);
  b.vy = -speed * cosf(angle);
}

static float speedOf(const Ball &b) { return sqrtf(b.vx * b.vx + b.vy * b.vy); }

static void spawnDrop(float x, float y) {
  if (random(100) >= 14) return;
  for (int i = 0; i < MAX_DROPS; i++) {
    if (!drops[i].alive) {
      drops[i] = { x - 2, y, (uint8_t)random(DROP_KINDS), true };
      return;
    }
  }
}

// Damage the brick at (r, c). Returns true if there was a brick there.
static bool hitBrick(int r, int c) {
  if (r < 0 || r >= ROWS || c < 0 || c >= COLS) return false;
  uint8_t &b = bricks[r][c];
  if (!b) return false;
  if (b == 9) { beep(220, 15); return true; }
  b--;
  if (b == 0) {
    bricksLeft--;
    score += 10 * (level + 1);
    beep(880 + r * 60, 25);
    spawnDrop(GRID_X + c * BRICK_W + BRICK_W / 2, GRID_Y + r * BRICK_H);
  } else {
    score += 2;
    beep(660, 20);
  }
  return true;
}

// Find a brick overlapping the ball's box; hit it and report whether one did.
static bool collideBricks(const Ball &b) {
  int c0 = (int)floorf((b.x - GRID_X) / BRICK_W);
  int c1 = (int)floorf((b.x + BALL - 1 - GRID_X) / BRICK_W);
  int r0 = (int)floorf((b.y - GRID_Y) / BRICK_H);
  int r1 = (int)floorf((b.y + BALL - 1 - GRID_Y) / BRICK_H);
  for (int r = r0; r <= r1; r++)
    for (int c = c0; c <= c1; c++)
      if (hitBrick(r, c)) return true;
  return false;
}

static void stepBall(Ball &b) {
  // Move in sub-steps of at most 1 px per axis so the ball never tunnels.
  float sp = speedOf(b);
  int steps = (int)ceilf(sp);
  if (steps < 1) steps = 1;
  float dx = b.vx / steps, dy = b.vy / steps;

  for (int s = 0; s < steps && b.alive; s++) {
    // X axis
    b.x += dx;
    if (b.x < 0) { b.x = 0; b.vx = fabsf(b.vx); dx = fabsf(dx); beep(440, 8); }
    if (b.x > SCR_W - BALL) { b.x = SCR_W - BALL; b.vx = -fabsf(b.vx); dx = -fabsf(dx); beep(440, 8); }
    if (collideBricks(b)) { b.x -= dx; b.vx = -b.vx; dx = -dx; }

    // Y axis
    b.y += dy;
    if (b.y < PLAY_TOP) { b.y = PLAY_TOP; b.vy = fabsf(b.vy); dy = fabsf(dy); beep(440, 8); }
    if (collideBricks(b)) { b.y -= dy; b.vy = -b.vy; dy = -dy; }

    // Paddle: only when moving down and the ball overlaps the paddle face.
    if (b.vy > 0 && b.y + BALL >= PADDLE_Y && b.y + BALL <= PADDLE_Y + PADDLE_H &&
        b.x + BALL > paddleX && b.x < paddleX + paddleW) {
      float center = b.x + BALL / 2.0f;
      float rel = (center - (paddleX + paddleW / 2.0f)) / (paddleW / 2.0f);
      if (rel < -1) rel = -1;
      if (rel > 1) rel = 1;
      float nsp = speedOf(b) + 0.02f;
      if (nsp > MAX_SPEED) nsp = MAX_SPEED;
      setVelocity(b, rel * MAX_ANGLE, nsp);
      b.y = PADDLE_Y - BALL;
      beep(520, 12);
      return;  // restart sub-stepping next tick with the new velocity
    }

    if (b.y > SCR_H) b.alive = false;
  }
}

static void applyDrop(uint8_t kind) {
  switch (kind) {
    case DROP_WIDE: {
      float cx = paddleX + paddleW / 2.0f;
      paddleW = PADDLE_W_WIDE;
      paddleX = cx - paddleW / 2.0f;
      wideTicks = WIDE_TICKS;
      setBanner("WIDE!");
      break;
    }
    case DROP_MULTI: {
      int src = -1;
      for (int i = 0; i < MAX_BALLS; i++) if (balls[i].alive) { src = i; break; }
      if (src < 0) break;
      Ball base = balls[src];
      float sp = speedOf(base);
      float ang = atan2f(base.vx, -base.vy);
      float offs[2] = { 0.5f, -0.5f };
      int k = 0;
      for (int i = 0; i < MAX_BALLS && k < 2; i++) {
        if (!balls[i].alive) {
          balls[i] = base;
          float a = ang + offs[k++];
          if (a > MAX_ANGLE) a = MAX_ANGLE;
          if (a < -MAX_ANGLE) a = -MAX_ANGLE;
          setVelocity(balls[i], a, sp);
          // keep the original ball's vertical direction
          if ((base.vy > 0) != (balls[i].vy > 0)) balls[i].vy = -balls[i].vy;
        }
      }
      setBanner("MULTI!");
      break;
    }
    case DROP_LIFE:
      if (lives < 9) lives++;
      setBanner("1UP!");
      break;
    case DROP_SLOW:
      for (int i = 0; i < MAX_BALLS; i++) {
        if (!balls[i].alive) continue;
        float sp = speedOf(balls[i]);
        float k = BASE_SPEED / sp;
        if (k < 1) { balls[i].vx *= k; balls[i].vy *= k; }
      }
      setBanner("SLOW");
      break;
  }
  beep(1200, 40);
}

static void movePaddle() {
#if USE_POT
  int raw = analogRead(PIN_POT);   // 0..4095
  float target = raw / 4095.0f * (SCR_W - paddleW);
  paddleX += (target - paddleX) * 0.5f;   // light smoothing of ADC noise
#else
  if (leftHeld && !rightHeld) paddleX -= PADDLE_SPEED;
  if (rightHeld && !leftHeld) paddleX += PADDLE_SPEED;
#endif
  if (paddleX < 0) paddleX = 0;
  if (paddleX > SCR_W - paddleW) paddleX = SCR_W - paddleW;
}

static void saveHighScore() {
  if (score > highScore) {
    highScore = score;
    prefs.putUInt("hi", highScore);
  }
}

static void update() {
  readInput();
  tickCount++;
  stateTicks++;
  if (bannerTicks) bannerTicks--;

  if (pauseCombo && (state == ST_PLAY || state == ST_SERVE)) {
    stateBeforePause = state;
    state = ST_PAUSE;
    return;
  }

  switch (state) {
    case ST_TITLE:
      if (anyPressed) { newGame(); beep(990, 60); }
      break;

    case ST_PAUSE:
      if (pauseCombo) state = stateBeforePause;
      break;

    case ST_SERVE: {
      movePaddle();
      Ball &b = balls[0];
      b.x = paddleX + paddleW / 2.0f - BALL / 2.0f;
      b.y = PADDLE_Y - BALL;
      // Launch on a fresh press (ignore the press that started the game),
      // or automatically after 3 seconds.
      if ((anyPressed && stateTicks > 10) || stateTicks > 180) {
        float dir = ONE_BUTTON ? (random(2) ? 0.35f : -0.35f)
                  : leftHeld ? -0.45f : rightHeld ? 0.45f : (random(2) ? 0.35f : -0.35f);
        setVelocity(b, dir, ballSpeed);
        enterState(ST_PLAY);
      }
      break;
    }

    case ST_PLAY: {
      movePaddle();
      if (wideTicks && --wideTicks == 0) {
        float cx = paddleX + paddleW / 2.0f;
        paddleW = PADDLE_W_NORMAL;
        paddleX = cx - paddleW / 2.0f;
        if (paddleX < 0) paddleX = 0;
        if (paddleX > SCR_W - paddleW) paddleX = SCR_W - paddleW;
      }

      int alive = 0;
      for (int i = 0; i < MAX_BALLS; i++) {
        if (!balls[i].alive) continue;
        stepBall(balls[i]);
        if (balls[i].alive) alive++;
      }

      for (int i = 0; i < MAX_DROPS; i++) {
        Drop &d = drops[i];
        if (!d.alive) continue;
        d.y += 0.6f;
        if (d.y + 5 >= PADDLE_Y && d.y <= PADDLE_Y + PADDLE_H &&
            d.x + 5 > paddleX && d.x < paddleX + paddleW) {
          d.alive = false;
          applyDrop(d.kind);
        } else if (d.y > SCR_H) {
          d.alive = false;
        }
      }

      if (bricksLeft == 0) {
        score += 100 * (level + 1);
        beep(1320, 150);
        enterState(ST_CLEAR);
      } else if (alive == 0) {
        lives--;
        beep(160, 300);
        if (lives <= 0) {
          saveHighScore();
          enterState(ST_OVER);
        } else {
          resetServe();
          setBanner("OOPS");
        }
      }
      break;
    }

    case ST_CLEAR:
      if (stateTicks > 90) {
        level++;
        loadLevel(level);
        resetServe();
        static char buf[20];
        snprintf(buf, sizeof(buf), "LEVEL %d", level + 1);
        setBanner(buf);
      }
      break;

    case ST_OVER:
      if (anyPressed && stateTicks > 60) enterState(ST_TITLE);
      break;
  }
}

// --------------------------------------------------------------- render ---
static void drawBrick(int r, int c, uint8_t v) {
  int x = GRID_X + c * BRICK_W;
  int y = GRID_Y + r * BRICK_H;
  int w = BRICK_W - 1, h = BRICK_H - 1;
  switch (v) {
    case 1:  // hollow
      oled.drawFrame(x, y, w, h);
      break;
    case 2:  // solid
      oled.drawBox(x, y, w, h);
      break;
    case 3:  // solid with a notch line
      oled.drawBox(x, y, w, h);
      oled.setDrawColor(0);
      oled.drawHLine(x + 2, y + 1, w - 4);
      oled.setDrawColor(1);
      break;
    case 9:  // unbreakable: frame with rivets
      oled.drawFrame(x, y, w, h);
      for (int px = x + 2; px < x + w - 1; px += 2) oled.drawPixel(px, y + 1 + (px & 2 ? 1 : 0));
      break;
  }
}

static void drawDrop(const Drop &d) {
  int x = (int)d.x, y = (int)d.y;
  oled.drawFrame(x, y, 5, 5);
  switch (d.kind) {
    case DROP_WIDE:  oled.drawHLine(x + 1, y + 2, 3); break;            // -
    case DROP_MULTI: oled.drawPixel(x + 1, y + 2); oled.drawPixel(x + 3, y + 2);
                     oled.drawPixel(x + 2, y + 1); break;                // :.
    case DROP_LIFE:  oled.drawHLine(x + 1, y + 2, 3);
                     oled.drawVLine(x + 2, y + 1, 3); break;            // +
    case DROP_SLOW:  oled.drawPixel(x + 2, y + 2); break;                // .
  }
}

static void drawCentered(int y, const char *s) {
  int w = oled.getStrWidth(s);
  oled.drawStr((SCR_W - w) / 2, y, s);
}

static void drawHud() {
  char buf[24];
  oled.setFont(u8g2_font_4x6_tr);
  snprintf(buf, sizeof(buf), "%lu", (unsigned long)score);
  oled.drawStr(0, 6, buf);
  snprintf(buf, sizeof(buf), "L%d", level + 1);
  drawCentered(6, buf);
  // Lives as little paddles in the top right.
  for (int i = 0; i < lives && i < 6; i++) oled.drawBox(SCR_W - 6 - i * 7, 2, 5, 2);
  oled.drawHLine(0, 7, SCR_W);
}

static void drawPlayfield() {
  drawHud();
  for (int r = 0; r < ROWS; r++)
    for (int c = 0; c < COLS; c++)
      if (bricks[r][c]) drawBrick(r, c, bricks[r][c]);

  int px = (int)roundf(paddleX);
  oled.drawRBox(px, PADDLE_Y, paddleW, PADDLE_H, 1);

  for (int i = 0; i < MAX_BALLS; i++)
    if (balls[i].alive) oled.drawBox((int)balls[i].x, (int)balls[i].y, BALL, BALL);

  for (int i = 0; i < MAX_DROPS; i++)
    if (drops[i].alive) drawDrop(drops[i]);

  if (bannerTicks && banner && (bannerTicks > 30 || (bannerTicks / 6) % 2)) {
    oled.setFont(u8g2_font_6x10_tr);
    int w = oled.getStrWidth(banner);
    int x = (SCR_W - w) / 2;
    oled.setDrawColor(0);
    oled.drawBox(x - 3, 42, w + 6, 12);
    oled.setDrawColor(1);
    oled.drawFrame(x - 3, 42, w + 6, 12);
    oled.drawStr(x, 51, banner);
  }
}

static void render() {
  char buf[24];
  oled.clearBuffer();
  oled.setDrawColor(1);

  switch (state) {
    case ST_TITLE: {
      // Decorative brick rows
      for (int c = 0; c < COLS; c++) {
        drawBrick(0, c, 2);
        drawBrick(1, c, (c & 1) ? 1 : 3);
      }
      oled.setFont(u8g2_font_7x14B_tr);
      drawCentered(36, "BRICK BREAKER");
      oled.setFont(u8g2_font_4x6_tr);
      snprintf(buf, sizeof(buf), "HI %lu", (unsigned long)highScore);
      drawCentered(46, buf);
      if ((tickCount / 30) % 2) drawCentered(60, "PRESS A BUTTON");
      break;
    }

    case ST_OVER:
      drawPlayfield();
      oled.setDrawColor(0);
      oled.drawBox(14, 18, 100, 32);
      oled.setDrawColor(1);
      oled.drawFrame(14, 18, 100, 32);
      oled.setFont(u8g2_font_7x14B_tr);
      drawCentered(33, "GAME OVER");
      oled.setFont(u8g2_font_4x6_tr);
      snprintf(buf, sizeof(buf), score >= highScore && score ? "NEW HIGH %lu" : "HIGH %lu",
               (unsigned long)highScore);
      drawCentered(44, buf);
      break;

    case ST_CLEAR:
      drawPlayfield();
      oled.setFont(u8g2_font_7x14B_tr);
      oled.setDrawColor(0);
      oled.drawBox(20, 24, 88, 18);
      oled.setDrawColor(1);
      oled.drawFrame(20, 24, 88, 18);
      drawCentered(38, "CLEARED!");
      break;

    case ST_PAUSE:
      drawPlayfield();
      oled.setFont(u8g2_font_7x14B_tr);
      oled.setDrawColor(0);
      oled.drawBox(30, 24, 68, 18);
      oled.setDrawColor(1);
      oled.drawFrame(30, 24, 68, 18);
      drawCentered(38, "PAUSED");
      break;

    default:
      drawPlayfield();
      break;
  }
  oled.sendBuffer();
}

// ---------------------------------------------------------------- arduino ---
void setup() {
  pinMode(PIN_BOOT, INPUT_PULLUP);
  pinMode(PIN_LEFT, INPUT_PULLUP);
  pinMode(PIN_RIGHT, INPUT_PULLUP);
#if USE_POT
  analogReadResolution(12);
#endif

  Wire.begin(PIN_SDA, PIN_SCL);
  oled.setI2CAddress(OLED_ADDR << 1);   // U8g2 wants the 8-bit address
  oled.setBusClock(I2C_CLOCK);
  oled.begin();

  prefs.begin("brick", false);
  highScore = prefs.getUInt("hi", 0);

  randomSeed(esp_random());
  enterState(ST_TITLE);
}

void loop() {
  // Fixed 60 Hz game logic, render as fast as the I2C bus allows.
  static uint32_t last = micros();
  static uint32_t acc = 0;
  uint32_t now = micros();
  acc += now - last;
  last = now;
  if (acc > TICK_US * 4) acc = TICK_US * 4;   // don't spiral after a stall

  bool ticked = false;
  while (acc >= TICK_US) {
    update();
    acc -= TICK_US;
    ticked = true;
  }
  if (ticked) render();
  else delay(1);
}
