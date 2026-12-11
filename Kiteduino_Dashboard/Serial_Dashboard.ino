/*
  Serial_Dashboard.ino – USB link between the Kiteduino and the web dashboard
  ===========================================================================

  The browser (Chrome / Edge, Web Serial) opens the ESP32-C3's USB port at
  115200 baud. Every message is one line of text ending with '\n'.

  Browser -> board: plain text commands
    hello                       board info (pins, firmware version)
    ping                        keep the link alive (the page sends it every 1.5 s)
    state                       send the live state immediately
    stop                        all outputs off (LEDs, buzzer, alarm)

    led fill R G B BRIGHT       whole strip one colour, BRIGHT 0..100 %
    led px I R G B BRIGHT       one pixel (0..14), others stay as they are
    led fx rainbow|chase|sunrise|breathe [BRIGHT]
    led off

    buz beep MS                 beep for MS milliseconds (max 5000)
    buz off
    buz mode tone|dc            saved in NVS, also used by the alarm
    buz freq HZ                 200..8000, saved in NVS

    time YYYY MM DD hh mm ss    set the RTC (the page sends the PC time)
    alarm HH MM                 set wake-up time (saved)
    alarm on|off                enable / disable the alarm (saved)
    alarm test                  start the sunrise now
    alarm stop                  stop a running alarm

    oled msg TEXT               show TEXT on the OLED for 6 s
    oled clear                  back to the normal screen

    input b1|b2|cw|ccw          virtual button 1 / button 2 / encoder turn
                                (remote control of the on-device menu)
    i2c scan                    list the I2C addresses on the bus

  Board -> browser: one JSON object per line
    {"t":"hello", ...}          answer to hello
    {"t":"state", ...}          live state, every 200 ms while the page is connected
    {"t":"evt","src":"b1","v":1}  button / encoder events, as they happen
    {"t":"ack","cmd":"led","ok":true,"msg":"..."}   answer to every command
    {"t":"i2c","addr":[50,60]}  scan result (decimal addresses)

  Telemetry is only sent while the page is connected (a command arrived during
  the last 4 s), so the alarm clock never waits on an unconnected USB port.
*/

#define DASH_FW_VERSION      "1.0.0"
#define DASH_BAUD            115200
#define DASH_LINK_TIMEOUT_MS 4000
#define DASH_STATE_MS        200
#define DASH_OVERLAY_MS      6000
#define DASH_MAX_BEEP_MS     5000

#define DASH_FX_NONE     0
#define DASH_FX_RAINBOW  1
#define DASH_FX_CHASE    2
#define DASH_FX_SUNRISE  3
#define DASH_FX_BREATHE  4

static char     dashLine[96];
static uint8_t  dashLen = 0;
static uint32_t dashLastRx = 0;
static uint32_t dashLastState = 0;
static bool     dashWasLinked = false;

// live input bookkeeping
static int32_t  dashEncTotal = 0;
static uint32_t dashCountB1 = 0, dashCountB2 = 0;
static int      dashRemoteEnc = 0;
static bool     dashRemoteB1 = false, dashRemoteB2 = false;

// LED effects
static uint8_t  dashFx = DASH_FX_NONE;
static uint8_t  dashFxBright = 40;           // 0..100 %
static uint32_t dashFxStart = 0, dashFxLast = 0;
static uint8_t  dashColor[3] = {0, 0, 0};    // last colour set by the page (unscaled)
static uint8_t  dashColorBright = 0;

// buzzer beep
static uint32_t dashBeepUntil = 0;

// OLED message
static uint32_t dashOverlayUntil = 0;

// ----------------------------------------------------------------------------
// Helpers
// ----------------------------------------------------------------------------
bool dashLinked() {
  return dashLastRx != 0 && millis() - dashLastRx < DASH_LINK_TIMEOUT_MS;
}

