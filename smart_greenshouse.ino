// Smart Greenhouse Project

#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <DHT.h>
#include <TM1637Display.h>

const byte SOIL = A0, FLOAT_PIN = 2, TRIG = 4, ECHO = 5;
const byte ALERT = 6, DHT_PIN = 7, FAN_B = 8, FAN_A = 9;
const byte PUMP = 10, MUSIC = 11;
const byte WATER_OK_LEVEL = HIGH;

LiquidCrystal_I2C lcd(0x27, 16, 2);
DHT dht(DHT_PIN, DHT11);
TM1637Display digits(12, 13);

// Conditions to start the fan
int soilStart = 450, soilStop = 400;
int tempOn = 28, humidityOn = 75;

// Watering pulse duration & soil absorption time
const unsigned long PULSE_MS = 3000UL, SOAK_MS = 60000UL;

// Confirm dry soil &  prevent automatic cycles restarting too soon
const unsigned long DRY_CONFIRM_MS = 10000UL, COOLDOWN_MS = 300000UL;

// Limit total pump runtime to 30 seconds per one-hour window
const unsigned long HOUR_MS = 3600000UL, HOUR_BUDGET_MS = 30000UL;

// Limit watering attempts & keep the fan above its tested minimum speed.
const byte MAX_PULSES = 3;
const byte FAN_MIN_PWM = 200;

enum IrrigationState { IDLE, WATERING, SOAKING };
enum Fault { NONE, SOIL_FAULT, NO_RESPONSE, WATER_LOST, BUDGET };
IrrigationState irrigation = IDLE;
Fault fault = NONE;

// Automatic watering starts paused, track manual cycles and dry confirmation
bool autoPaused = true, manualCycle = false, dryPending = false;

// Track whether sensor readings and reservoir level allow operation
bool soilValid = false, climateValid = false;
bool climateAttempted = false, waterOK = false;

// Track the automatic cooldown and float confirmation timer
bool cooldownActive = false, reservoirTiming = false;

int soilRaw = 0, soilFiltered = 0;
byte soilSamples = 0, pulseCount = 0;
float temperature = 0, humidity = 0, distanceCm = -1;
unsigned long pulseStarted = 0, soakStarted = 0, dryStarted = 0;
unsigned long cooldownStarted = 0, reservoirSince = 0, hourStarted = 0;
unsigned long usedPumpMs = 0, soilReadAt = 0, climateReadAt = 0;
unsigned long sonarAt = 0, displayAt = 0, serialAt = 0;
byte missedEchoes = 0;

// Fan tracking
bool fanActive = false, fanBoost = false, fanTest = false;
byte fanPWM = 0;
unsigned long fanBoostAt = 0, fanTestAt = 0;

// Buzzer tracking
bool alertOn = false, personNear = false, haveAlerted = false;
unsigned long alertAt = 0, lastApproach = 0;
bool musicEnabled = false, notePlaying = false;
byte noteIndex = 0;
unsigned long noteAt = 0;
const unsigned int notes[] = {262, 330, 392, 523, 392, 330, 294, 262};

// Each button produces one short-release or long-hold event
struct Button {
  byte pin;
  bool previousRaw, stable, longSent;
  unsigned long changedAt, pressedAt;
};

Button buttons[3] = {
  {A1, HIGH, HIGH, false, 0, 0},
  {A2, HIGH, HIGH, false, 0, 0},
  {A3, HIGH, HIGH, false, 0, 0}
};

int menu = -1; // -1 normal, 0 start raw, 1 stop raw, 2 temperature, 3 humidity

void beep(unsigned long now) {
  digitalWrite(ALERT, HIGH);
  alertOn = true;
  alertAt = now;
}

void stopPulse(unsigned long now) {
  digitalWrite(PUMP, LOW);
  if (irrigation == WATERING) {
    usedPumpMs += now - pulseStarted;
  }
}

void cancelCycle(unsigned long now) {
  stopPulse(now);
  irrigation = IDLE;
  dryPending = false;
  cooldownActive = true;
  cooldownStarted = now;
}

