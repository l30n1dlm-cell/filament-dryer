// ============================================================
//  Сушилка филамента — v10.1
//  Изменения vs v10:
//    - Исправлена инициализация SHT31 в setup():
//      добавлен delay(500) + read() перед проверкой isnan()
//      (без read() библиотека возвращала NAN и датчики
//       помечались как нерабочие → показания -45C / 0%)
// ============================================================

#include <U8g2lib.h>
#include <EncButton.h>
#include <EEPROM.h>
#include <Ticker.h>
#include <Wire.h>
#include "SHT31.h"

// ========== ДАТЧИКИ ==========
SHT31 sht31_1(0x44);   // ADR → GND или висит
SHT31 sht31_2(0x45);   // ADR → 3.3V

// ========== WATCHDOG ==========
Ticker wdtTicker;
volatile bool wdtFlag = false;
void IRAM_ATTR wdtFeed() { wdtFlag = true; }

// ========== EEPROM ==========
#define EEPROM_SIZE        16
#define EEPROM_MAGIC_ADDR  0
#define EEPROM_PROFILE     1
#define EEPROM_TEMP        2
#define EEPROM_TIME        3
#define EEPROM_HUMIDITY    4
#define EEPROM_MAGIC_VAL   0xAC   // новая магия — сброс при первом запуске

// ========== ПИНЫ ==========
U8G2_SSD1306_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE);
EncButton eb(D6, D5, D0);  // CLK, DT, SW

#define PIN_HEATER   D8   // GPIO15 — нагреватель (IRLZ44N или XY-MOS)
#define PIN_FAN      D7   // GPIO13 — основной вентилятор (ON/OFF, IRLZ44N)
#define PIN_EXHAUST  D4   // GPIO2  — вытяжной вентилятор (IRLZ44N)

// ========== КОНСТАНТЫ ==========
#define HARD_LIMIT_TEMP        80
#define TEMP_READY_DELTA        1
#define COOLDOWN_SECONDS      120
#define SLEEP_AFTER_MS      60000
#define FAN_PAUSE_PERCENT      30

// Умная остановка по влажности
#define HUMIDITY_STABLE_TIME  1200000UL   // 20 мин
#define HUMIDITY_STABLE_DELTA 1.0
#define HUMIDITY_LOW_TIME      600000UL   // 10 мин

// Вытяжной вентилятор
#define EXHAUST_INTERVAL_MS  1500000UL   // каждые 25 минут в DRYING
#define EXHAUST_ON_MS            7000UL  // 7 секунд в DRYING
#define EXHAUST_COOLDOWN_MS     30000UL  // 30 секунд в COOLDOWN

// ========== СОСТОЯНИЯ ==========
enum State {
  MENU, SET_TEMP, SET_TIME, SET_HUMIDITY, READY,
  HEATING, DRYING, PAUSED,
  COOLDOWN, DONE, ERROR_STATE, SLEEP
};
State currentState = MENU;

// ========== ПРИЧИНА ОСТАНОВКИ ==========
enum StopReason { STOP_NONE, STOP_TIMER, STOP_HUMIDITY_LOW, STOP_HUMIDITY_STABLE };
StopReason stopReason = STOP_NONE;

// ========== КОДЫ ОШИБОК ==========
enum ErrorCode { ERR_NONE, ERR_SENSOR, ERR_OVERHEAT, ERR_NO_HEAT };
ErrorCode currentError = ERR_NONE;

// Forward declarations
void triggerError(ErrorCode err);
bool checkHumidityStop();
void setProfileDefaults();
void eepromSave();
void drawHumidityScreen();
void controlHeater(int percent);

// ========== ПРОФИЛИ ==========
struct Profile {
  const char* name;
  int defaultTemp;
  int minTemp;
  int maxTemp;
  int defaultHours;
};

const Profile profiles[] = {
  {"PLA",    45, 40, 50, 4},
  {"PETG",   60, 50, 70, 5},
  {"CUSTOM", 45, 35, 80, 4}
};
const int profileCount = 3;
int currentProfile = 0;

// ========== НАСТРОЙКИ СЕАНСА ==========
int  targetTemp      = 45;
int  targetTimeHours = 4;
int  humidityTarget  = 10;
long remainingSeconds  = 0;
long cooldownSeconds   = COOLDOWN_SECONDS;

// ========== ДАТЧИК ==========
float currentTemp     = 22.0;
float currentHumidity = 55.0;
bool  sensorOk        = true;
bool  sensor1Ok       = false;
bool  sensor2Ok       = false;

// ========== УПРАВЛЕНИЕ ==========
int heaterPercent = 0;
int fanPercent    = 0;

// ========== ИНТЕРВАЛЬНОЕ УПРАВЛЕНИЕ НАГРЕВАТЕЛЕМ ==========
unsigned long heaterTimer = 0;
bool heaterState = false;

