/*
  Kiteduino v3 – Light Alarm + Web Dashboard
  ===========================================

  This is Kiteduino_fullExample plus a USB-serial link to the web dashboard
  (folder "Kiteduino_WebDashboard"). The alarm clock works exactly as before;
  the dashboard protocol lives in the second tab "Serial_Dashboard.ino".
  Changes compared to the full example are marked with  // [DASH]

  Hardware (taken from Kiteduinov3.kicad_sch):
    MCU      : ESP32-C3 Super Mini
    RTC      : Epson RX8130CE  (I2C 0x32), /IRQ -> GPIO10 (10k pull-up)
    Display  : 0.96" SSD1306 OLED 128x64 (I2C 0x3C)
    I2C      : SDA GPIO6, SCL GPIO7
    LEDs     : 15x WS2812B, data on GPIO3 (via 330R + JP1)
    Buzzer   : GPIO4 -> MOSFET Q1 (low side), 5 V buzzer
    Button 1 : SW2 "UP_BTN"   GPIO1 (active LOW, ext. pull-up)  -> select / next
    Button 2 : SW1 "DOWN_BTN" GPIO5 (active LOW, ext. pull-up)  -> back / previous
    Encoder  : A GPIO20, B GPIO21 (ext. pull-ups, common to GND)
    LDR      : GPIO0 (ADC), used to dim the OLED in the dark

  Required libraries (Library Manager):
    - Adafruit SSD1306  (+ Adafruit GFX, Adafruit BusIO)
    - Adafruit NeoPixel
  Board: "ESP32C3 Dev Module" (esp32 core 3.x), USB CDC On Boot: Enabled

  Operation:
    Boot          -> "Kiteduino Light Alarm" for 3 s -> clock (HH:MM:SS + date)
    Clock         -> any button / encoder turn opens the menu
    Menus         -> encoder: move selection, Button 1: select,
                     Button 2: back (main menu -> clock, dev options -> main menu)
      1 Set time        : HH MM SS DD MM YY, one field at a time
      2 Set wake-up time: HH MM
      3 Alarm ON/OFF    : toggle
      4 Dev options     : 1 LEDs   (brightness 0..100 %, R/G/B 0..255, live)
                          2 Buzzer (on/off, mode Tone/DC, frequency; mode+freq
                                    are saved and used by the alarm)
                          3 Brightness (live photoresistor reading, min/max,
                                    Button 1: reset min/max, Button 2: back)
    Editors       -> (Set time, Set wake-up time, LED test, Buzzer test)
                     select mode (field underlined / marked with '>'):
                       encoder: move to another field, Button 1: edit this field,
                       Button 2: leave (time editors save and go back to the clock,
                                 dev screens go back to the dev options)
                     edit mode (field inverted):
                       encoder: change the value, Button 1 / 2: back to select mode
                     (60 s without input: back to the clock, time is not saved)
    Alarm         -> RTC alarm interrupt starts a sunrise fade; at full brightness the
                     buzzer starts beeping. Any button / encoder turn stops the alarm.
*/

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_NeoPixel.h>
#include <Preferences.h>

// ----------------------------------------------------------------------------
// Pins
// ----------------------------------------------------------------------------
#define PIN_SDA       6
#define PIN_SCL       7
#define PIN_RTC_INT   10
#define PIN_LEDS      3
#define PIN_BUZZER    4
#define PIN_BTN1      1    // SW2 / UP_BTN   : select, next
#define PIN_BTN2      5    // SW1 / DOWN_BTN : back, previous
#define PIN_ENC_A     20
#define PIN_ENC_B     21
#define PIN_LDR       0

// ----------------------------------------------------------------------------
// Settings
// ----------------------------------------------------------------------------
#define NUM_LEDS              15
#define LED_MAX_BRIGHTNESS    255      // 0..255, lower it if your 5 V supply is weak
#define SUNRISE_SECONDS       10       // fade-in duration until full brightness
#define SUNRISE_UPDATE_MS     10       // LED refresh interval during the fade
#define BUZZER_FREQ_HZ        2700     // resonant frequency of the buzzer
#define ENC_STEPS_PER_DETENT  4        // quadrature steps per click (EC11/EC04: 4)
#define ENC_REVERSE           false    // set true if the encoder turns the wrong way
#define MENU_TIMEOUT_MS       30000UL
#define EDIT_TIMEOUT_MS       60000UL
#define SPLASH_MS             3000UL
#define LDR_DARK_LEVEL        300      // ADC value (0..4095) below which the OLED is dimmed
#define LDR_HYSTERESIS        80

// Sunrise colours: start (dim, deep orange) -> end (full, warm white)
const uint8_t SUN_START[3] = {255, 40, 0};
const uint8_t SUN_END[3]   = {255, 190, 110};

// ----------------------------------------------------------------------------
// RX8130CE registers
// ----------------------------------------------------------------------------
#define RTC_ADDR          0x32
#define RTC_REG_SEC       0x10   // SEC MIN HOUR WEEK DAY MONTH YEAR
#define RTC_REG_ALM_MIN   0x17   // ALM_MIN ALM_HOUR ALM_WEEK/DAY
#define RTC_REG_EXT       0x1C
#define RTC_REG_FLAG      0x1D
#define RTC_REG_CTRL0     0x1E
#define RTC_REG_CTRL1     0x1F