// Stops irrigation because of a fault
void trip(Fault reason, unsigned long now) {
  cancelCycle(now);
  fault = reason;
  autoPaused = true;
  beep(now);
  Serial.print(F("FAULT: "));
  Serial.println((int)reason);
}

bool readyToWater(unsigned long now) {
  if (fault != NONE || !waterOK || !soilValid || menu != -1) return false;
  if (usedPumpMs + PULSE_MS > HOUR_BUDGET_MS) {
    trip(BUDGET, now);
    return false;
  }
  return true;
}

void startPulse(unsigned long now) {
  pulseStarted = now;
  irrigation = WATERING;
  pulseCount++;
  digitalWrite(PUMP, HIGH);
  Serial.println(F("Pump ON"));
}

// Handles a manual watering request
void requestWater(unsigned long now) {
  if (irrigation != IDLE) {
    Serial.println(F("Wait: watering or 60-second soak is still active."));
    return;
  }
  if (!readyToWater(now)) {
    Serial.print(F("Watering blocked. Water OK=")); Serial.print(waterOK);
    Serial.print(F(" Soil valid=")); Serial.print(soilValid);
    Serial.print(F(" Fault=")); Serial.print((int)fault);
    Serial.print(F(" Menu=")); Serial.println(menu);
    return;
  }
  manualCycle = true;
  pulseCount = 0;
  startPulse(now);
}


// Clears a fault when conditions allow
void resetFault(unsigned long now) {
  if (irrigation != IDLE || !waterOK || !soilValid) return;
  if (usedPumpMs + PULSE_MS > HOUR_BUDGET_MS) return;
  fault = NONE;
  autoPaused = true;
  Serial.println(F("Fault cleared: automatic irrigation remains paused."));
  beep(now);
}

// Checks the float switch
void updateWater(unsigned long now) {
  bool rawOK = digitalRead(FLOAT_PIN) == WATER_OK_LEVEL;
  if (!rawOK) {
    waterOK = false;
    reservoirTiming = false;
    if (irrigation != IDLE) trip(WATER_LOST, now);
  } else {
    if (!reservoirTiming) {
      reservoirTiming = true;
      reservoirSince = now;
    }
    if (now - reservoirSince >= 500UL) waterOK = true;
  }
}

// Reads, checks and smooths the soil signal
void updateSoil(unsigned long now) {
  if (now - soilReadAt < 500UL) return;
  soilReadAt = now;
  long sum = 0;
  for (byte i = 0; i < 10; i++) sum += analogRead(SOIL);
  soilRaw = sum / 10;
  // Detect very close signals
  if (soilRaw <= 5 || soilRaw >= 1018) {
    soilValid = false;
    soilSamples = 0;
    dryPending = false;
    if (fault == NONE) trip(SOIL_FAULT, now);
    return;
  }
  if (soilSamples == 0) soilFiltered = soilRaw;
  else soilFiltered = (3L * soilFiltered + soilRaw) / 4;
  if (soilSamples < 3) soilSamples++;
  soilValid = soilSamples >= 3;
}


// Controls the watering cycle
void updateIrrigation(unsigned long now) {
  if (now - hourStarted >= HOUR_MS) {
    // Keep an active pulse in the same accounting window until it ends
    if (irrigation != WATERING) {
      hourStarted = now;
      usedPumpMs = 0;
    }
  }
  if (cooldownActive && now - cooldownStarted >= COOLDOWN_MS) cooldownActive = false;

  if (irrigation == WATERING) {
    if (!waterOK) { trip(WATER_LOST, now); return; }
    if (!soilValid) { trip(SOIL_FAULT, now); return; }
    if (now - pulseStarted >= PULSE_MS) {
      stopPulse(now);
      Serial.println(F("Pump OFF - soaking for 60 seconds"));
      irrigation = SOAKING;
      soakStarted = now;
    }
    return;
  }

  if (irrigation == SOAKING) {
    if (now - soakStarted < SOAK_MS) return;
    if (manualCycle || soilFiltered <= soilStop) {
      cancelCycle(now);
    } else if (pulseCount >= MAX_PULSES) {
      trip(NO_RESPONSE, now);
    } else if (readyToWater(now)) {
      startPulse(now);
    }
    return;
  }

  if (autoPaused || menu != -1 || fault != NONE || !waterOK || !soilValid || cooldownActive) {
    dryPending = false;
    return;
  }

  // Require continuously dry soil for 10 seconds before starting
  if (soilFiltered >= soilStart) {
    if (!dryPending) { dryPending = true; dryStarted = now; }
    if (now - dryStarted >= DRY_CONFIRM_MS && readyToWater(now)) {
      manualCycle = false;
      pulseCount = 0;
      dryPending = false;
      startPulse(now);
    }
  } else dryPending = false;
}