// ========== ТАЙМЕРЫ ==========
unsigned long doneTime          = 0;
unsigned long noHeatCheckStart  = 0;
float         tempAtNoHeatCheck = 0;
bool          noHeatCheckActive = false;

unsigned long humidityLowSince       = 0;
bool          humidityLowActive      = false;
unsigned long humidityStableCheck    = 0;
float         humidityAtStableCheck  = 0;

bool needRedraw       = true;
bool fanCooldownActive = false;
unsigned long fanCooldownEnd = 0;
bool serialOverride   = false;

// ========== ВЫТЯЖНОЙ ВЕНТИЛЯТОР ==========
bool          exhaustOn           = false;
unsigned long exhaustOnStart      = 0;
unsigned long exhaustLastInterval = 0;
bool          exhaustCooldownDone = false;  // один раз за COOLDOWN

// ==========================================
void eepromSave() {
  EEPROM.write(EEPROM_MAGIC_ADDR, EEPROM_MAGIC_VAL);
  EEPROM.write(EEPROM_PROFILE,  (uint8_t)currentProfile);
  EEPROM.write(EEPROM_TEMP,     (uint8_t)targetTemp);
  EEPROM.write(EEPROM_TIME,     (uint8_t)targetTimeHours);
  EEPROM.write(EEPROM_HUMIDITY, (uint8_t)humidityTarget);
  EEPROM.commit();
  Serial.println(F("EEPROM сохранено"));
}

void eepromLoad() {
  EEPROM.begin(EEPROM_SIZE);
  if (EEPROM.read(EEPROM_MAGIC_ADDR) == EEPROM_MAGIC_VAL) {
    currentProfile  = constrain(EEPROM.read(EEPROM_PROFILE),  0, profileCount - 1);
    targetTemp      = constrain(EEPROM.read(EEPROM_TEMP),     35, HARD_LIMIT_TEMP);
    targetTimeHours = constrain(EEPROM.read(EEPROM_TIME),     1,  12);
    humidityTarget  = constrain(EEPROM.read(EEPROM_HUMIDITY), 5,  30);
    Serial.println(F("EEPROM загружено"));
  } else {
    setProfileDefaults();
    humidityTarget = 10;
    eepromSave();
    Serial.println(F("EEPROM первый запуск — дефолты"));
  }
}

// ==========================================
void setup() {
  Serial.begin(115200);

  pinMode(PIN_HEATER,  OUTPUT);
  pinMode(PIN_FAN,     OUTPUT);
  pinMode(PIN_EXHAUST, OUTPUT);
  digitalWrite(PIN_HEATER,  LOW);
  digitalWrite(PIN_FAN,     LOW);
  digitalWrite(PIN_EXHAUST, LOW);

  analogWriteFreq(25);  // для нагревателя (интервальное управление)

  pinMode(D5, INPUT_PULLUP);
  pinMode(D6, INPUT_PULLUP);
  pinMode(D0, INPUT_PULLUP);

  u8g2.begin();
  u8g2.enableUTF8Print();
  eb.setHoldTimeout(1000);
  eb.setDebTimeout(50);

  Wire.begin();
  Wire.setClock(100000);

  // --- Датчик 1: SHT31 адрес 0x44 ---
  sht31_1.begin();
  delay(500);
  sht31_1.read();
  if (!isnan(sht31_1.getTemperature())) {
    sensor1Ok = true;
    Serial.println(F("SHT31 #1 (0x44) OK"));
  } else {
    Serial.println(F("SHT31 #1 (0x44) не найден"));
  }

  // --- Датчик 2: SHT31 адрес 0x45 ---
  sht31_2.begin();
  delay(500);
  sht31_2.read();
  if (!isnan(sht31_2.getTemperature())) {
    sensor2Ok = true;
    Serial.println(F("SHT31 #2 (0x45) OK"));
  } else {
    Serial.println(F("SHT31 #2 (0x45) не найден"));
  }

  sensorOk = sensor1Ok || sensor2Ok;

  eepromLoad();

  wdtTicker.attach(4, wdtFeed);
  ESP.wdtEnable(8000);

  Serial.println(F("Сушилка v10.1 — fix SHT31 init"));
  needRedraw = true;
}