#define RTC_EXT_TE        0x10
#define RTC_EXT_WADA      0x08
#define RTC_FLAG_AF       0x08
#define RTC_FLAG_VLF      0x02
#define RTC_CTRL0_TEST    0x80
#define RTC_CTRL0_STOP    0x40
#define RTC_CTRL0_UIE     0x20
#define RTC_CTRL0_TIE     0x10
#define RTC_CTRL0_AIE     0x08
#define RTC_CTRL1_CHGEN   0x20
#define RTC_CTRL1_INIEN   0x10
#define RTC_ALM_DISABLE   0x80   // AE bit: "don't care" for this alarm register

// ----------------------------------------------------------------------------
// Globals
// ----------------------------------------------------------------------------
Adafruit_SSD1306 display(128, 64, &Wire, -1);
Adafruit_NeoPixel strip(NUM_LEDS, PIN_LEDS, NEO_GRB + NEO_KHZ800);
Preferences prefs;

struct DateTime {
  uint8_t  hour, minute, second;
  uint8_t  day, month;
  uint16_t year;     // 2000..2099
  uint8_t  weekday;  // 0 = Sunday
};

// (declared up here so the Arduino prototype generator knows the type)
struct Button {
  uint8_t  pin;
  bool     stable;     // true = pressed
  bool     lastRaw;
  uint32_t changedMs;
};

enum Screen { SCR_SPLASH, SCR_CLOCK, SCR_MENU, SCR_SET_TIME, SCR_SET_WAKE,
              SCR_DEV_MENU, SCR_DEV_LED, SCR_DEV_BUZZER, SCR_DEV_LDR };
enum AlarmPhase { ALARM_IDLE, ALARM_SUNRISE, ALARM_RINGING };

Screen     screen = SCR_SPLASH;
AlarmPhase alarmPhase = ALARM_IDLE;

DateTime now;
bool     rtcOk = false;

uint8_t wakeHour = 7, wakeMinute = 0;
bool    alarmEnabled = false;

uint8_t menuIndex = 0;
const uint8_t MENU_ITEMS = 4;
uint8_t devMenuIndex = 0;
const uint8_t DEV_MENU_ITEMS = 3;

// photoresistor monitor (dev options -> Brightness)
uint16_t ldrRaw = 0, ldrMilliVolts = 0, ldrMin = 4095, ldrMax = 0;

// buzzer settings (saved), dev test values
bool     buzzerDC = false;          // false = PWM tone (passive buzzer), true = DC on (active buzzer)
uint16_t buzzerFreq = BUZZER_FREQ_HZ;
bool     buzzerPwmAttached = false;
bool     testBuzzerOn = false;
uint8_t  testBright = 50;           // 0..100 %
uint8_t  testRGB[3] = {255, 255, 255};
uint32_t lastEncMs = 0;

// editor state
int8_t  cursorPos = 0;
bool    fieldEditing = false;    // all editors: false = selecting a field, true = changing it
uint8_t editVal[6];          // set time: hh mm ss dd mo yy, set wake: hh mm

uint32_t lastInputMs = 0;
uint32_t splashStartMs = 0;
uint32_t alarmStartMs = 0;
uint32_t ringStartMs = 0;
bool     buzzerOn = false;
bool     oledDimmed = false;
bool     needRedraw = true;

volatile bool rtcIrqFlag = false;

// encoder
volatile int32_t encRaw = 0;
volatile uint8_t encPrev = 0;
portMUX_TYPE encMux = portMUX_INITIALIZER_UNLOCKED;
static const int8_t ENC_TABLE[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};

// ----------------------------------------------------------------------------
// Interrupts
// ----------------------------------------------------------------------------
void IRAM_ATTR rtcISR() {
  rtcIrqFlag = true;
}

void IRAM_ATTR encoderISR() {
  uint8_t s = (digitalRead(PIN_ENC_A) << 1) | digitalRead(PIN_ENC_B);
  portENTER_CRITICAL_ISR(&encMux);
  encRaw += ENC_TABLE[(encPrev << 2) | s];
  encPrev = s;
  portEXIT_CRITICAL_ISR(&encMux);
}

// Returns the number of detents turned since the last call (+/-)
int readEncoder() {
  portENTER_CRITICAL(&encMux);
  int32_t detents = encRaw / ENC_STEPS_PER_DETENT;
  encRaw -= detents * ENC_STEPS_PER_DETENT;
  portEXIT_CRITICAL(&encMux);
  return ENC_REVERSE ? -detents : detents;
}

// ----------------------------------------------------------------------------
// Buttons (polled, debounced, active LOW)
// ----------------------------------------------------------------------------
Button btn1 = {PIN_BTN1, false, false, 0};
Button btn2 = {PIN_BTN2, false, false, 0};

bool buttonPressed(Button &b) {
  bool raw = digitalRead(b.pin) == LOW;
  uint32_t t = millis();
  if (raw != b.lastRaw) {
    b.lastRaw = raw;
    b.changedMs = t;
  }
  if (t - b.changedMs > 25 && raw != b.stable) {
    b.stable = raw;
    return raw;  // report the press edge only
  }
  return false;
}

// ----------------------------------------------------------------------------
// Date helpers
// ----------------------------------------------------------------------------
uint8_t bcd2bin(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }
uint8_t bin2bcd(uint8_t v) { return ((v / 10) << 4) | (v % 10); }