void dashAck(const char *cmd, bool ok, const char *msg) {
  Serial.printf("{\"t\":\"ack\",\"cmd\":\"%s\",\"ok\":%s,\"msg\":\"%s\"}\n",
                cmd, ok ? "true" : "false", msg);
}

const char *dashScreenName() {
  switch (screen) {
    case SCR_SPLASH:     return "splash";
    case SCR_CLOCK:      return "clock";
    case SCR_MENU:       return "menu";
    case SCR_SET_TIME:   return "set_time";
    case SCR_SET_WAKE:   return "set_wake";
    case SCR_DEV_MENU:   return "dev_menu";
    case SCR_DEV_LED:    return "dev_led";
    case SCR_DEV_BUZZER: return "dev_buzzer";
    case SCR_DEV_LDR:    return "dev_ldr";
  }
  return "?";
}

const char *dashFxName() {
  switch (dashFx) {
    case DASH_FX_RAINBOW: return "rainbow";
    case DASH_FX_CHASE:   return "chase";
    case DASH_FX_SUNRISE: return "sunrise";
    case DASH_FX_BREATHE: return "breathe";
  }
  return dashColorBright ? "solid" : "off";
}

uint8_t dashScale(uint8_t v, uint8_t brightPct) {
  return (uint16_t)v * brightPct / 100;
}

// ----------------------------------------------------------------------------
// Hooks called from the main sketch
// ----------------------------------------------------------------------------
void dashSetup() {
  Serial.begin(DASH_BAUD);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);   // never block the clock when no PC is listening
#endif
}

// stop everything the dashboard switched on (called by testOutputsOff())
void dashStopOutputs() {
  dashFx = DASH_FX_NONE;
  dashColorBright = 0;
  if (dashBeepUntil) {
    dashBeepUntil = 0;
    setBuzzer(false);
  }
}

bool dashOverlayActive() {
  return dashOverlayUntil != 0;
}

void dashClearOverlay() {
  if (!dashOverlayUntil) return;
  dashOverlayUntil = 0;
  needRedraw = true;
}

void dashReportInput(int enc, bool b1, bool b2) {
  if (enc) dashEncTotal += enc;
  if (b1) dashCountB1++;
  if (b2) dashCountB2++;
  if (!dashLinked()) return;
  if (enc) Serial.printf("{\"t\":\"evt\",\"src\":\"enc\",\"v\":%d,\"pos\":%ld}\n", enc, (long)dashEncTotal);
  if (b1)  Serial.printf("{\"t\":\"evt\",\"src\":\"b1\",\"v\":1,\"n\":%lu}\n", (unsigned long)dashCountB1);
  if (b2)  Serial.printf("{\"t\":\"evt\",\"src\":\"b2\",\"v\":1,\"n\":%lu}\n", (unsigned long)dashCountB2);
}

void dashMergeRemoteInput(int &enc, bool &b1, bool &b2) {
  enc += dashRemoteEnc;
  b1 = b1 || dashRemoteB1;
  b2 = b2 || dashRemoteB2;
  dashRemoteEnc = 0;
  dashRemoteB1 = dashRemoteB2 = false;
}