// ==========================================
// SERIAL КОМАНДЫ
// fan 0..100 / heat 0..100 / exhaust on/off / auto
// ==========================================
void handleSerial() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();

  if (cmd.startsWith(F("fan "))) {
    int val = cmd.substring(4).toInt();
    val = constrain(val, 0, 100);
    serialOverride = true;
    digitalWrite(PIN_FAN, val > 0 ? HIGH : LOW);
    Serial.print(F("Вентилятор -> ")); Serial.print(val); Serial.println(F("% [ручное]"));
  }
  else if (cmd.startsWith(F("heat "))) {
    int val = cmd.substring(5).toInt();
    val = constrain(val, 0, 100);
    serialOverride = true;
    controlHeater(val);
    Serial.print(F("Нагреватель -> ")); Serial.print(val); Serial.println(F("% [ручное]"));
  }
  else if (cmd == F("exhaust on")) {
    digitalWrite(PIN_EXHAUST, HIGH);
    Serial.println(F("Вытяжка ON [ручное]"));
  }
  else if (cmd == F("exhaust off")) {
    digitalWrite(PIN_EXHAUST, LOW);
    Serial.println(F("Вытяжка OFF [ручное]"));
  }
  else if (cmd == F("auto")) {
    serialOverride = false;
    Serial.println(F("Ручное управление OFF"));
  }
  else if (cmd == F("status")) {
    Serial.print(F("T:")); Serial.print(currentTemp);
    Serial.print(F(" H:")); Serial.print(currentHumidity);
    Serial.print(F(" S1:")); Serial.print(sensor1Ok ? "OK" : "ERR");
    Serial.print(F(" S2:")); Serial.println(sensor2Ok ? "OK" : "ERR");
  }
  else {
    Serial.println(F("fan 0..100 / heat 0..100 / exhaust on|off / auto / status"));
  }
}

// ==========================================
// УПРАВЛЕНИЕ ВЫТЯЖНЫМ ВЕНТИЛЯТОРОМ
// ==========================================
void controlExhaust() {
  unsigned long now = millis();

  // Активный выдув — выключить по таймеру
  if (exhaustOn) {
    unsigned long duration = (currentState == COOLDOWN) ? EXHAUST_COOLDOWN_MS : EXHAUST_ON_MS;
    if (now - exhaustOnStart >= duration) {
      exhaustOn = false;
      digitalWrite(PIN_EXHAUST, LOW);
      Serial.println(F("Вытяжка OFF"));
    }
    return;
  }

  // DRYING: каждые 25 минут на 7 секунд
  if (currentState == DRYING) {
    if (exhaustLastInterval == 0) exhaustLastInterval = now;
    if (now - exhaustLastInterval >= EXHAUST_INTERVAL_MS) {
      exhaustLastInterval = now;
      exhaustOn = true;
      exhaustOnStart = now;
      digitalWrite(PIN_EXHAUST, HIGH);
      Serial.println(F("Вытяжка ON (DRYING, 7 сек)"));
    }
  }

  // COOLDOWN: один раз на 30 секунд
  if (currentState == COOLDOWN && !exhaustCooldownDone) {
    exhaustCooldownDone = true;
    exhaustOn = true;
    exhaustOnStart = now;
    digitalWrite(PIN_EXHAUST, HIGH);
    Serial.println(F("Вытяжка ON (COOLDOWN, 30 сек)"));
  }
}

// ==========================================
void loop() {
  if (wdtFlag) { wdtFlag = false; ESP.wdtFeed(); }

  handleSerial();
  eb.tick();
  handleEncoder();
  readSensor();
  controlLoop();
  controlExhaust();

  // Фоновая продувка после скипа COOLDOWN
  if (fanCooldownActive) {
    if (millis() >= fanCooldownEnd) {
      fanCooldownActive = false;
      digitalWrite(PIN_FAN, LOW);
      Serial.println(F("Фоновая продувка завершена"));
    } else {
      digitalWrite(PIN_FAN, HIGH);
    }
  }

  if (currentState == DONE && millis() - doneTime > SLEEP_AFTER_MS) {
    currentState = SLEEP;
    u8g2.setPowerSave(1);
    needRedraw = true;
  }

  static unsigned long lastDisplay = 0;
  if (needRedraw || millis() - lastDisplay > 300) {
    lastDisplay = millis();
    needRedraw = false;
    updateDisplay();
  }
}