uint8_t daysInMonth(uint8_t m, uint16_t y) {
  static const uint8_t d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
  return d[(m - 1) % 12];
}

uint8_t calcWeekday(uint16_t y, uint8_t m, uint8_t d) {  // Sakamoto, 0 = Sunday
  static const uint8_t t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  if (m < 3) y -= 1;
  return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

const char *WEEKDAYS[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

// ----------------------------------------------------------------------------
// RX8130CE driver
// ----------------------------------------------------------------------------
bool rtcRead(uint8_t reg, uint8_t *buf, uint8_t n) {
  Wire.beginTransmission(RTC_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)RTC_ADDR, n) != n) return false;
  for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

bool rtcWrite(uint8_t reg, const uint8_t *buf, uint8_t n) {
  Wire.beginTransmission(RTC_ADDR);
  Wire.write(reg);
  Wire.write(buf, n);
  return Wire.endTransmission() == 0;
}

uint8_t rtcReadReg(uint8_t reg) {
  uint8_t v = 0;
  rtcRead(reg, &v, 1);
  return v;
}

void rtcWriteReg(uint8_t reg, uint8_t v) { rtcWrite(reg, &v, 1); }

bool rtcGetTime(DateTime &dt) {
  uint8_t r[7];
  if (!rtcRead(RTC_REG_SEC, r, 7)) return false;
  dt.second = bcd2bin(r[0] & 0x7F);
  dt.minute = bcd2bin(r[1] & 0x7F);
  dt.hour   = bcd2bin(r[2] & 0x3F);
  dt.day    = bcd2bin(r[4] & 0x3F);
  dt.month  = bcd2bin(r[5] & 0x1F);
  dt.year   = 2000 + bcd2bin(r[6]);
  if (dt.month < 1 || dt.month > 12) dt.month = 1;
  if (dt.day < 1 || dt.day > 31) dt.day = 1;
  dt.weekday = calcWeekday(dt.year, dt.month, dt.day);
  return true;
}

void rtcSetTime(const DateTime &dt) {
  uint8_t ctrl0 = rtcReadReg(RTC_REG_CTRL0);
  rtcWriteReg(RTC_REG_CTRL0, ctrl0 | RTC_CTRL0_STOP);  // stop clock while writing
  uint8_t r[7] = {
    bin2bcd(dt.second), bin2bcd(dt.minute), bin2bcd(dt.hour),
    (uint8_t)(1 << calcWeekday(dt.year, dt.month, dt.day)),  // WEEK is one-hot
    bin2bcd(dt.day), bin2bcd(dt.month), bin2bcd(dt.year % 100)
  };
  rtcWrite(RTC_REG_SEC, r, 7);
  rtcWriteReg(RTC_REG_CTRL0, ctrl0 & ~RTC_CTRL0_STOP);
}

void rtcClearAlarmFlag() {
  uint8_t f = rtcReadReg(RTC_REG_FLAG);
  rtcWriteReg(RTC_REG_FLAG, f & ~RTC_FLAG_AF);  // flags are cleared by writing 0
}

// Daily alarm at hh:mm (day/week register set to "don't care")
void rtcSetAlarm(uint8_t hh, uint8_t mm, bool enable) {
  uint8_t ctrl0 = rtcReadReg(RTC_REG_CTRL0) & ~(RTC_CTRL0_AIE | RTC_CTRL0_TEST);
  rtcWriteReg(RTC_REG_CTRL0, ctrl0);  // AIE off while changing the alarm

  uint8_t ext = rtcReadReg(RTC_REG_EXT);
  rtcWriteReg(RTC_REG_EXT, (ext & ~RTC_EXT_TE) | RTC_EXT_WADA);

  uint8_t a[3] = {bin2bcd(mm), bin2bcd(hh), RTC_ALM_DISABLE};
  rtcWrite(RTC_REG_ALM_MIN, a, 3);
  rtcClearAlarmFlag();

  if (enable) rtcWriteReg(RTC_REG_CTRL0, ctrl0 | RTC_CTRL0_AIE);
}

// Returns true if the RTC had lost its time (VLF) and was reset
bool rtcInit() {
  uint8_t flag;
  if (!rtcRead(RTC_REG_FLAG, &flag, 1)) return false;
  rtcOk = true;

  // Backup switchover enabled, no trickle charging (CR1220 is a primary cell!)
  uint8_t ctrl1 = rtcReadReg(RTC_REG_CTRL1);
  rtcWriteReg(RTC_REG_CTRL1, (ctrl1 | RTC_CTRL1_INIEN) & ~RTC_CTRL1_CHGEN);

  // No test mode, no update / timer interrupts
  uint8_t ctrl0 = rtcReadReg(RTC_REG_CTRL0);
  rtcWriteReg(RTC_REG_CTRL0, ctrl0 & ~(RTC_CTRL0_TEST | RTC_CTRL0_UIE | RTC_CTRL0_TIE | RTC_CTRL0_STOP));

  if (flag & RTC_FLAG_VLF) {
    // Oscillator stopped / power lost: set compile time as a starting point
    rtcWriteReg(RTC_REG_FLAG, 0x00);
    DateTime dt;
    const char *months = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char m[4] = {__DATE__[0], __DATE__[1], __DATE__[2], 0};
    dt.month  = (strstr(months, m) - months) / 3 + 1;
    dt.day    = atoi(__DATE__ + 4);
    dt.year   = atoi(__DATE__ + 7);
    dt.hour   = atoi(__TIME__);
    dt.minute = atoi(__TIME__ + 3);
    dt.second = atoi(__TIME__ + 6);
    rtcSetTime(dt);
    return true;
  }
  return false;
}

// ----------------------------------------------------------------------------
// Settings (NVS)
// ----------------------------------------------------------------------------
void loadSettings() {
  prefs.begin("kiteduino", true);
  wakeHour     = prefs.getUChar("wakeH", 7);
  wakeMinute   = prefs.getUChar("wakeM", 0);
  alarmEnabled = prefs.getBool("alarmOn", false);
  buzzerDC     = prefs.getBool("buzDC", false);
  buzzerFreq   = prefs.getUShort("buzFreq", BUZZER_FREQ_HZ);
  prefs.end();
}

void saveBuzzerSettings() {
  prefs.begin("kiteduino", false);
  prefs.putBool("buzDC", buzzerDC);
  prefs.putUShort("buzFreq", buzzerFreq);
  prefs.end();
}

void saveSettings() {
  prefs.begin("kiteduino", false);
  prefs.putUChar("wakeH", wakeHour);
  prefs.putUChar("wakeM", wakeMinute);
  prefs.putBool("alarmOn", alarmEnabled);
  prefs.end();
  rtcSetAlarm(wakeHour, wakeMinute, alarmEnabled);
}

// ----------------------------------------------------------------------------
// LEDs / buzzer
// ----------------------------------------------------------------------------
void ledsOff() {
  strip.clear();
  strip.show();
}

// progress 0.0 .. 1.0
void showSunrise(float p) {
  if (p > 1.0f) p = 1.0f;
  float level = p * p * (LED_MAX_BRIGHTNESS / 255.0f);  // gentle curve: looks linear to the eye
  uint8_t c[3];
  for (int i = 0; i < 3; i++) {
    float col = SUN_START[i] + (SUN_END[i] - SUN_START[i]) * p;
    c[i] = (uint8_t)(col * level + 0.5f);
  }
  strip.fill(strip.Color(c[0], c[1], c[2]));
  strip.show();
}

// Tone mode: 50 % PWM square wave at buzzerFreq (passive buzzer / transducer)
// DC mode  : MOSFET simply switched on (active buzzer with built-in oscillator)
void setBuzzer(bool on) {
  if (on == buzzerOn) return;
  buzzerOn = on;
  if (on) {
    if (buzzerDC) {
      digitalWrite(PIN_BUZZER, HIGH);
    } else {
      buzzerPwmAttached = ledcAttach(PIN_BUZZER, buzzerFreq, 8);
      ledcWriteTone(PIN_BUZZER, buzzerFreq);
    }
  } else {
    if (buzzerPwmAttached) {
      ledcDetach(PIN_BUZZER);
      buzzerPwmAttached = false;
    }
    pinMode(PIN_BUZZER, OUTPUT);
    digitalWrite(PIN_BUZZER, LOW);
  }
}

// re-apply mode / frequency while the buzzer is sounding
void restartBuzzer() {
  if (!buzzerOn) return;
  setBuzzer(false);
  setBuzzer(true);
}

void applyTestLeds() {
  uint8_t c[3];
  for (int i = 0; i < 3; i++) c[i] = (uint16_t)testRGB[i] * testBright / 100;
  strip.fill(strip.Color(c[0], c[1], c[2]));
  strip.show();
}

// switch off everything the dev screens may have turned on
void testOutputsOff() {
  dashStopOutputs();                 // [DASH] stop dashboard effects / beeps too
  testBuzzerOn = false;
  setBuzzer(false);
  ledsOff();
}

// ----------------------------------------------------------------------------
// Alarm control
// ----------------------------------------------------------------------------
void startAlarm() {
  testOutputsOff();
  alarmPhase = ALARM_SUNRISE;
  alarmStartMs = millis();
  screen = SCR_CLOCK;
  needRedraw = true;
}

void stopAlarm() {
  alarmPhase = ALARM_IDLE;
  setBuzzer(false);
  ledsOff();
  screen = SCR_CLOCK;
  needRedraw = true;
}

void updateAlarm() {
  if (alarmPhase == ALARM_IDLE) return;
  uint32_t t = millis();

  if (alarmPhase == ALARM_SUNRISE) {
    static uint32_t lastLed = 0;
    if (t - lastLed >= SUNRISE_UPDATE_MS) {
      lastLed = t;
      float p = (float)(t - alarmStartMs) / (SUNRISE_SECONDS * 1000.0f);
      showSunrise(p);
      if (p >= 1.0f) {
        alarmPhase = ALARM_RINGING;
        ringStartMs = t;
        needRedraw = true;
      }
    }
  } else {  // ALARM_RINGING: LEDs stay at full brightness, beep-beep-beep ... pause
            // until the alarm is stopped by a button / encoder turn
    uint32_t ph = (t - ringStartMs) % 1400;
    setBuzzer(ph < 700 && (ph / 120) % 2 == 0);
  }
}

void checkRtcAlarm() {
  if (!rtcOk) return;
  // IRQ is level-low while AF is set: also catches an alarm that fired while booting
  if (!rtcIrqFlag && digitalRead(PIN_RTC_INT) == HIGH) return;
  rtcIrqFlag = false;
  uint8_t f = rtcReadReg(RTC_REG_FLAG);
  if (f & RTC_FLAG_AF) {
    rtcClearAlarmFlag();
    if (alarmEnabled && alarmPhase == ALARM_IDLE) startAlarm();
  }
}

// ----------------------------------------------------------------------------
// Display helpers
// ----------------------------------------------------------------------------
void printCentered(const char *txt, int16_t y, uint8_t size) {
  display.setTextSize(size);
  int16_t w = strlen(txt) * 6 * size;
  display.setCursor((128 - w) / 2, y);
  display.print(txt);
}

// cursor on a 2-digit field starting at character charIdx of a string drawn at (x, y):
// underlined while selecting, additionally inverted while editing
void markField(int16_t x, int16_t y, uint8_t size, uint8_t charIdx) {
  int16_t cx = x + charIdx * 6 * size;
  int16_t w  = 11 * size;                       // two characters
  display.fillRect(cx, y + 8 * size + 1, w, 2, SSD1306_WHITE);
  if (fieldEditing) display.fillRect(cx - 1, y - 1, w + 2, 7 * size + 2, SSD1306_INVERSE);
}

void drawBell(int16_t x, int16_t y) {
  display.fillRoundRect(x + 1, y, 5, 6, 2, SSD1306_WHITE);
  display.drawFastHLine(x, y + 5, 7, SSD1306_WHITE);
  display.drawPixel(x + 3, y + 7, SSD1306_WHITE);
}

void setOledContrast(uint8_t c) {
  display.ssd1306_command(SSD1306_SETCONTRAST);
  display.ssd1306_command(c);
}

void updateOledBrightness() {
  static uint32_t last = 0;
  if (millis() - last < 1000) return;
  last = millis();
  int v = analogRead(PIN_LDR);
  bool dark = oledDimmed ? (v < LDR_DARK_LEVEL + LDR_HYSTERESIS) : (v < LDR_DARK_LEVEL);
  if (alarmPhase != ALARM_IDLE || screen != SCR_CLOCK) dark = false;
  if (dark != oledDimmed) {
    oledDimmed = dark;
    setOledContrast(dark ? 0x01 : 0xCF);
  }
}

// ----------------------------------------------------------------------------
// Screens
// ----------------------------------------------------------------------------
void drawSplash() {
  display.clearDisplay();
  printCentered("Kiteduino", 14, 2);
  printCentered("Light Alarm", 40, 1);
  display.display();
}

void drawClock() {
  char buf[24];
  display.clearDisplay();
  display.setTextSize(1);

  if (!rtcOk) {
    printCentered("RTC not found!", 28, 1);
    display.display();
    return;
  }

  if (alarmPhase != ALARM_IDLE) {
    printCentered(alarmPhase == ALARM_SUNRISE ? "Good morning!" : "WAKE UP!", 0, 1);
  } else if (alarmEnabled) {
    drawBell(0, 0);
    snprintf(buf, sizeof(buf), "%02u:%02u", wakeHour, wakeMinute);
    display.setCursor(10, 0);
    display.print(buf);
  } else {
    display.setCursor(0, 0);
    display.print("Alarm off");
  }

  snprintf(buf, sizeof(buf), "%02u:%02u:%02u", now.hour, now.minute, now.second);
  printCentered(buf, 22, 2);

  snprintf(buf, sizeof(buf), "%s %02u.%02u.%04u", WEEKDAYS[now.weekday], now.day, now.month, now.year);
  printCentered(buf, 50, 1);
  display.display();
}

void drawList(const char *title, const char *const *items, uint8_t n, uint8_t sel) {
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  printCentered(title, 0, 1);
  display.drawFastHLine(0, 10, 128, SSD1306_WHITE);
  for (uint8_t i = 0; i < n; i++) {
    // rows 0..15 are the yellow zone of the OLED: items start at row 16 (blue zone)
    int16_t y = 18 + i * 12;
    if (i == sel) {
      display.fillRect(0, y - 2, 128, 12, SSD1306_WHITE);
      display.setTextColor(SSD1306_BLACK);
    } else {
      display.setTextColor(SSD1306_WHITE);
    }
    display.setCursor(4, y);
    display.print(i + 1);
    display.print(" ");
    display.print(items[i]);
  }
  display.setTextColor(SSD1306_WHITE);
  display.display();
}

void drawMenu() {
  const char *items[MENU_ITEMS] = {"Set time", "Set wake-up time",
                                   alarmEnabled ? "Alarm: ON" : "Alarm: OFF",
                                   "Dev options"};
  drawList("MENU", items, MENU_ITEMS, menuIndex);
}

void drawDevMenu() {
  const char *items[DEV_MENU_ITEMS] = {"LEDs", "Buzzer", "Brightness"};
  drawList("DEV OPTIONS", items, DEV_MENU_ITEMS, devMenuIndex);
}

// average a few ADC samples of the photoresistor divider (more light = higher value)
void sampleLdr() {
  uint32_t raw = 0, mv = 0;
  for (int i = 0; i < 8; i++) {
    raw += analogRead(PIN_LDR);
    mv  += analogReadMilliVolts(PIN_LDR);
  }
  ldrRaw = raw / 8;
  ldrMilliVolts = mv / 8;
  if (ldrRaw < ldrMin) ldrMin = ldrRaw;
  if (ldrRaw > ldrMax) ldrMax = ldrRaw;
}

void drawDevLdr() {
  char buf[24];
  display.clearDisplay();
  printCentered("BRIGHTNESS (LDR)", 0, 1);
  display.drawFastHLine(0, 10, 128, SSD1306_WHITE);

  snprintf(buf, sizeof(buf), "%u", ldrRaw);              // big raw value
  display.setTextSize(2);
  display.setCursor(0, 17);
  display.print(buf);
  display.setTextSize(1);
  snprintf(buf, sizeof(buf), "%u mV", ldrMilliVolts);
  display.setCursor(64, 17);
  display.print(buf);
  display.setCursor(64, 26);
  display.print(ldrRaw < LDR_DARK_LEVEL ? "dark" : "bright");

  display.drawRect(0, 36, 128, 8, SSD1306_WHITE);        // 0..4095 bar
  display.fillRect(1, 37, (int32_t)126 * ldrRaw / 4095, 6, SSD1306_WHITE);
  int16_t th = 1 + (int32_t)126 * LDR_DARK_LEVEL / 4095;  // dark threshold marker
  display.drawFastVLine(th, 34, 12, SSD1306_INVERSE);

  snprintf(buf, sizeof(buf), "min %u  max %u", ldrMin, ldrMax);
  display.setCursor(0, 48);
  display.print(buf);
  display.setCursor(0, 57);
  display.print("Next: reset min/max");
  display.display();
}

// one "label  value  [bar]" row: '>' marks the selected row, the value is
// inverted while it is being edited
void drawValueRow(int16_t y, int8_t row, const char *label, const char *value,
                  int32_t v, int32_t vMax) {
  bool selected = cursorPos == row;
  display.setTextSize(1);
  display.setCursor(0, y);
  display.print(selected ? ">" : " ");
  display.print(label);
  display.setCursor(48, y);
  display.print(value);
  if (selected && fieldEditing)
    display.fillRect(46, y - 1, strlen(value) * 6 + 3, 9, SSD1306_INVERSE);
  if (vMax > 0) {
    display.drawRect(80, y, 48, 7, SSD1306_WHITE);
    display.fillRect(81, y + 1, (int32_t)46 * v / vMax, 5, SSD1306_WHITE);
  }
}

void drawDevLed() {
  static const char *labels[4] = {"Bright", "Red", "Green", "Blue"};
  char buf[8];
  display.clearDisplay();
  printCentered("LED TEST", 0, 1);
  display.drawFastHLine(0, 10, 128, SSD1306_WHITE);
  snprintf(buf, sizeof(buf), "%u%%", testBright);
  drawValueRow(18, 0, labels[0], buf, testBright, 100);
  for (int i = 0; i < 3; i++) {
    snprintf(buf, sizeof(buf), "%u", testRGB[i]);
    drawValueRow(30 + i * 12, i + 1, labels[i + 1], buf, testRGB[i], 255);
  }
  display.display();
}

void drawDevBuzzer() {
  char buf[10];
  display.clearDisplay();
  printCentered("BUZZER TEST", 0, 1);
  display.drawFastHLine(0, 10, 128, SSD1306_WHITE);
  drawValueRow(18, 0, "Buzzer", testBuzzerOn ? "ON" : "OFF", 0, 0);
  drawValueRow(30, 1, "Mode", buzzerDC ? "DC" : "Tone", 0, 0);
  snprintf(buf, sizeof(buf), "%u Hz", buzzerFreq);
  drawValueRow(42, 2, "Freq", buzzerDC ? "-" : buf, 0, 0);
  display.display();
}

void drawSetTime() {
  char buf[12];
  display.clearDisplay();
  display.setTextSize(1);
  printCentered("Set time / date", 0, 1);

  snprintf(buf, sizeof(buf), "%02u:%02u:%02u", editVal[0], editVal[1], editVal[2]);
  display.setTextSize(2);
  display.setCursor(16, 18);
  display.print(buf);

  snprintf(buf, sizeof(buf), "%02u.%02u.%02u", editVal[3], editVal[4], editVal[5]);
  display.setCursor(16, 42);
  display.print(buf);

  // fields 0..2 = HH MM SS (top row), 3..5 = DD MM YY (bottom row)
  markField(16, cursorPos < 3 ? 18 : 42, 2, (cursorPos % 3) * 3);
  display.display();
}

void drawSetWake() {
  char buf[8];
  display.clearDisplay();
  printCentered("Set wake-up time", 0, 1);
  snprintf(buf, sizeof(buf), "%02u:%02u", editVal[0], editVal[1]);
  display.setTextSize(3);
  display.setCursor(19, 18);
  display.print(buf);
  markField(19, 18, 3, cursorPos * 3);   // field 0 = HH, 1 = MM
  printCentered(alarmEnabled ? "Alarm is ON" : "Alarm is OFF", 56, 1);
  display.display();
}

void redraw() {
  switch (screen) {
    case SCR_SPLASH:   drawSplash();  break;
    case SCR_CLOCK:    drawClock();   break;
    case SCR_MENU:     drawMenu();    break;
    case SCR_SET_TIME: drawSetTime(); break;
    case SCR_SET_WAKE: drawSetWake(); break;
    case SCR_DEV_MENU: drawDevMenu(); break;
    case SCR_DEV_LED:  drawDevLed();  break;
    case SCR_DEV_BUZZER: drawDevBuzzer(); break;
    case SCR_DEV_LDR:  drawDevLdr();  break;
  }
  needRedraw = false;
}

// ----------------------------------------------------------------------------
// Editors (select mode / edit mode)
// ----------------------------------------------------------------------------
// Shared navigation of all editors (time, wake-up time, LED test, buzzer test):
//   select mode: encoder moves between the nFields fields, Button 1 starts editing,
//                Button 2 leaves the screen (returns true)
//   edit mode  : the caller applies 'enc' to field cursorPos,
//                Button 1 / Button 2 go back to select mode
// In select mode 'enc' is consumed (set to 0), so the caller only sees edit turns.
bool editorNav(int &enc, bool b1, bool b2, int8_t nFields) {
  if (!fieldEditing) {
    if (enc) cursorPos = ((cursorPos + enc) % nFields + nFields) % nFields;
    enc = 0;
    if (b1) fieldEditing = true;
    else if (b2) return true;
  } else if (b1 || b2) {
    fieldEditing = false;
  }
  return false;
}

// value + delta, wrapping around inside [minV, maxV]
uint8_t wrapValue(int value, int delta, int minV, int maxV) {
  int range = maxV - minV + 1;
  return minV + (((value - minV + delta) % range) + range) % range;
}

void enterEditor(Screen s) {
  fieldEditing = false;
  cursorPos = 0;
  screen = s;
}

void enterSetTime() {
  rtcGetTime(now);
  editVal[0] = now.hour;
  editVal[1] = now.minute;
  editVal[2] = now.second;
  editVal[3] = now.day;
  editVal[4] = now.month;
  editVal[5] = now.year % 100;
  enterEditor(SCR_SET_TIME);
}

void enterSetWake() {
  editVal[0] = wakeHour;
  editVal[1] = wakeMinute;
  enterEditor(SCR_SET_WAKE);
}

void saveSetTime() {
  DateTime dt;
  dt.hour   = editVal[0];
  dt.minute = editVal[1];
  dt.second = editVal[2];
  dt.year   = 2000 + editVal[5];
  dt.month  = editVal[4];
  dt.day    = min(editVal[3], daysInMonth(dt.month, dt.year));
  rtcSetTime(dt);
  rtcGetTime(now);
}

// ----------------------------------------------------------------------------
// Input handling
// ----------------------------------------------------------------------------
void handleInput() {
  int enc = readEncoder();
  bool b1 = buttonPressed(btn1);
  bool b2 = buttonPressed(btn2);
  dashReportInput(enc, b1, b2);      // [DASH] live input events for the web UI
  dashMergeRemoteInput(enc, b1, b2); // [DASH] "remote control" clicks from the web UI
  if (!enc && !b1 && !b2) return;
  dashClearOverlay();                // [DASH] any input closes a dashboard message

  bool fastTurn = false;
  if (enc) {
    fastTurn = millis() - lastEncMs < 80;
    lastEncMs = millis();
  }
  lastInputMs = millis();
  needRedraw = true;

  // Any input stops a running alarm (and is consumed by that)
  if (alarmPhase != ALARM_IDLE) {
    stopAlarm();
    return;
  }

  switch (screen) {
    case SCR_SPLASH:
      break;

    case SCR_CLOCK:
      menuIndex = 0;
      screen = SCR_MENU;
      break;

    case SCR_MENU:
      if (enc) menuIndex = ((menuIndex + enc) % MENU_ITEMS + MENU_ITEMS) % MENU_ITEMS;
      if (b1) {
        if (menuIndex == 0) enterSetTime();
        else if (menuIndex == 1) enterSetWake();
        else if (menuIndex == 2) {
          alarmEnabled = !alarmEnabled;
          saveSettings();
        } else {
          devMenuIndex = 0;
          screen = SCR_DEV_MENU;
        }
      } else if (b2) {
        screen = SCR_CLOCK;            // back to the time display
      }
      break;

    case SCR_SET_TIME: {               // fields: HH MM SS DD MM YY
      if (editorNav(enc, b1, b2, 6)) {
        saveSetTime();
        screen = SCR_CLOCK;
      } else if (enc) {
        uint8_t dim = daysInMonth(editVal[4], 2000 + editVal[5]);
        const uint8_t minV[6] = {0, 0, 0, 1, 1, 0};
        const uint8_t maxV[6] = {23, 59, 59, dim, 12, 99};
        editVal[cursorPos] = wrapValue(editVal[cursorPos], enc, minV[cursorPos], maxV[cursorPos]);
        // keep the day valid when month / year change (e.g. 31.03 -> 30.04)
        editVal[3] = min(editVal[3], daysInMonth(editVal[4], 2000 + editVal[5]));
      }
      break;
    }

    case SCR_SET_WAKE:                 // fields: HH MM
      if (editorNav(enc, b1, b2, 2)) {
        wakeHour = editVal[0];
        wakeMinute = editVal[1];
        saveSettings();
        screen = SCR_CLOCK;
      } else if (enc) {
        editVal[cursorPos] = wrapValue(editVal[cursorPos], enc, 0, cursorPos == 0 ? 23 : 59);
      }
      break;

    case SCR_DEV_MENU:
      if (enc) devMenuIndex = ((devMenuIndex + enc) % DEV_MENU_ITEMS + DEV_MENU_ITEMS) % DEV_MENU_ITEMS;
      if (b1) {
        if (devMenuIndex == 0) {
          enterEditor(SCR_DEV_LED);
          applyTestLeds();
        } else if (devMenuIndex == 1) {
          enterEditor(SCR_DEV_BUZZER);
        } else {
          ldrMin = 4095;
          ldrMax = 0;
          sampleLdr();
          screen = SCR_DEV_LDR;
        }
      } else if (b2) {
        screen = SCR_MENU;             // back to the main menu
      }
      break;

    case SCR_DEV_LED:                  // fields: Bright R G B
      if (editorNav(enc, b1, b2, 4)) {
        testOutputsOff();
        screen = SCR_DEV_MENU;
      } else if (enc) {
        int step = fastTurn ? (cursorPos == 0 ? 5 : 10) : 1;   // turn fast = bigger steps
        if (cursorPos == 0) testBright = constrain((int)testBright + enc * step, 0, 100);
        else testRGB[cursorPos - 1] = constrain((int)testRGB[cursorPos - 1] + enc * step, 0, 255);
        applyTestLeds();
      }
      break;

    case SCR_DEV_LDR:
      if (b1) {                        // reset min / max
        ldrMin = 4095;
        ldrMax = 0;
        sampleLdr();
      } else if (b2) {
        screen = SCR_DEV_MENU;
      }
      break;

    case SCR_DEV_BUZZER:               // fields: Buzzer Mode Freq
      if (editorNav(enc, b1, b2, 3)) {
        testOutputsOff();
        saveBuzzerSettings();          // mode + frequency are used by the alarm
        screen = SCR_DEV_MENU;
      } else if (enc) {
        if (cursorPos == 0) {          // right = ON, left = OFF
          testBuzzerOn = enc > 0;
          setBuzzer(testBuzzerOn);
        } else if (cursorPos == 1) {   // toggle Tone / DC
          buzzerDC = !buzzerDC;
          restartBuzzer();
        } else if (!buzzerDC) {        // frequency
          buzzerFreq = constrain((int)buzzerFreq + enc * (fastTurn ? 500 : 100), 200, 8000);
          restartBuzzer();
        }
      }
      break;
  }
}

void handleTimeouts() {
  uint32_t idle = millis() - lastInputMs;
  bool isMenu = screen == SCR_MENU || screen == SCR_DEV_MENU;
  bool isEdit = screen == SCR_SET_TIME || screen == SCR_SET_WAKE ||
                screen == SCR_DEV_LED || screen == SCR_DEV_BUZZER;
  if ((isMenu && idle > MENU_TIMEOUT_MS) || (isEdit && idle > EDIT_TIMEOUT_MS)) {
    if (screen == SCR_DEV_BUZZER) saveBuzzerSettings();
    testOutputsOff();
    screen = SCR_CLOCK;
    needRedraw = true;
  }
}

// ----------------------------------------------------------------------------
// Setup / loop
// ----------------------------------------------------------------------------
void setup() {
  dashSetup();                    // [DASH] USB serial for the web dashboard
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, LOW);
  pinMode(PIN_BTN1, INPUT);       // external 2k2 pull-ups
  pinMode(PIN_BTN2, INPUT);
  pinMode(PIN_ENC_A, INPUT);      // external 10k pull-ups
  pinMode(PIN_ENC_B, INPUT);
  pinMode(PIN_RTC_INT, INPUT);    // external 10k pull-up, open drain /IRQ
  analogReadResolution(12);

  strip.begin();
  ledsOff();

  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setClock(400000);

  display.begin(SSD1306_SWITCHCAPVCC, 0x3C, true, false);
  display.setTextColor(SSD1306_WHITE);
  display.cp437(true);
  splashStartMs = millis();
  drawSplash();

  loadSettings();
  rtcInit();
  if (rtcOk) {
    rtcSetAlarm(wakeHour, wakeMinute, alarmEnabled);
    rtcGetTime(now);
  }

  encPrev = (digitalRead(PIN_ENC_A) << 1) | digitalRead(PIN_ENC_B);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_A), encoderISR, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_B), encoderISR, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_RTC_INT), rtcISR, FALLING);
}