// Read the DHT every 2 seconds when the pump is off
void updateClimate(unsigned long now) {
  if (irrigation == WATERING || now - climateReadAt < 2000UL) return;
  climateReadAt = now;
  climateAttempted = true;
  float t = dht.readTemperature(), h = dht.readHumidity();
  climateValid = !isnan(t) && !isnan(h);
  if (climateValid) { temperature = t; humidity = h; }
}

// Controls ventilation and speed.
void updateFan(unsigned long now) {
  if (fanTest && now - fanTestAt >= 3000UL) fanTest = false;
  byte wanted = 0;
  if (!climateValid && climateAttempted) wanted = 255;
  else if (climateValid) {
    if (!fanActive && (temperature >= tempOn || humidity >= humidityOn)) fanActive = true;
    if (fanActive && temperature <= tempOn - 2 && humidity <= humidityOn - 5) fanActive = false;
    
    // Increase ventilation in three levels as temperature or humidity rises.
    if (fanActive) {
      wanted = FAN_MIN_PWM;

      if (temperature >= tempOn + 2 || humidity >= humidityOn + 5) {
        wanted = 230;
      }

      if (temperature >= tempOn + 4 || humidity >= humidityOn + 10) {
        wanted = 255;
      }
    }
  }
  if (fanTest) wanted = 255;
  if (wanted > 0 && fanPWM == 0) { fanBoost = true; fanBoostAt = now; }
  if (wanted == 0 || now - fanBoostAt >= 500UL) fanBoost = false;
  fanPWM = wanted;
  digitalWrite(FAN_B, LOW);
  analogWrite(FAN_A, fanBoost ? 255 : wanted);
}

// Measures distance and triggers an entrance beep.
// Beep once when the door opens; re-arm when it closes.
void updateSonar(unsigned long now) {
  static bool doorOpen = false;
  static byte openReadings = 0;

  if (irrigation == WATERING || now - sonarAt < 120UL) return;
  sonarAt = now;

  digitalWrite(TRIG, LOW);
  delayMicroseconds(2);
  digitalWrite(TRIG, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG, LOW);

  unsigned long duration = pulseIn(ECHO, HIGH, 25000UL);

  if (duration == 0) {
    distanceCm = -1;
    openReadings = 0;
    return;
  }

  distanceCm = duration * 0.0343 / 2.0;

  if (distanceCm <= 15) {
    doorOpen = false;
    openReadings = 0;
  } else if (distanceCm > 20 && !doorOpen) {
    // Require three consecutive readings to reject brief fluctuations
    openReadings++;

    if (openReadings >= 3) {
      doorOpen = true;
      openReadings = 0;
      beep(millis());
    }
  } else {
    openReadings = 0;
  }
}

