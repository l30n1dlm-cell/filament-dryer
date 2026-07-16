# 🌡 Filament Dryer on ESP8266

*[Русская версия ниже ⬇](#-сушилка-филамента-на-esp8266)*

DIY filament dryer for 3D printing with temperature/humidity control, web interface, and OTA firmware updates.

![status](https://img.shields.io/badge/status-working-brightgreen)
![platform](https://img.shields.io/badge/platform-ESP8266-blue)

---

Upgraded to a 1.3" 128x64 OLED display (SH1106 controller, replacing the previous 0.96" SSD1306). This release also brings a redesigned display UI, a desktop-friendly web interface with separate temperature/humidity charts, a tapered exhaust fan schedule, and a fallback WiFi access point for use without a home router. See CHANGELOG.md for full details.

## ✨ Features

- 🎯 Drying profiles: **PLA, PETG, ABS, Custom**
- 🌡 Two **SHT31** sensors (average temperature and humidity)
- 📊 Web interface with live chart, mobile-friendly
- 📶 WiFi control: start/stop/pause, on-the-fly temperature adjustment
- 🔄 **OTA updates** — flash new firmware without opening the case
- 💨 Exhaust fan with automatic purge cycle
- 🛡 Safety: hard temperature limit, sensor checks, thermal fuse
- 🖥 128x64 OLED display controlled via rotary encoder

---

## 📷 Photos

https://github.com/l30n1dlm-cell/filament-dryer/issues/1

---

## 🛠 Hardware

| Component | Model |
|-----------|-------|
| Controller | Wemos D1 Mini (ESP8266, 4Mb) |
| Display | 0.96" 128x64 I2C OLED SSD1306 |
| Sensors | SHT31-D × 2 |
| Encoder | KY-040 |
| Heater | PTC 12V 100W |
| Fans | 4020 12V × 2 (circulation through heater) |
| Exhaust fan | 12V small fan |
| Switching | D4184 modules (N-MOSFET) × 3 |
| DC-DC | MP1584EN (12V → 5V) |
| Power supply | 12V 10A |
| Thermal fuse | 240°C (mounted on heater body) |
| Enclosure | ~10L, sealed, insulated |

Full pinout and wiring diagram — see [docs/wiring.md](docs/wiring.md)

---

## 📦 Firmware

| Version | Description |
|---------|--------------|
| [v10.1](firmware/v10.1/) | Dual SHT31, exhaust fan, humidity auto-stop |
| [v11.1](firmware/v11.1/) | + WiFi, web interface with controls, OTA, drying session chart, proportional heater control |

### Setup (v11.1)

1. Install required libraries (see below)
2. Copy `config.h.example` → `config.h`, fill in your WiFi and OTA password
3. Flash via USB the first time
4. After that — update via OTA (Tools → Port → `dryer-esp8266`)

### Libraries

- [U8g2lib](https://github.com/olikraus/u8g2) — display
- [EncButton](https://github.com/GyverLibs/EncButton) — rotary encoder
- [SHT31 (Rob Tillaart)](https://github.com/RobTillaart/SHT31) — sensors
- ESP8266WiFi, ESP8266WebServer, ArduinoOTA — bundled with ESP8266 core
- EEPROM, Ticker, Wire — bundled

---

## 🌐 Web Interface

Once connected to WiFi, the IP address is printed to Serial (115200 baud) and shown on the OLED.

Open `http://<IP>` in your phone's browser:

- Temperature and humidity (average + per-sensor readings)
- Heater / fan / exhaust status
- Temperature/humidity chart for the whole drying session with a time axis
- Controls: start with profile/temperature/time selection, pause, stop
- Manual exhaust fan toggle

---

## 🔌 Serial Commands (for debugging)

```
fan 0..100        — manual fan control
heat 0..100       — manual heater control
exhaust on|off    — exhaust fan
auto              — return to automatic mode
status            — current status
sensors           — individual SHT31 readings
ip                — device IP address
```

---

## ⚠️ Safety

- A **240°C thermal fuse** is mounted on the heater body
- Hard temperature limit at 80°C triggers an emergency shutdown
- D4184 modules with built-in MOSFET drive circuitry are used —
  do not connect "bare" transistors without gate resistors
- The DC-DC converter must be set to exactly 5V before connecting the Wemos

---

## 🗺 Roadmap

- [ ] PID temperature controller
- [ ] Sensor offset calibration
- [ ] Telegram notifications on drying completion
- [ ] Filament moisture meter (separate project based on SHT31 + Wemos)

---

## 🙏 Acknowledgments

This project was developed in collaboration with Claude (Anthropic) —
from hardware troubleshooting to firmware and web interface development.

---

## 📄 License

MIT — do whatever you want, but at your own risk 🙂

---

# 🌡 Сушилка филамента на ESP8266

*[English version above ⬆](#-filament-dryer-on-esp8266)*

Самодельная сушилка филамента для 3D-печати с контролем температуры, влажности, веб-интерфейсом и OTA-обновлением прошивки.

![status](https://img.shields.io/badge/status-working-brightgreen)
![platform](https://img.shields.io/badge/platform-ESP8266-blue)

---

Заменён дисплей на 1.3" 128x64 OLED (контроллер SH1106, ранее был 0.96" SSD1306). В этой версии также обновлён дизайн экранов, веб-интерфейс адаптирован под компьютер с раздельными графиками температуры и влажности, изменена схема работы вытяжного вентилятора (убывающие интервалы), добавлена резервная точка доступа WiFi для работы без домашнего роутера. Подробности — в CHANGELOG.md.

## ✨ Возможности

- 🎯 Профили сушки: **PLA, PETG, ABS, Custom**
- 🌡 Два датчика **SHT31** (среднее по температуре и влажности)
- 📊 Веб-интерфейс с графиком в реальном времени, адаптирован под телефон
- 📶 Управление по WiFi: старт/стоп/пауза, изменение температуры на лету
- 🔄 **OTA-обновление** — заливка новой прошивки без разборки корпуса
- 💨 Вытяжной вентилятор с автоматическим циклом продувки
- 🛡 Защита: hard limit по температуре, проверка датчиков, термопредохранитель
- 🖥 OLED-дисплей 128x64 с управлением через энкодер

---

## 📷 Внешний вид

*(добавь сюда фото своей сушилки)*

---

## 🛠 Железо

| Компонент | Модель |
|-----------|--------|
| Контроллер | Wemos D1 Mini (ESP8266, 4Mb) |
| Дисплей | OLED 0.96" 128x64 I2C SSD1306 |
| Датчики | SHT31-D × 2 |
| Энкодер | KY-040 |
| Нагреватель | PTC 12V 100W |
| Вентиляторы | 4020 12V × 2 (циркуляция через нагреватель) |
| Вентилятор вытяжной | 12V малый |
| Коммутация | Модули D4184 (N-MOSFET) × 3 |
| DC-DC | MP1584EN (12V → 5V) |
| БП | 12V 10A |
| Термопредохранитель | 240°C (на корпусе нагревателя) |
| Контейнер | ~10л, герметичный, теплоизолированный |

Полная распиновка и схема подключения — см. [docs/wiring.md](docs/wiring.md)

---

## 📦 Прошивка

| Версия | Описание |
|--------|----------|
| [v10.1](firmware/v10.1/) | Два SHT31, вытяжной вентилятор, автостоп по влажности |
| [v11.1](firmware/v11.1/) | + WiFi, веб-интерфейс с управлением, OTA, график сушки, пропорциональное управление нагревателем |

### Установка (v11.1)

1. Установи библиотеки (см. ниже)
2. Скопируй `config.h.example` → `config.h`, заполни WiFi и OTA пароль
3. Залей через USB первый раз
4. Дальше — обновления по OTA (Tools → Port → `dryer-esp8266`)

### Библиотеки

- [U8g2lib](https://github.com/olikraus/u8g2) — дисплей
- [EncButton](https://github.com/GyverLibs/EncButton) — энкодер
- [SHT31 (Rob Tillaart)](https://github.com/RobTillaart/SHT31) — датчики
- ESP8266WiFi, ESP8266WebServer, ArduinoOTA — встроены в ESP8266 core
- EEPROM, Ticker, Wire — встроены

---

## 🌐 Веб-интерфейс

После подключения к WiFi, IP адрес выводится в Serial (115200 baud) и на OLED.

Открой `http://<IP>` в браузере телефона:

- Температура и влажность (средние + по каждому датчику отдельно)
- Статус нагревателя, вентилятора, вытяжки
- График температуры/влажности за весь сеанс сушки с временной шкалой
- Управление: старт с выбором профиля/температуры/времени, пауза, стоп
- Ручное включение вытяжного вентилятора

---

## 🔌 Serial команды (для отладки)

```
fan 0..100        — ручное управление вентилятором
heat 0..100       — ручное управление нагревателем
exhaust on|off    — вытяжной вентилятор
auto              — вернуть автоматический режим
status            — текущий статус
sensors           — показания обоих SHT31 раздельно
ip                — IP адрес устройства
```

---

## ⚠️ Безопасность

- Термопредохранитель **240°C** установлен на корпусе нагревателя
- Hard limit по температуре 80°C — аварийное отключение
- Используются модули D4184 с встроенной обвязкой MOSFET — не подключай "голые" транзисторы без резисторов на затворе
- DC-DC обязательно настроить на ровно 5V перед подключением Wemos

---

## 🗺 Roadmap

- [ ] PID-регулятор температуры
- [ ] Калибровка offset для датчиков
- [ ] Telegram-уведомления о завершении сушки
- [ ] Влагомер для филамента (отдельный проект на базе SHT31 + Wemos)

---

## 🙏 Благодарности

Этот проект разрабывался в сотрудничестве с Claude (Anthropic) — от диагностики проблем с железом до написания прошивки и веб-интерфейса.

---

## 📄 Лицензия

MIT — делай что хочешь, но на свой риск 🙂