void loop() {
  uint32_t t = millis();

  dashLoop();                  // [DASH] commands, effects, live state (also during splash)

  if (screen == SCR_SPLASH) {
    readEncoder();             // discard input during the splash screen
    buttonPressed(btn1);
    buttonPressed(btn2);
    if (t - splashStartMs < SPLASH_MS) return;
    screen = SCR_CLOCK;
    lastInputMs = t;
    needRedraw = true;
  }

  // read the time a few times per second; redraw clock when the second changes
  static uint32_t lastRtcRead = 0;
  if (rtcOk && t - lastRtcRead >= 100) {
    lastRtcRead = t;
    uint8_t prevSec = now.second;
    rtcGetTime(now);
    if (now.second != prevSec && screen == SCR_CLOCK) needRedraw = true;
  }

  // live photoresistor values (no timeout on this screen, so you can watch it)
  static uint32_t lastLdr = 0;
  if (screen == SCR_DEV_LDR && t - lastLdr >= 200) {
    lastLdr = t;
    sampleLdr();
    needRedraw = true;
  }

  checkRtcAlarm();
  handleInput();
  handleTimeouts();
  updateAlarm();
  updateOledBrightness();

  if (needRedraw && !dashOverlayActive()) redraw();   // [DASH] keep a dashboard message on screen
}