// ==========================================
void readSensor() {
  static unsigned long lastRead   = 0;
  static unsigned long lastReinit = 0;
  if (millis() - lastRead < 2000) return;
  lastRead = millis();

  // Если оба датчика упали — пробуем переинициализировать каждые 10 секунд
  if (!sensor1Ok && !sensor2Ok && millis() - lastReinit > 10000) {
    lastReinit = millis();
    Serial.println(F("Переинициализация датчиков..."));
    Wire.begin();
    Wire.setClock(100000);
    delay(100);
    sht31_1.begin(); delay(300); sht31_1.read();
    if (!isnan(sht31_1.getTemperature()) && sht31_1.getTemperature() > -40.0) {
      sensor1Ok = true;
      Serial.println(F("SHT31 #1 восстановлен"));
    }
    sht31_2.begin(); delay(300); sht31_2.read();
    if (!isnan(sht31_2.getTemperature()) && sht31_2.getTemperature() > -40.0) {
      sensor2Ok = true;
      Serial.println(F("SHT31 #2 восстановлен"));
    }
    if (!sensor1Ok && !sensor2Ok) return;
  }

  float t1 = NAN, h1 = NAN, t2 = NAN, h2 = NAN;
  int count = 0;

  if (sensor1Ok) {
    bool ok = sht31_1.read();
    t1 = sht31_1.getTemperature();
    h1 = sht31_1.getHumidity();
    if (!ok || isnan(t1) || isnan(h1) || t1 < -40.0 || t1 > 125.0) {
      Serial.println(F("SHT31 #1: ошибка чтения"));
      sensor1Ok = false;
    } else {
      count++;
    }
  }

  if (sensor2Ok) {
    bool ok = sht31_2.read();
    t2 = sht31_2.getTemperature();
    h2 = sht31_2.getHumidity();
    if (!ok || isnan(t2) || isnan(h2) || t2 < -40.0 || t2 > 125.0) {
      Serial.println(F("SHT31 #2: ошибка чтения"));
      sensor2Ok = false;
    } else {
      count++;
    }
  }

  if (count == 0) {
    sensorOk = false;
    Serial.println(F("Оба датчика не отвечают!"));
    return;
  }

  sensorOk = true;

  // Среднее по рабочим датчикам
  if (count == 2) {
    currentTemp     = (t1 + t2) / 2.0;
    currentHumidity = (h1 + h2) / 2.0;
  } else if (!isnan(t1)) {
    currentTemp = t1; currentHumidity = h1;
    Serial.println(F("Работает только SHT31 #1"));
  } else {
    currentTemp = t2; currentHumidity = h2;
    Serial.println(F("Работает только SHT31 #2"));
  }

  Serial.print(F("T:"));     Serial.print(currentTemp, 1);
  Serial.print(F("C  Hum:")); Serial.print(currentHumidity, 1);
  Serial.print(F("%  H:"));   Serial.print(heaterPercent);
  Serial.print(heaterState ? F("%(ON)") : F("%(OFF)"));
  Serial.print(F("  Fan:"));  Serial.print(fanPercent > 0 ? F("ON") : F("OFF"));
  Serial.print(F("  Exh:"));  Serial.println(exhaustOn ? F("ON") : F("OFF"));
}

// ==========================================
// ИНТЕРВАЛЬНОЕ УПРАВЛЕНИЕ НАГРЕВАТЕЛЕМ
// ==========================================
void controlHeater(int percent) {
  unsigned long now = millis();

  if (percent >= 100) {
    digitalWrite(PIN_HEATER, HIGH);
    heaterState = true;
    return;
  }
  if (percent == 0) {
    digitalWrite(PIN_HEATER, LOW);
    heaterState = false;
    return;
  }

  int onTime, offTime;
  if (percent >= 70) {
    onTime  = 10000;
    offTime = 5000;
  } else {
    onTime  = 1000;
    offTime = 3000;
  }

  if (heaterState && now - heaterTimer >= (unsigned long)onTime) {
    heaterState = false;
    heaterTimer = now;
    digitalWrite(PIN_HEATER, LOW);
  } else if (!heaterState && now - heaterTimer >= (unsigned long)offTime) {
    heaterState = true;
    heaterTimer = now;
    digitalWrite(PIN_HEATER, HIGH);
  }
}

// ==========================================
bool checkHumidityStop() {
  unsigned long now = millis();

  if (currentHumidity <= humidityTarget) {
    if (!humidityLowActive) {
      humidityLowActive = true;
      humidityLowSince  = now;
      Serial.print(F("Влажность < ")); Serial.print(humidityTarget);
      Serial.println(F("% — отсчёт 10 мин"));
    } else if (now - humidityLowSince >= HUMIDITY_LOW_TIME) {
      Serial.println(F("Стоп: влажность низкая 10 мин"));
      stopReason = STOP_HUMIDITY_LOW;
      return true;
    }
  } else {
    humidityLowActive = false;
  }

  if (humidityStableCheck == 0) {
    humidityStableCheck    = now;
    humidityAtStableCheck  = currentHumidity;
  } else if (now - humidityStableCheck >= HUMIDITY_STABLE_TIME) {
    float delta = abs(currentHumidity - humidityAtStableCheck);
    if (delta <= HUMIDITY_STABLE_DELTA) {
      Serial.println(F("Стоп: влажность стабильна 20 мин"));
      stopReason = STOP_HUMIDITY_STABLE;
      return true;
    }
    humidityStableCheck   = now;
    humidityAtStableCheck = currentHumidity;
  }

  return false;
}