// Times the alert and plays the melody one note at a time.
void updateSound(unsigned long now) {
  if (alertOn && now - alertAt >= 150UL) {
    digitalWrite(ALERT, LOW);
    alertOn = false;
  }
  if (!musicEnabled) return;
  // Entrance and fault alerts take priority over music
  if (alertOn) {
    noTone(MUSIC);
    notePlaying = false;
    noteAt = now;
    return;
  }
  if (notePlaying && now - noteAt >= 250UL) {
    noTone(MUSIC);
    notePlaying = false;
    noteAt = now;
    noteIndex++;
  } else if (!notePlaying) {
    unsigned long pause = noteIndex >= 8 ? 10000UL : 80UL;
    if (now - noteAt >= pause) {
      if (noteIndex >= 8) noteIndex = 0;
      tone(MUSIC, notes[noteIndex]);
      notePlaying = true;
      noteAt = now;
    }
  }
}

void toggleMusic(unsigned long now) {
  musicEnabled = !musicEnabled;
  noTone(MUSIC);
  notePlaying = false;
  noteIndex = 0;
  noteAt = now;
}

// Reads a button and returns an action code: 0, 1, 2
byte buttonEvent(Button &b, unsigned long now) {
  bool raw = digitalRead(b.pin);
  byte event = 0;
  if (raw != b.previousRaw) { b.previousRaw = raw; b.changedAt = now; }
  if (now - b.changedAt >= 30UL && raw != b.stable) {
    b.stable = raw;
    if (raw == LOW) { b.pressedAt = now; b.longSent = false; }
    else if (!b.longSent) event = 1;
  }
  if (b.stable == LOW && !b.longSent && now - b.pressedAt >= 1200UL) {
    b.longSent = true;
    event = 2;
  }
  return event;
}

// Enables/disables automatic irrigation
void toggleAuto(unsigned long now) {
  if (irrigation != IDLE) {
    autoPaused = true;
    cancelCycle(now);
    return;
  }
  if (autoPaused && fault != NONE) return;
  autoPaused = !autoPaused;
  dryPending = false;
}

void changeSetting(int direction) {
  if (menu == 0) soilStart = constrain(soilStart + 10 * direction, soilStop + 20, 900);
  if (menu == 1) soilStop = constrain(soilStop + 10 * direction, 100, soilStart - 20);
  if (menu == 2) tempOn = constrain(tempOn + direction, 15, 40);
  if (menu == 3) humidityOn = constrain(humidityOn + 5 * direction, 30, 95);
  dryPending = false;
}

void updateButtons(unsigned long now) {
  byte b1 = buttonEvent(buttons[0], now);
  byte b2 = buttonEvent(buttons[1], now);
  byte b3 = buttonEvent(buttons[2], now);
  if (b1 == 2 && irrigation == IDLE) {
    menu = menu == -1 ? 0 : -1;
    dryPending = false;
  } else if (b1 == 1) {
    if (menu == -1) toggleAuto(now);
    else { menu++; if (menu > 3) menu = -1; }
  }
  if (menu != -1) {
    if (b2) changeSetting(1);
    if (b3) changeSetting(-1);
  } else {
    if (b2 == 1) requestWater(now);
    if (b2 == 2) resetFault(now);
    if (b3 == 1) toggleMusic(now);
  }
}

void updateSerial(unsigned long now) {
  if (Serial.available()) {
    char command = Serial.read();
    if (command == 'p') requestWater(now);
    if (command == 'a' && menu == -1) toggleAuto(now);
    if (command == 'r') resetFault(now);
    if (command == 'm') toggleMusic(now);
    if (command == 'b') beep(now);
    if (command == 'f') { fanTest = true; fanTestAt = now; }
  }
  if (irrigation == WATERING || now - serialAt < 2000UL) return;
  serialAt = now;
  Serial.print(F("Soil raw/filtered: ")); Serial.print(soilRaw); Serial.print('/'); Serial.print(soilFiltered);
  Serial.print(F(" | T: ")); if (climateValid) Serial.print(temperature); else Serial.print(F("ERR"));
  Serial.print(F(" | H: ")); if (climateValid) Serial.print(humidity); else Serial.print(F("ERR"));
  Serial.print(F(" | Water: ")); Serial.print(waterOK ? F("OK") : F("LOW"));
  Serial.print(F(" | Auto: ")); Serial.print(autoPaused ? F("PAUSED") : F("ON"));
  Serial.print(F(" | Cycle: ")); Serial.print((int)irrigation);
  Serial.print(F(" | Fault: ")); Serial.print((int)fault);
  Serial.print(F(" | Fan PWM: ")); Serial.print(fanPWM);
  Serial.print(F(" | Distance: ")); Serial.print(distanceCm);
  Serial.print(F(" | Pump ms/window: ")); Serial.println(usedPumpMs);
}

