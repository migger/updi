# Updi

Программный драйвер **UPDI** (Unified Program and Debug Interface) на bit-bang'е —
без внешних библиотек. Позволяет читать CS-регистры и Device ID, а также
прошивать микроконтроллеры 0/1-серии Microchip (**ATtiny402**, ATtiny202 и т.п.)
с любого Arduino-совместимого хоста по одному GPIO.

Проверено на **ESP8266 (NodeMCU v3)** — тайминг настроен под 62500 бод (16 мкс/бит).

## Подключение

| Сигнал | ATtiny402 | Хост |
|--------|-----------|------|
| UPDI   | PA0 (pin 5) | GPIO (через резистор 4.7 кОм) |
| VDD    | VDD (pin 1) | 3.3V |
| GND    | GND (pin 8) | GND |

## Использование

```cpp
#include <Updi.h>

UPDI updi(14);            // пин, к которому подключён UPDI

void setup() {
  Serial.begin(115200);
  updi.send_break();      // double break — сброс UPDI
  updi.send_break();
  updi.stcs(0x03, 0x08);  // CTRLB: CCDETDIS = 1

  if (updi.target_present()) {
    updi.dump_registers();
    updi.read_device_id();
    updi.program_firmware(FIRMWARE, FIRMWARE_SIZE);  // стереть и прошить
  }
}

void loop() {}
```

## Основной API

| Метод | Описание |
|-------|----------|
| `send_break()` | BREAK — сброс UPDI в исходное состояние |
| `init_session()` | double break + CCDETDIS + длинный guard time (GTVAL=7) |
| `target_present()` | есть ли цель на линии |
| `ldcs(addr)` / `stcs(addr, v)` | чтение/запись CS-регистра |
| `lds_byte(addr)` | чтение байта data-space |
| `sts_byte(addr, v)` / `sts_word(addr, w)` | запись байта/слова data-space |
| `key(k[8])` | активация защищённых интерфейсов (KEY) |
| `st_ptr(addr)` / `ld_ptr_inc()` | работа через указатель |
| `dump_registers()` | распечатка CS-регистров |
| `read_device_id()` | чтение Device ID (SIGROW) |
| `nvm_enable()` / `chip_erase()` | вход в progmode / стирание чипа |
| `write_flash(fw, n)` / `program_firmware(fw, n)` | запись / полный цикл прошивки |
| `leave_progmode()` | выход из progmode |

## Веб-интерфейс прошивки (ESP8266)

Класс `UpdiWebServer` регистрирует на `ESP8266WebServer` два эндпоинта
прошивки с фоновым выполнением и прогрессом:

```cpp
#include <UpdiWebServer.h>

ESP8266WebServer server(80);
UpdiWebServer updiWeb;

void setup() {
  // ... инициализация WiFi и server.begin() ...
  updiWeb.begin(server, "/updi-firmware", 14);  // префикс + пин UPDI
}
void loop() {
  server.handleClient();
  updiWeb.loop();   // шаг фоновой прошивки
}
```

- `POST <prefix>/upload` — Intel HEX в теле запроса (`Content-Type: text/plain`):
  ```bash
  curl -X POST --data-binary @firmware.hex -H "Content-Type: text/plain" \
       http://<ip>/updi-firmware/upload
  ```
- `GET <prefix>/progress` — JSON:
  ```json
  {"progress":{"bytesWritten":104,"bytesTotal":104},"finished":false,"phase":"write","error":null}
  ```
  `phase` проходит `enable → erase → write → verify → done` (или `error`),
  `error` непустой только при сбое (иначе `null`). Поля `progress` и `finished`
  сохранены для обратной совместимости.

## Установка

**PlatformIO** — положите папку `Updi` в `lib/` проекта, либо укажите через
`lib_deps` (например, после публикации в реестре):

```ini
lib_deps =
  migger/Updi@^1.0.0
```

**Arduino IDE** — скопируйте папку `Updi` в `~/Arduino/libraries/` (или
`Документы/Arduino/libraries/`), затем перезапустите IDE. В меню
*File → Examples → Updi* появятся примеры.

## Важные детали протокола

- **Baud только 62500** (16 мкс/бит) — иначе сдвиг RX на 1 бит и неверное чтение ACK.
- **NVM-ключ (`KEY "NVMProg "`) должен идти ПЕРВЫМ** — любое data-space чтение до
  входа в progmode роняет ACC-слой в error-state.
- **STS/ST читают 2 ACK** (после адреса и после данных), **STCS и KEY — без ACK**.
- **Chip erase** у разблокированного чипа — через NVMCTRL-команду `0x05`, не через KEY.
- Прошивка пишется во flash с адреса **0x8000**, страница 64 байта.

## Лицензия

MIT — см. [LICENSE](LICENSE).