// ==========================================
void controlLoop() {
  if (!sensorOk && currentState != MENU && currentState != SLEEP &&
      currentState != DONE && currentState != ERROR_STATE) {
    triggerError(ERR_SENSOR); return;
  }
  if (currentTemp >= HARD_LIMIT_TEMP && currentState != ERROR_STATE &&
      currentState != MENU && currentState != SLEEP) {
    triggerError(ERR_OVERHEAT); return;
  }

  switch (currentState) {

    case HEATING: {
      // ERR_NO_HEAT: если за 10 минут температура не выросла на 3°C
      if (!noHeatCheckActive) {
        noHeatCheckActive = true;
        noHeatCheckStart  = millis();
        tempAtNoHeatCheck = currentTemp;
      }
      if (millis() - noHeatCheckStart > 600000UL) {
        if (currentTemp - tempAtNoHeatCheck < 3.0) {
          triggerError(ERR_NO_HEAT); return;
        }
        noHeatCheckActive = false;
      }
      heaterPercent = 100;
      fanPercent    = 100;
      if (currentTemp >= targetTemp - TEMP_READY_DELTA) {
        currentState = DRYING;
        exhaustLastInterval = millis();  // сбросить интервал вытяжки
        noHeatCheckActive   = false;
        needRedraw = true;
        Serial.println(F("-> DRYING"));
      }
      break;
    }

    case DRYING: {
      if (currentTemp > targetTemp + 2) { heaterPercent = 0;  fanPercent = 100; }
      else                              { heaterPercent = 70; fanPercent = 100; }

      if (checkHumidityStop()) {
        heaterPercent = 0; fanPercent = 100;
        cooldownSeconds = COOLDOWN_SECONDS;
        exhaustCooldownDone = false;
        currentState = COOLDOWN;
        needRedraw   = true;
        Serial.println(F("-> COOLDOWN (автостоп по влажности)"));
        break;
      }

      static unsigned long lastTick = 0;
      if (millis() - lastTick >= 1000) {
        lastTick = millis();
        if (remainingSeconds > 0) remainingSeconds--;
        if (remainingSeconds == 0) {
          heaterPercent = 0; fanPercent = 100;
          cooldownSeconds = COOLDOWN_SECONDS;
          exhaustCooldownDone = false;
          stopReason   = STOP_TIMER;
          currentState = COOLDOWN;
          needRedraw   = true;
          Serial.println(F("-> COOLDOWN (таймер)"));
        }
      }
      break;
    }

    case COOLDOWN: {
      heaterPercent = 0; fanPercent = 100;
      static unsigned long lastCool = 0;
      if (millis() - lastCool >= 1000) {
        lastCool = millis();
        if (cooldownSeconds > 0) cooldownSeconds--;
        if (cooldownSeconds == 0) {
          setOutputs(0, 0);
          currentState = DONE;
          doneTime     = millis();
          needRedraw   = true;
          Serial.println(F("-> DONE"));
        }
      }
      break;
    }

    case PAUSED:
      heaterPercent = 0;
      fanPercent    = 100;
      break;

    default: break;
  }

  if (serialOverride) return;

  if (currentState == HEATING || currentState == DRYING ||
      currentState == COOLDOWN || currentState == PAUSED)
    setOutputs(heaterPercent, fanPercent);
}

void setOutputs(int heater, int fan) {
  controlHeater(heater);
  digitalWrite(PIN_FAN, fan > 0 ? HIGH : LOW);
}

void triggerError(ErrorCode err) {
  currentError = err;
  currentState = ERROR_STATE;
  digitalWrite(PIN_HEATER,  LOW);
  digitalWrite(PIN_FAN,     LOW);
  digitalWrite(PIN_EXHAUST, LOW);
  heaterPercent = 0; fanPercent = 0;
  exhaustOn     = false;
  needRedraw    = true;
  Serial.print(F("!!! ОШИБКА: ")); Serial.println(err);
}