void showStatus(unsigned long now) {
  if (now - displayAt < 500UL) return;
  displayAt = now;
  char line[17];
  lcd.setCursor(0, 0); lcd.print(F("                "));
  lcd.setCursor(0, 1); lcd.print(F("                "));
  lcd.setCursor(0, 0);
  if (menu != -1) {
    if (menu == 0) lcd.print(F("Start soil raw"));
    if (menu == 1) lcd.print(F("Stop soil raw"));
    if (menu == 2) lcd.print(F("Fan on temp C"));
    if (menu == 3) lcd.print(F("Fan on RH %"));
    int value = menu == 0 ? soilStart : menu == 1 ? soilStop : menu == 2 ? tempOn : humidityOn;
    lcd.setCursor(0, 1); lcd.print(value); lcd.print(F(" +B2 -B3 >B1"));
  } else {
    if (climateValid) {
      lcd.print(F("T:")); lcd.print(temperature, 1);
      lcd.print(F(" H:")); lcd.print(humidity, 0); lcd.print('%');
    } else if (climateAttempted) lcd.print(F("DHT error FAN ON"));
    else lcd.print(F("Reading sensors"));
    lcd.setCursor(0, 1);
    if (!waterOK) lcd.print(F("LOW WATER"));
    else if (fault == SOIL_FAULT) lcd.print(F("SOIL SIGNAL ERR"));
    else if (fault == NO_RESPONSE) lcd.print(F("CHECK IRRIGATION"));
    else if (fault == WATER_LOST) lcd.print(F("WATER LOSS LOCK"));
    else if (fault == BUDGET) lcd.print(F("PUMP LIMIT LOCK"));
    else if (irrigation == WATERING) lcd.print(F("WATERING"));
    else {
      const char *state = irrigation == SOAKING ? "SOAK" : autoPaused ? "PAUSE" : "AUTO";
      snprintf(line, sizeof(line), "S:%d %s F:%d", soilFiltered, state, fanPWM > 0);
      lcd.print(line);
    }
  }
  if (soilValid) digits.showNumberDec(soilFiltered);
  else {
    const uint8_t dashes[] = {0x40, 0x40, 0x40, 0x40};
    digits.setSegments(dashes);
  }
}

void setup() {
  const byte outputs[] = {PUMP, FAN_A, FAN_B, ALERT, MUSIC, TRIG};
  for (byte i = 0; i < 6; i++) {
    digitalWrite(outputs[i], LOW);
    pinMode(outputs[i], OUTPUT);
  }
  pinMode(ECHO, INPUT);
  pinMode(FLOAT_PIN, INPUT_PULLUP);
  for (byte i = 0; i < 3; i++) pinMode(buttons[i].pin, INPUT_PULLUP);
  Serial.begin(9600);
  Wire.begin();
  Wire.setWireTimeout(25000UL, true);
  lcd.init(); lcd.backlight();
  lcd.print(F("Greenhouse ready"));
  lcd.setCursor(0, 1); lcd.print(F("AUTO PAUSED"));
  digits.setBrightness(2);
  digits.clear();
  dht.begin();
  hourStarted = millis();
  Serial.println(F("Ready. Auto PAUSED. p=pulse a=auto f=fan b=beep m=music r=reset fault"));
}

void loop() {
  unsigned long now = millis();
  updateWater(now);
  updateIrrigation(millis());
  updateSoil(millis());
  updateButtons(now);
  updateSerial(now);
  updateIrrigation(millis());
  updateClimate(millis());
  updateFan(millis());
  updateSonar(millis());
  updateSound(millis());
  showStatus(millis());
}
