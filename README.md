# ESP32 Brick Breaker

A brick breaker game for an ESP32 and the 1.3" 128x64 I2C OLED module
(blue board, "IIC ADDRESS SELECT 0x78/0x7A", NFP1315-45AY panel, **SH1106** controller).

## Controls: the BOOT button only (default)

You can play using only the **BOOT** button on the ESP32 board, with no extra wiring:

- Hold BOOT: the paddle moves right.
- Release BOOT: the paddle moves left.
- Tap BOOT to start a game and launch the ball.

The other onboard button, **EN**, resets the chip, so the game can't use it.
For proper left and right buttons (and pause), set `ONE_BUTTON 0` and wire
two buttons as shown below.

Don't hold BOOT while you power on or reset the board. If you do, the board
starts in firmware-download mode instead of running the game.

## Wiring

| From              | ESP32 pin |
|-------------------|-----------|
| OLED VCC          | 3V3       |
| OLED GND          | GND       |
| OLED SCL          | GPIO 22   |
| OLED SDA          | GPIO 21   |
| LEFT button (if `ONE_BUTTON 0`)      | GPIO 32 → button → GND |
| RIGHT button (if `ONE_BUTTON 0`)     | GPIO 33 → button → GND |
| Buzzer (optional) | GPIO 25 → passive buzzer → GND |
| Pot (optional)    | wiper → GPIO 34, ends to 3V3 and GND |

Check the pin labels on the **front** of your OLED. Some of these modules
order the pins GND-VCC-SCL-SDA and others order them VCC-GND-SCL-SDA.

Buttons use the internal pull-ups, so you don't need resistors.

## Build

**Arduino IDE:** install the ESP32 board package and the **U8g2** library,
open `BrickBreaker/BrickBreaker.ino`, select *ESP32 Dev Module*, and upload.

**PlatformIO:** `pio run -t upload`

## Settings (top of the sketch)

- `USE_POT 1`: steer with a potentiometer instead of the buttons.
- `PIN_BUZZER -1`: build without sound.
- `OLED_ADDR 0x3D`: use this if you moved the address resistor to 0x7A.
- `I2C_CLOCK 400000`: lower the I2C speed if the picture glitches.
- If you see nothing, or a stray 2-pixel column on one edge, switch to the
  commented-out SSD1306 constructor.

## Gameplay

- Press either button to start and to launch the ball. The ball also launches by itself after 3 s.
- Hold both buttons for 1 s to pause.
- Bricks:
  - hollow: 1 hit
  - solid: 2 hits
  - solid with a notch: 3 hits
  - riveted: unbreakable
- About 14% of broken bricks drop a capsule. Catch it with the paddle:
  - `-` wide paddle for 15 s
  - `+` extra life
  - three dots: multiball
  - single dot: slows the ball
- 7 levels. After the last one they repeat with a faster ball.
- The high score is saved to flash.