// ==========================================
void handleEncoder() {
  switch (currentState) {
    case MENU:
      if (eb.right()) { currentProfile = (currentProfile + 1) % profileCount; needRedraw = true; }
      if (eb.left())  { currentProfile = (currentProfile - 1 + profileCount) % profileCount; needRedraw = true; }
      if (eb.click()) { setProfileDefaults(); currentState = SET_TEMP; needRedraw = true; }
      break;
    case SET_TEMP:
      if (eb.right()) { targetTemp = min(targetTemp + 1, profiles[currentProfile].maxTemp); needRedraw = true; }
      if (eb.left())  { targetTemp = max(targetTemp - 1, profiles[currentProfile].minTemp); needRedraw = true; }
      if (eb.click()) { currentState = SET_TIME;     needRedraw = true; }
      if (eb.hold())  { currentState = MENU;         needRedraw = true; }
      break;
    case SET_TIME:
      if (eb.right()) { targetTimeHours = min(targetTimeHours + 1, 12); needRedraw = true; }
      if (eb.left())  { targetTimeHours = max(targetTimeHours - 1, 1);  needRedraw = true; }
      if (eb.click()) { currentState = SET_HUMIDITY; needRedraw = true; }
      if (eb.hold())  { currentState = SET_TEMP;     needRedraw = true; }
      break;
    case SET_HUMIDITY:
      if (eb.right()) { humidityTarget = min(humidityTarget + 1, 30); needRedraw = true; }
      if (eb.left())  { humidityTarget = max(humidityTarget - 1, 5);  needRedraw = true; }
      if (eb.click()) { currentState = READY;     needRedraw = true; }
      if (eb.hold())  { currentState = SET_TIME;  needRedraw = true; }
      break;
    case READY:
      if (eb.click()) {
        remainingSeconds    = (long)targetTimeHours * 3600;
        heaterPercent       = 100; fanPercent = 100;
        noHeatCheckActive   = false;
        humidityLowActive   = false;
        humidityStableCheck = 0;
        humidityAtStableCheck = currentHumidity;
        exhaustLastInterval   = millis();
        exhaustCooldownDone   = false;
        eepromSave();
        currentState = HEATING; needRedraw = true;
        Serial.println(F("-> HEATING"));
      }
      if (eb.hold()) { currentState = SET_TIME; needRedraw = true; }
      break;
    case HEATING:
    case DRYING:
      if (eb.click()) { currentState = PAUSED; setOutputs(0, FAN_PAUSE_PERCENT); needRedraw = true; }
      if (eb.hold())  { stopDrying(); }
      break;
    case COOLDOWN:
      if (eb.hold()) {
        fanCooldownActive = true;
        fanCooldownEnd    = millis() + (unsigned long)cooldownSeconds * 1000;
        currentState      = MENU;
        needRedraw        = true;
        Serial.println(F("-> MENU (фоновая продувка)"));
      }
      break;
    case PAUSED:
      if (eb.right()) { targetTemp = min(targetTemp + 1, profiles[currentProfile].maxTemp); needRedraw = true; }
      if (eb.left())  { targetTemp = max(targetTemp - 1, profiles[currentProfile].minTemp); needRedraw = true; }
      if (eb.click()) {
        if (currentTemp < targetTemp - TEMP_READY_DELTA) {
          currentState = HEATING; noHeatCheckActive = false;
          Serial.print(F("-> HEATING (после паузы, уставка: ")); Serial.print(targetTemp); Serial.println(F("C)"));
        } else {
          currentState = DRYING;
          Serial.print(F("-> DRYING (после паузы, уставка: ")); Serial.print(targetTemp); Serial.println(F("C)"));
        }
        needRedraw = true;
      }
      if (eb.hold()) { stopDrying(); }
      break;
    case DONE: case SLEEP: case ERROR_STATE:
      if (eb.click() || eb.hold()) {
        u8g2.setPowerSave(0);
        currentError = ERR_NONE;
        currentState = MENU;
        needRedraw   = true;
      }
      break;
    default: break;
  }
}

void stopDrying() {
  digitalWrite(PIN_HEATER,  LOW);
  digitalWrite(PIN_EXHAUST, LOW);
  exhaustOn       = false;
  heaterPercent   = 0;
  fanPercent      = 0;
  remainingSeconds  = 0;
  cooldownSeconds   = COOLDOWN_SECONDS;
  exhaustCooldownDone = false;
  currentState    = COOLDOWN;
  needRedraw      = true;
  Serial.println(F("-> ОСТАНОВЛЕНО -> COOLDOWN"));
}

void setProfileDefaults() {
  targetTemp      = profiles[currentProfile].defaultTemp;
  targetTimeHours = profiles[currentProfile].defaultHours;
}

// ==========================================
void updateDisplay() {
  u8g2.clearBuffer();
  switch (currentState) {
    case MENU:         drawMenuScreen();             break;
    case SET_TEMP:     drawTempScreen();             break;
    case SET_TIME:     drawTimeScreen();             break;
    case SET_HUMIDITY: drawHumidityScreen();         break;
    case READY:        drawReadyScreen();            break;
    case HEATING:      drawWorkingScreen("HOT");     break;
    case DRYING:       drawWorkingScreen("DRYING");  break;
    case PAUSED:       drawPausedScreen();           break;
    case COOLDOWN:     drawCooldownScreen();         break;
    case DONE:         drawDoneScreen();             break;
    case ERROR_STATE:  drawErrorScreen();            break;
    case SLEEP:        drawSleepScreen();            break;
  }
  u8g2.sendBuffer();
}