// ----------------------------------------------------------------------------
// Live state
// ----------------------------------------------------------------------------
void dashSendState() {
  static const char *phases[] = {"idle", "sunrise", "ringing"};
  int ldr = analogRead(PIN_LDR);
  int ldrMv = analogReadMilliVolts(PIN_LDR);
  Serial.printf(
    "{\"t\":\"state\",\"up\":%lu,\"rtc\":%s,"
    "\"time\":\"%04u-%02u-%02uT%02u:%02u:%02u\","
    "\"alarm\":{\"en\":%s,\"h\":%u,\"m\":%u,\"phase\":\"%s\"},"
    "\"screen\":\"%s\",\"oledDim\":%s,\"overlay\":%s,"
    "\"ldr\":{\"raw\":%d,\"mv\":%d,\"dark\":%d},"
    "\"btn\":[%d,%d],\"cnt\":[%lu,%lu],\"enc\":%ld,"
    "\"buz\":{\"on\":%s,\"dc\":%s,\"f\":%u},"
    "\"led\":{\"fx\":\"%s\",\"b\":%u,\"c\":[%u,%u,%u]},"
    "\"heap\":%lu}\n",
    (unsigned long)(millis() / 1000), rtcOk ? "true" : "false",
    now.year, now.month, now.day, now.hour, now.minute, now.second,
    alarmEnabled ? "true" : "false", wakeHour, wakeMinute, phases[alarmPhase],
    dashScreenName(), oledDimmed ? "true" : "false", dashOverlayActive() ? "true" : "false",
    ldr, ldrMv, LDR_DARK_LEVEL,
    digitalRead(PIN_BTN1) == LOW, digitalRead(PIN_BTN2) == LOW,
    (unsigned long)dashCountB1, (unsigned long)dashCountB2, (long)dashEncTotal,
    buzzerOn ? "true" : "false", buzzerDC ? "true" : "false", buzzerFreq,
    dashFxName(), dashFx ? dashFxBright : dashColorBright,
    dashColor[0], dashColor[1], dashColor[2],
    (unsigned long)ESP.getFreeHeap());
}

void dashSendHello() {
  Serial.printf(
    "{\"t\":\"hello\",\"fw\":\"kiteduino-dashboard\",\"ver\":\"%s\","
    "\"board\":\"Kiteduino v3\",\"mcu\":\"ESP32-C3\",\"leds\":%d,"
    "\"pins\":{\"sda\":%d,\"scl\":%d,\"rtcInt\":%d,\"leds\":%d,\"buzzer\":%d,"
    "\"btn1\":%d,\"btn2\":%d,\"encA\":%d,\"encB\":%d,\"ldr\":%d},"
    "\"build\":\"%s %s\"}\n",
    DASH_FW_VERSION, NUM_LEDS,
    PIN_SDA, PIN_SCL, PIN_RTC_INT, PIN_LEDS, PIN_BUZZER,
    PIN_BTN1, PIN_BTN2, PIN_ENC_A, PIN_ENC_B, PIN_LDR,
    __DATE__, __TIME__);
}

// ----------------------------------------------------------------------------
// LED effects (non-blocking)
// ----------------------------------------------------------------------------
void dashUpdateFx() {
  if (dashFx == DASH_FX_NONE || alarmPhase != ALARM_IDLE) return;
  uint32_t t = millis();
  if (t - dashFxLast < 20) return;
  dashFxLast = t;
  uint32_t el = t - dashFxStart;
  uint8_t v = (uint16_t)255 * dashFxBright / 100;

  switch (dashFx) {
    case DASH_FX_RAINBOW:
      for (int i = 0; i < NUM_LEDS; i++) {
        uint16_t hue = (el * 20) + i * (65536UL / NUM_LEDS);
        strip.setPixelColor(i, strip.gamma32(strip.ColorHSV(hue, 255, v)));
      }
      break;
    case DASH_FX_CHASE: {
      int head = (el / 80) % NUM_LEDS;
      strip.clear();
      for (int k = 0; k < 4; k++) {
        int i = (head - k + NUM_LEDS) % NUM_LEDS;
        uint8_t f = v >> k;                        // fading tail
        strip.setPixelColor(i, strip.ColorHSV((el * 8) & 0xFFFF, 255, f));
      }
      break;
    }
    case DASH_FX_SUNRISE: {                       // the real alarm fade, looped
      float p = (float)(el % ((SUNRISE_SECONDS + 2) * 1000UL)) / (SUNRISE_SECONDS * 1000.0f);
      showSunrise(p);
      return;
    }
    case DASH_FX_BREATHE: {
      float s = (sinf(el / 600.0f) + 1.0f) * 0.5f;
      uint8_t b = (uint8_t)(dashFxBright * s);
      strip.fill(strip.Color(dashScale(dashColor[0], b), dashScale(dashColor[1], b),
                             dashScale(dashColor[2], b)));
      break;
    }
  }
  strip.show();
}