void drawHeader(const char* title) {
  u8g2.setDrawColor(1);
  u8g2.drawBox(0, 0, 128, 14);
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setDrawColor(0);
  int w = u8g2.getUTF8Width(title);
  int x = (128 - w) / 2;
  u8g2.drawUTF8(x,     12, title);
  u8g2.drawUTF8(x + 1, 12, title);
  u8g2.setDrawColor(1);
}

void drawMenuScreen() {
  u8g2.setFont(u8g2_font_6x12_t_cyrillic);
  char tbuf[10];
  sprintf(tbuf, "%d C", (int)currentTemp);
  u8g2.setCursor(2, 11);
  u8g2.print(tbuf);

  char hbuf[10];
  sprintf(hbuf, "Hum %d%%", (int)currentHumidity);
  int hw = u8g2.getStrWidth(hbuf);
  u8g2.setCursor(126 - hw, 11);
  u8g2.print(hbuf);

  u8g2.drawHLine(0, 13, 128);

  u8g2.setFont(u8g2_font_9x15_t_cyrillic);
  int start = max(0, min(currentProfile - 1, profileCount - 3));
  for (int i = 0; i < 3 && (start + i) < profileCount; i++) {
    int idx = start + i;
    int y   = 30 + i * 16;
    if (idx == currentProfile) u8g2.drawStr(2, y, ">");
    u8g2.setCursor(14, y);
    u8g2.print(profiles[idx].name);
    u8g2.setCursor(90, y);
    u8g2.print(profiles[idx].defaultTemp);
    u8g2.print(F("C"));
  }
}

void drawTempScreen() {
  drawHeader("Temperature");
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setCursor(2, 26);
  u8g2.print(profiles[currentProfile].name);
  u8g2.print(F(": "));
  u8g2.print(profiles[currentProfile].minTemp);
  u8g2.print(F("-"));
  u8g2.print(profiles[currentProfile].maxTemp);
  u8g2.print(F("C"));
  u8g2.setFont(u8g2_font_logisoso28_tf);
  char buf[8];
  sprintf(buf, "%dC", targetTemp);
  int w = u8g2.getStrWidth(buf);
  u8g2.setCursor((128 - w) / 2, 58);
  u8g2.print(buf);
}

void drawTimeScreen() {
  drawHeader("Dry time");
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setCursor(2, 26);
  u8g2.print(profiles[currentProfile].name);
  u8g2.print(F("  "));
  u8g2.print(targetTemp);
  u8g2.print(F("C"));
  u8g2.setFont(u8g2_font_logisoso28_tf);
  char buf[8];
  sprintf(buf, "%d h", targetTimeHours);
  int w = u8g2.getStrWidth(buf);
  u8g2.setCursor((128 - w) / 2, 58);
  u8g2.print(buf);
}

void drawReadyScreen() {
  drawHeader("Ready?");
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setCursor(4, 30);
  u8g2.print(F("Profile: "));
  u8g2.print(profiles[currentProfile].name);
  u8g2.setCursor(4, 46);
  u8g2.print(F("Temp: ")); u8g2.print(targetTemp); u8g2.print(F("C"));
  u8g2.setCursor(68, 46);
  u8g2.print(F("Time: ")); u8g2.print(targetTimeHours); u8g2.print(F("h"));
  u8g2.setCursor(4, 62);
  u8g2.print(F("Click -> START"));
}

void drawWorkingScreen(const char* status) {
  u8g2.setFont(u8g2_font_6x12_t_cyrillic);

  u8g2.setCursor(0, 10);
  u8g2.print(profiles[currentProfile].name);
  int sw = u8g2.getStrWidth(status);
  u8g2.drawStr(128 - sw, 10, status);
  u8g2.drawHLine(0, 12, 128);

  u8g2.setCursor(0, 24);
  u8g2.print(F("T:"));
  u8g2.print((int)currentTemp);
  u8g2.print(F("/"));
  u8g2.print(targetTemp);
  u8g2.print(F("C"));
  int pct = constrain(map((int)currentTemp, 0, targetTemp, 0, 40), 0, 40);
  u8g2.drawFrame(82, 16, 42, 8);
  if (pct > 0) u8g2.drawBox(82, 16, pct, 8);

  u8g2.setCursor(0, 36);
  u8g2.print(F("Hum:")); u8g2.print((int)currentHumidity); u8g2.print(F("%"));
  u8g2.setCursor(64, 36);
  int h = remainingSeconds / 3600;
  int m = (remainingSeconds % 3600) / 60;
  char tbuf[8];
  sprintf(tbuf, "%02d:%02d", h, m);
  u8g2.print(F("Left:")); u8g2.print(tbuf);

  u8g2.setCursor(0, 48);
  u8g2.print(F("H:")); u8g2.print(heaterState ? "ON" : "OFF");
  u8g2.setCursor(40, 48);
  u8g2.print(F("F:")); u8g2.print(fanPercent > 0 ? "ON" : "OFF");
  u8g2.setCursor(80, 48);
  u8g2.print(F("E:")); u8g2.print(exhaustOn ? "ON" : "OFF");  // вытяжка

  u8g2.drawHLine(0, 51, 128);
  u8g2.setCursor(0, 62);
  u8g2.print(F("Click-pause  Hold-stop"));
}

void drawPausedScreen() {
  u8g2.setFont(u8g2_font_6x12_t_cyrillic);

  u8g2.setCursor(0, 10);
  u8g2.print(profiles[currentProfile].name);
  int sw = u8g2.getStrWidth("PAUSE");
  u8g2.drawStr(128 - sw, 10, "PAUSE");
  u8g2.drawHLine(0, 12, 128);

  u8g2.setCursor(0, 24);
  u8g2.print(F("T:"));
  u8g2.print((int)currentTemp);
  u8g2.print(F("C"));
  u8g2.setCursor(64, 24);
  u8g2.print(F("Temp>[ "));
  u8g2.print(targetTemp);
  u8g2.print(F(" ]"));

  u8g2.setCursor(0, 36);
  u8g2.print(F("Hum:")); u8g2.print((int)currentHumidity); u8g2.print(F("%"));
  u8g2.setCursor(64, 36);
  int h = remainingSeconds / 3600;
  int m = (remainingSeconds % 3600) / 60;
  char tbuf[8];
  sprintf(tbuf, "%02d:%02d", h, m);
  u8g2.print(F("Left:")); u8g2.print(tbuf);

  u8g2.drawHLine(0, 40, 128);
  u8g2.setCursor(0, 52);
  u8g2.print(F("Turn - set temp"));
  u8g2.setCursor(0, 62);
  u8g2.print(F("Press-start Hold-stop"));
}

void drawCooldownScreen() {
  drawHeader("Cooldown");
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setCursor(4, 30);
  u8g2.print(F("Cooling down..."));
  u8g2.setCursor(4, 46);
  u8g2.print(F("Left: "));
  u8g2.print(cooldownSeconds);
  u8g2.print(F(" sec"));
  u8g2.setCursor(4, 62);
  u8g2.print(F("Hold -> skip"));
}

void drawHumidityScreen() {
  drawHeader("Humidity limit");
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setCursor(2, 26);
  u8g2.print(F("Stop when hum below:"));
  u8g2.setFont(u8g2_font_logisoso28_tf);
  char buf[8];
  sprintf(buf, "%d%%", humidityTarget);
  int w = u8g2.getStrWidth(buf);
  u8g2.setCursor((128 - w) / 2, 58);
  u8g2.print(buf);
}

void drawDoneScreen() {
  drawHeader("Готово!");
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setCursor(4, 28);
  switch (stopReason) {
    case STOP_TIMER:
      u8g2.print(F("Таймер завершён")); break;
    case STOP_HUMIDITY_LOW:
      u8g2.print(F("Влажн. < "));
      u8g2.print(humidityTarget);
      u8g2.print(F("% ("));
      u8g2.print((int)currentHumidity);
      u8g2.print(F("%)"));
      break;
    case STOP_HUMIDITY_STABLE:
      u8g2.print(F("Влажн. стабильна")); break;
    default:
      u8g2.print(F("Сушка завершена")); break;
  }
  u8g2.setCursor(4, 44);
  u8g2.print(profiles[currentProfile].name);
  u8g2.print(F(" — "));
  u8g2.print(targetTimeHours);
  u8g2.print(F("ч"));
  u8g2.setCursor(4, 60);
  u8g2.print(F("Нажми для выхода"));
}

void drawSleepScreen() {
  u8g2.setFont(u8g2_font_6x12_t_cyrillic);
  int w = u8g2.getStrWidth("Press to start");
  u8g2.drawStr((128 - w) / 2, 36, "Press to start");
}

void drawErrorScreen() {
  drawHeader("Ошибка!");
  u8g2.setFont(u8g2_font_7x13_t_cyrillic);
  u8g2.setCursor(4, 32);
  switch (currentError) {
    case ERR_SENSOR:   u8g2.print(F("Датчик не отвечает")); break;
    case ERR_OVERHEAT: u8g2.print(F("Перегрев > 80C!"));    break;
    case ERR_NO_HEAT:  u8g2.print(F("Нет роста темп.!"));   break;
    default:           u8g2.print(F("Неизв. ошибка"));      break;
  }
  u8g2.setCursor(4, 50);
  u8g2.print(F("Нагреватель ВЫКЛ"));
  u8g2.setCursor(4, 62);
  u8g2.print(F("Нажми для сброса"));
}