// ----------------------------------------------------------------------------
// OLED message
// ----------------------------------------------------------------------------
void dashShowMessage(const char *msg) {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  printCentered("DASHBOARD", 0, 1);
  display.drawFastHLine(0, 10, 128, SSD1306_WHITE);
  size_t n = strlen(msg);
  display.setTextSize(n <= 20 ? 2 : 1);
  display.setTextWrap(true);
  display.setCursor(0, 18);
  display.print(msg);
  display.display();
  if (oledDimmed) setOledContrast(0xCF);
  oledDimmed = false;
  dashOverlayUntil = millis() + DASH_OVERLAY_MS;
}

// ----------------------------------------------------------------------------
// Command parser
// ----------------------------------------------------------------------------
bool dashAlarmBusy(const char *cmd) {
  if (alarmPhase == ALARM_IDLE) return false;
  dashAck(cmd, false, "alarm is running - stop it first");
  return true;
}

void dashHandleLine(char *line) {
  size_t total = strlen(line);
  char *cmd = strtok(line, " ");
  if (!cmd) return;
  char *a = strtok(NULL, " ");
  // remaining text after the 2nd word (for "oled msg ..."), NULL if there is none
  char *rest = (a && (size_t)(a - line) + strlen(a) + 1 < total) ? a + strlen(a) + 1 : NULL;

  if (!strcmp(cmd, "hello")) { dashSendHello(); dashSendState(); return; }
  if (!strcmp(cmd, "ping"))  return;
  if (!strcmp(cmd, "state")) { dashSendState(); return; }

  if (!strcmp(cmd, "stop")) {
    if (alarmPhase != ALARM_IDLE) stopAlarm();
    testOutputsOff();
    dashAck("stop", true, "all outputs off");
    return;
  }

  // ---- LEDs ---------------------------------------------------------------
  if (!strcmp(cmd, "led") && a) {
    if (dashAlarmBusy("led")) return;
    int v[5] = {0, 0, 0, 0, 0};
    if (!strcmp(a, "fill")) {
      for (int i = 0; i < 4; i++) { char *p = strtok(NULL, " "); v[i] = p ? atoi(p) : 0; }
      dashFx = DASH_FX_NONE;
      for (int i = 0; i < 3; i++) dashColor[i] = constrain(v[i], 0, 255);
      dashColorBright = constrain(v[3], 0, 100);
      strip.fill(strip.Color(dashScale(dashColor[0], dashColorBright),
                             dashScale(dashColor[1], dashColorBright),
                             dashScale(dashColor[2], dashColorBright)));
      strip.show();
      dashAck("led", true, "colour set");
    } else if (!strcmp(a, "px")) {
      for (int i = 0; i < 5; i++) { char *p = strtok(NULL, " "); v[i] = p ? atoi(p) : 0; }
      if (v[0] < 0 || v[0] >= NUM_LEDS) { dashAck("led", false, "pixel out of range"); return; }
      dashFx = DASH_FX_NONE;
      uint8_t b = constrain(v[4], 0, 100);
      if (!dashColorBright) dashColorBright = b;
      strip.setPixelColor(v[0], strip.Color(dashScale(constrain(v[1], 0, 255), b),
                                            dashScale(constrain(v[2], 0, 255), b),
                                            dashScale(constrain(v[3], 0, 255), b)));
      strip.show();
      dashAck("led", true, "pixel set");
    } else if (!strcmp(a, "fx")) {
      char *name = strtok(NULL, " ");
      char *br = strtok(NULL, " ");
      if (br) dashFxBright = constrain(atoi(br), 0, 100);
      uint8_t fx = DASH_FX_NONE;
      if (name && !strcmp(name, "rainbow")) fx = DASH_FX_RAINBOW;
      else if (name && !strcmp(name, "chase")) fx = DASH_FX_CHASE;
      else if (name && !strcmp(name, "sunrise")) fx = DASH_FX_SUNRISE;
      else if (name && !strcmp(name, "breathe")) {
        fx = DASH_FX_BREATHE;
        if (!dashColor[0] && !dashColor[1] && !dashColor[2]) { dashColor[0] = 255; dashColor[1] = 120; dashColor[2] = 40; }
      }
      if (fx == DASH_FX_NONE) { dashAck("led", false, "unknown effect"); return; }
      dashFx = fx;
      dashFxStart = millis();
      dashAck("led", true, dashFxName());
    } else if (!strcmp(a, "off")) {
      dashFx = DASH_FX_NONE;
      dashColorBright = 0;
      ledsOff();
      dashAck("led", true, "strip off");
    } else {
      dashAck("led", false, "use fill | px | fx | off");
    }
    return;
  }

  // ---- Buzzer -------------------------------------------------------------
  if (!strcmp(cmd, "buz") && a) {
    if (!strcmp(a, "beep")) {
      if (dashAlarmBusy("buz")) return;
      char *p = strtok(NULL, " ");
      uint32_t ms = constrain(p ? atoi(p) : 300, 20, DASH_MAX_BEEP_MS);
      setBuzzer(true);
      dashBeepUntil = millis() + ms;
      if (!dashBeepUntil) dashBeepUntil = 1;
      dashAck("buz", true, "beep");
    } else if (!strcmp(a, "off")) {
      dashBeepUntil = 0;
      if (alarmPhase == ALARM_IDLE) setBuzzer(false);
      dashAck("buz", true, "off");
    } else if (!strcmp(a, "mode")) {
      char *p = strtok(NULL, " ");
      if (!p) { dashAck("buz", false, "tone or dc"); return; }
      buzzerDC = !strcmp(p, "dc");
      saveBuzzerSettings();
      restartBuzzer();
      dashAck("buz", true, buzzerDC ? "mode DC (saved)" : "mode tone (saved)");
    } else if (!strcmp(a, "freq")) {
      char *p = strtok(NULL, " ");
      buzzerFreq = constrain(p ? atoi(p) : BUZZER_FREQ_HZ, 200, 8000);
      saveBuzzerSettings();
      restartBuzzer();
      dashAck("buz", true, "frequency saved");
    } else {
      dashAck("buz", false, "use beep | off | mode | freq");
    }
    needRedraw = true;
    return;
  }

  // ---- Time ---------------------------------------------------------------
  if (!strcmp(cmd, "time") && a) {
    if (!rtcOk) { dashAck("time", false, "RTC not found"); return; }
    int v[6]; v[0] = atoi(a);
    for (int i = 1; i < 6; i++) { char *p = strtok(NULL, " "); v[i] = p ? atoi(p) : -1; }
    if (v[0] < 2000 || v[0] > 2099 || v[1] < 1 || v[1] > 12 || v[2] < 1 ||
        v[2] > daysInMonth(v[1], v[0]) || v[3] < 0 || v[3] > 23 ||
        v[4] < 0 || v[4] > 59 || v[5] < 0 || v[5] > 59) {
      dashAck("time", false, "invalid date / time");
      return;
    }
    DateTime dt;
    dt.year = v[0]; dt.month = v[1]; dt.day = v[2];
    dt.hour = v[3]; dt.minute = v[4]; dt.second = v[5];
    rtcSetTime(dt);
    rtcGetTime(now);
    needRedraw = true;
    dashAck("time", true, "RTC set");
    return;
  }

  // ---- Alarm --------------------------------------------------------------
  if (!strcmp(cmd, "alarm") && a) {
    if (!strcmp(a, "on") || !strcmp(a, "off")) {
      alarmEnabled = !strcmp(a, "on");
      saveSettings();
      dashAck("alarm", true, alarmEnabled ? "alarm on" : "alarm off");
    } else if (!strcmp(a, "test")) {
      if (alarmPhase == ALARM_IDLE) startAlarm();
      dashAck("alarm", true, "sunrise started");
    } else if (!strcmp(a, "stop")) {
      if (alarmPhase != ALARM_IDLE) stopAlarm();
      dashAck("alarm", true, "alarm stopped");
    } else {
      char *m = strtok(NULL, " ");
      int hh = atoi(a), mm = m ? atoi(m) : -1;
      if (!isdigit((unsigned char)a[0]) || hh < 0 || hh > 23 || mm < 0 || mm > 59) {
        dashAck("alarm", false, "use: alarm HH MM | on | off | test | stop");
        return;
      }
      wakeHour = hh;
      wakeMinute = mm;
      saveSettings();
      dashAck("alarm", true, "wake-up time saved");
    }
    needRedraw = true;
    return;
  }

  // ---- OLED ---------------------------------------------------------------
  if (!strcmp(cmd, "oled") && a) {
    if (!strcmp(a, "msg") && rest && *rest) {
      dashShowMessage(rest);
      dashAck("oled", true, "message shown");
    } else if (!strcmp(a, "clear")) {
      dashClearOverlay();
      dashAck("oled", true, "cleared");
    } else {
      dashAck("oled", false, "use: oled msg TEXT | oled clear");
    }
    return;
  }

  // ---- Virtual input ------------------------------------------------------
  if (!strcmp(cmd, "input") && a) {
    if (!strcmp(a, "b1")) dashRemoteB1 = true;
    else if (!strcmp(a, "b2")) dashRemoteB2 = true;
    else if (!strcmp(a, "cw")) dashRemoteEnc++;
    else if (!strcmp(a, "ccw")) dashRemoteEnc--;
    else { dashAck("input", false, "b1 | b2 | cw | ccw"); return; }
    lastInputMs = millis();
    dashAck("input", true, a);
    return;
  }

  // ---- I2C scan -----------------------------------------------------------
  if (!strcmp(cmd, "i2c")) {
    Serial.print("{\"t\":\"i2c\",\"addr\":[");
    bool first = true;
    for (uint8_t addr = 1; addr < 127; addr++) {
      Wire.beginTransmission(addr);
      if (Wire.endTransmission() == 0) {
        Serial.printf("%s%u", first ? "" : ",", addr);
        first = false;
      }
    }
    Serial.println("]}");
    return;
  }

  dashAck(cmd, false, "unknown command");
}

// ----------------------------------------------------------------------------
// Main hook
// ----------------------------------------------------------------------------
void dashLoop() {
  // read complete lines
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      dashLine[dashLen] = 0;
      dashLastRx = millis();
      if (dashLastRx == 0) dashLastRx = 1;
      if (dashLen) dashHandleLine(dashLine);
      dashLen = 0;
    } else if (dashLen < sizeof(dashLine) - 1) {
      dashLine[dashLen++] = c;
    }
  }

  uint32_t t = millis();

  // the page went away: switch off what it had switched on
  bool linked = dashLinked();
  if (dashWasLinked && !linked) {
    if (alarmPhase == ALARM_IDLE && (dashFx || dashColorBright)) ledsOff();
    dashStopOutputs();
  }
  dashWasLinked = linked;

  if (dashBeepUntil && (int32_t)(t - dashBeepUntil) >= 0) {
    dashBeepUntil = 0;
    if (alarmPhase == ALARM_IDLE) setBuzzer(false);
  }

  if (dashOverlayUntil && (int32_t)(t - dashOverlayUntil) >= 0) dashClearOverlay();

  dashUpdateFx();

  if (linked && t - dashLastState >= DASH_STATE_MS) {
    dashLastState = t;
    dashSendState();
  }
}
