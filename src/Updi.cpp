#include "Updi.h"

// ── UPDI: физический уровень ─────────────────────────────
// Скорость. Цель определяет её по SYNCH (0x55) автоматически, жёсткой
// привязки нет. 62500 бит/с → 16 мкс/бит — стабильно для bit-bang через
// delayMicroseconds(). Допустимый диапазон при UPDI_clk = 4 МГц
// (Table 30-2): 0.075 … 225 kbps.
static const uint32_t UPDI_BAUD   = 62500;
static const uint8_t  UPDI_BIT_US = 1000000U / UPDI_BAUD;   // 16 мкс

// Таймаут ожидания ответа от цели / подъёма линии (5 мс).
static const uint16_t UPDI_TUPDI_TIMEOUT_US = 5000;

// BREAK: длинный LOW, сбрасывающий UPDI в исходное состояние. По даташиту
// длительность = 12 бит на минимальной скорости = 8192 × CLK_PER.
// При UPDI_clk = 4 МГц (default) → 24.6 мс. Шлём дважды ("double break"):
// первый BREAK может уйти на прерывание текущей операции (frame error),
// второй — уже при idle — гарантированно сбросит состояние.
static const uint32_t UPDI_BREAK_US = 24600;

UPDI::UPDI(uint8_t pin) : _pin(pin) {}

// Фрейм UPDI: START(0) + 8 бит (LSB first) + PARITY(чётный) + 2×STOP(1) = 12 бит.
// IRAM_ATTR: код держится в IRAM (не во flash) — на ESP8266 иначе при вызове
// возможен cache-miss с остановкой ядра, что собьёт битовый тайминг.
void IRAM_ATTR UPDI::send_byte(uint8_t b) {
  uint8_t ones = 0;
  for (uint8_t i = 0; i < 8; i++) ones += (b >> i) & 1;
  uint8_t parity = (ones & 1);   // 0 при чётном числе единиц

  noInterrupts();                // защита тайминга от Wi-Fi/ОС

  digitalWrite(_pin, LOW);                   // START
  delayMicroseconds(UPDI_BIT_US);

  for (uint8_t i = 0; i < 8; i++) {          // DATA, LSB first
    digitalWrite(_pin, (b >> i) & 1);
    delayMicroseconds(UPDI_BIT_US);
  }

  digitalWrite(_pin, parity);                // PARITY
  delayMicroseconds(UPDI_BIT_US);

  digitalWrite(_pin, HIGH);                  // STOP ×2
  delayMicroseconds(UPDI_BIT_US);
  delayMicroseconds(UPDI_BIT_US);

  interrupts();
}

// Отправить один BREAK: держит линию LOW на UPDI_BREAK_US, затем отпускает.
// Не критичен к битовому таймингу (мс-масштаб) → IRAM не требуется.
void UPDI::send_break() {
  pinMode(_pin, OUTPUT);
  digitalWrite(_pin, LOW);
  delayMicroseconds(UPDI_BREAK_US);
  digitalWrite(_pin, HIGH);           // idle high
  delayMicroseconds(UPDI_BIT_US * 4); // ~4 бита паузы, чтобы UPDI увидел idle
}

// Инициализация UPDI-сессии: double break сбрасывает UPDI в известное состояние,
// CCDETDIS отключает детект коллизий (нужен для open-drain bit-bang), а длинный
// guard time (GTVAL=7 → ~480 мкс) даёт хосту запас на переключение GPIO в INPUT
// под нагрузкой прерываний (WiFi и т.п.) — иначе цель может рассинхронизироваться.
void UPDI::init_session() {
  send_break();
  send_break();
  stcs(0x03, 0x08);  // CTRLB: CCDETDIS=1
  stcs(0x02, 0x07);  // CTRLA: GTVAL=7 (guard time 480 мкс)
}

// Принять один байт (12-битный фрейм UPDI). Пин должен быть в режиме INPUT.
// IRAM: битовый тайминг приёма критичен так же, как при передаче.
// Возвращает 0xEE при таймауте (нет ответа от цели).
uint8_t IRAM_ATTR UPDI::receive_byte() {
  uint8_t b = 0;
  noInterrupts();                // защита тайминга от Wi-Fi/ОС

  // Ждём стартовый бит (падающий фронт). До него UPDI держит guard time (IDLE).
  uint32_t t0 = micros();
  while (digitalRead(_pin) == HIGH) {
    if (micros() - t0 > UPDI_TUPDI_TIMEOUT_US) { interrupts(); return 0xEE; }
  }

  // 1.5 бита от фронта → центр первого бита данных (старт-бит + полбита).
  delayMicroseconds(UPDI_BIT_US + UPDI_BIT_US / 2);

  // 8 бит данных, LSB first.
  for (uint8_t i = 0; i < 8; i++) {
    b |= (digitalRead(_pin) ? 1 : 0) << i;
    delayMicroseconds(UPDI_BIT_US);
  }

  // Пропускаем PARITY + 2×STOP (3 бита), чтобы фрейм гарантированно завершился.
  delayMicroseconds(UPDI_BIT_US * 3);

  interrupts();
  return b;
}

// ── Проверка наличия цели ────────────────────────────────
// ATtiny402 (0-серия): UPDI всегда включён, отдельный enable не нужен.
// SYNCH тут не шлём — каждый ldcs сам отправляет SYNCH перед инструкцией
// (лишний SYNCH был бы принят целью как инструкция и сбил бы протокол).
// Возвращает true, если цель подключена (линия подтянута вверх).
bool UPDI::target_present() {
  pinMode(_pin, INPUT);
  uint32_t t0 = micros();
  while (digitalRead(_pin) == LOW) {
    if (micros() - t0 > UPDI_TUPDI_TIMEOUT_US) return false;
  }
  return true;
}

// ── Чтение CS-регистра UPDI через LDCS ───────────────────
// LDCS = 0x80 | addr читает байт из CS-пространства UPDI (16 байт, 0x00-0x0F).
// После инструкции UPDI возвращает значение регистра одним байтом.
uint8_t UPDI::ldcs(uint8_t addr) {
  pinMode(_pin, OUTPUT);
  digitalWrite(_pin, HIGH);                // idle high
  send_byte(0x55);                         // SYNCH
  send_byte(0x80 | (addr & 0x0F));         // LDCS

  pinMode(_pin, INPUT);                    // переключаемся на приём
  return receive_byte();                   // значение регистра
}

// ── Чтение байта из data-space через LDS (прямая адресация) ──
// LDS = 0x04 (SizeA=Word/2 байта адреса, SizeB=Byte/1 байт данных).
// Порядок: SYNCH → LDS → addr_lo → addr_hi → [guard time] → 1 байт данных.
// Адрес передаётся младшим байтом вперёд (LSB first).
uint8_t UPDI::lds_byte(uint16_t addr) {
  pinMode(_pin, OUTPUT);
  digitalWrite(_pin, HIGH);                // idle high
  send_byte(0x55);                         // SYNCH
  send_byte(0x04);                         // LDS: SizeA=Word, SizeB=Byte
  send_byte(addr & 0xFF);                  // адрес: младший байт
  send_byte((addr >> 8) & 0xFF);           // адрес: старший байт

  pinMode(_pin, INPUT);                    // переключаемся на приём
  return receive_byte();                   // данные
}

// ── Запись в CS-регистр через STCS ───────────────────────
// STCS = 0xC0 | addr, затем 1 байт данных. Ответа нет.
void UPDI::stcs(uint8_t addr, uint8_t value) {
  pinMode(_pin, OUTPUT);
  digitalWrite(_pin, HIGH);                // idle high
  send_byte(0x55);                         // SYNCH
  send_byte(0xC0 | (addr & 0x0F));         // STCS
  send_byte(value);                        // данные
}

// ── Отправка KEY (активация защищённых интерфейсов) ──────
// KEY = 0xE0 (64-битный ключ), затем 8 байт ключа (LSB first). Ответа нет.
void UPDI::key(const uint8_t k[8]) {
  pinMode(_pin, OUTPUT);
  digitalWrite(_pin, HIGH);                // idle high
  send_byte(0x55);                         // SYNCH
  send_byte(0xE0);                         // KEY (64-bit)
  for (uint8_t i = 0; i < 8; i++) {
    send_byte(k[i]);                       // ключ, LSB first
  }
}

// ── Запись слова (2 байта) в data-space через STS ────────
// STS = 0x45 (SizeA=Word, SizeB=Word). Адрес/данные LSB first.
// Как pymcuprog: после адреса и после данных читаем ACK (0x40).
void UPDI::sts_word(uint16_t addr, uint16_t word) {
  pinMode(_pin, OUTPUT);
  digitalWrite(_pin, HIGH);                // idle high
  send_byte(0x55);                         // SYNCH
  send_byte(0x45);                         // STS: SizeA=Word, SizeB=Word
  send_byte(addr & 0xFF);                  // адрес: младший
  send_byte((addr >> 8) & 0xFF);           // адрес: старший
  pinMode(_pin, INPUT);
  receive_byte();                          // ACK после адреса
  pinMode(_pin, OUTPUT);
  digitalWrite(_pin, HIGH);
  send_byte(word & 0xFF);                  // данные: младший
  send_byte((word >> 8) & 0xFF);           // данные: старший
  pinMode(_pin, INPUT);
  receive_byte();                          // ACK после данных
}

// ── Запись байта в data-space через STS ──────────────────
// STS = 0x44 (SizeA=Word, SizeB=Byte). Адрес LSB first. С чтением ACK.
void UPDI::sts_byte(uint16_t addr, uint8_t value) {
  pinMode(_pin, OUTPUT);
  digitalWrite(_pin, HIGH);                // idle high
  send_byte(0x55);                         // SYNCH
  send_byte(0x44);                         // STS: SizeA=Word, SizeB=Byte
  send_byte(addr & 0xFF);                  // адрес: младший
  send_byte((addr >> 8) & 0xFF);           // адрес: старший
  pinMode(_pin, INPUT);
  receive_byte();                          // ACK после адреса
  pinMode(_pin, OUTPUT);
  digitalWrite(_pin, HIGH);
  send_byte(value);                        // данные
  pinMode(_pin, INPUT);
  receive_byte();                          // ACK после данных
}

// ── Установить указатель (ST *ptr = addr) — с чтением ACK ──
void UPDI::st_ptr(uint16_t addr) {
  pinMode(_pin, OUTPUT);
  digitalWrite(_pin, HIGH);
  send_byte(0x55);                         // SYNCH
  send_byte(0x69);                         // ST | PTR_ADDRESS | DATA_16
  send_byte(addr & 0xFF);
  send_byte((addr >> 8) & 0xFF);
  pinMode(_pin, INPUT);
  receive_byte();                          // ACK (0x40)
}

// ── Прочитать байт из указателя (LD *ptr++) ───────────────
uint8_t UPDI::ld_ptr_inc() {
  pinMode(_pin, OUTPUT);
  digitalWrite(_pin, HIGH);
  send_byte(0x55);                         // SYNCH
  send_byte(0x24);                         // LD | PTR_INC | DATA_8
  pinMode(_pin, INPUT);
  return receive_byte();
}

static const char* pesig_name(uint8_t v) {
  switch (v & 0x07) {
    case 0x0: return "No error";
    case 0x1: return "Parity error";
    case 0x2: return "Frame error";
    case 0x3: return "Access timeout";
    case 0x4: return "Clock recovery error";
    case 0x5: return "Reserved";
    case 0x6: return "Reserved";
    case 0x7: return "Contention error";
  }
  return "?";
}

static const char* updiclksel_name(uint8_t v) {
  switch (v & 0x03) {
    case 0x1: return "16 MHz";
    case 0x2: return "8 MHz";
    case 0x3: return "4 MHz (default)";
    default:  return "Reserved";
  }
}

static const char* crc_status_name(uint8_t v) {
  switch (v & 0x07) {
    case 0x0: return "not enabled";
    case 0x1: return "busy";
    case 0x2: return "done OK";
    case 0x4: return "done FAILED";
    default:  return "reserved";
  }
}

// Распечатать все CS-регистры UPDI с расшифровкой битовых полей.
void UPDI::dump_registers() {
  uint8_t v;

  v = ldcs(0x00);
  Serial.printf("STATUSA        (0x00) = 0x%02X  UPDIREV=%u\n", v, (v >> 4) & 0x0F);

  v = ldcs(0x01);
  Serial.printf("STATUSB        (0x01) = 0x%02X  PESIG=0x%X (%s)\n", v, v & 0x07, pesig_name(v));

  v = ldcs(0x02);
  Serial.printf("CTRLA          (0x02) = 0x%02X  IBDLY=%u PARD=%u DTD=%u RSD=%u GTVAL=0x%X\n",
                v, (v >> 7) & 1, (v >> 5) & 1, (v >> 4) & 1, (v >> 3) & 1, v & 0x07);

  v = ldcs(0x03);
  Serial.printf("CTRLB          (0x03) = 0x%02X  NACKDIS=%u CCDETDIS=%u UPDIDIS=%u\n",
                v, (v >> 4) & 1, (v >> 3) & 1, (v >> 2) & 1);

  v = ldcs(0x07);
  Serial.printf("ASI_KEY_STATUS (0x07) = 0x%02X  UROWWRITE=%u NVMPROG=%u CHIPERASE=%u\n",
                v, (v >> 5) & 1, (v >> 4) & 1, (v >> 3) & 1);

  v = ldcs(0x08);
  Serial.printf("ASI_RESET_REQ  (0x08) = 0x%02X  RSTREQ[0]=%u (%s)\n",
                v, v & 0x01, (v & 0x01) ? "reset active" : "no reset");

  v = ldcs(0x09);
  Serial.printf("ASI_CTRLA      (0x09) = 0x%02X  UPDICLKSEL=0x%X (%s)\n",
                v, v & 0x03, updiclksel_name(v));

  v = ldcs(0x0A);
  Serial.printf("ASI_SYS_CTRLA  (0x0A) = 0x%02X  UROWWRITE_FINAL=%u CLKREQ=%u\n",
                v, (v >> 1) & 1, v & 1);

  v = ldcs(0x0B);
  Serial.printf("ASI_SYS_STATUS (0x0B) = 0x%02X  RSTSYS=%u INSLEEP=%u NVMPROG=%u UROWPROG=%u LOCKSTATUS=%u\n",
                v, (v >> 5) & 1, (v >> 4) & 1, (v >> 3) & 1, (v >> 2) & 1, v & 1);

  v = ldcs(0x0C);
  Serial.printf("ASI_CRC_STATUS (0x0C) = 0x%02X  CRC_STATUS=0x%X (%s)\n",
                v, v & 0x07, crc_status_name(v));
}

// ── Чтение и печать ID устройства (SIGROW) ────────────────
// SIGROW в data-space по адресу 0x1100: DEVICEID0..2 (3 байта).
void UPDI::read_device_id() {
  uint8_t id0 = lds_byte(0x1100);
  uint8_t id1 = lds_byte(0x1101);
  uint8_t id2 = lds_byte(0x1102);

  Serial.printf("Device ID: 0x%02X 0x%02X 0x%02X", id0, id1, id2);

  if (id0 == 0x1E && id1 == 0x92 && id2 == 0x27) {
    Serial.println(F("  (ATtiny402)"));
  } else if (id0 == 0x1E && id1 == 0x91 && id2 == 0x23) {
    Serial.println(F("  (ATtiny202)"));
  } else {
    Serial.println(F("  (unknown)"));
  }
}

// ── NVM-программирование ────────────────────────────────
// Ключ NVM (LSB first, т.е. перевёрнутая ASCII-строка):
//   NVMPROG: "NVMProg " -> 0x4E564D50726F6720
static const uint8_t KEY_NVMPROG[8] = {0x20, 0x67, 0x6F, 0x72, 0x50, 0x4D, 0x56, 0x4E};

// Сброс системы через ASI_RESET_REQ (0x08): 0x59 = reset, 0x00 = clear.
void UPDI::nvm_reset() {
  stcs(0x08, 0x59);
  stcs(0x08, 0x00);
}

// Ожидание готовности NVM-контроллера (STATUS: не busy, нет ошибки записи).
bool UPDI::wait_flash_ready() {
  for (uint16_t i = 0; i < 1000; i++) {
    uint8_t st = lds_byte(0x1002);   // NVMCTRL.STATUS
    if (st == 0xEE) { delay(1); continue; }      // таймаут чтения — пробуем ещё
    if (st & (1 << 2)) return false;             // WRERROR
    if (!(st & 0x03)) return true;               // не FBUSY и не EEBUSY
    delay(1);
  }
  return false;
}

// NVM enable (enter progmode): активируем NVMPROG KEY, сбрасываем, ждём NVMPROG==1.
bool UPDI::nvm_enable() {
  // Если уже в progmode (после сбоя) — пропускаем ключ.
  {
    uint8_t st = ldcs(0x0B);
    if (st != 0xEE && (st & 0x08)) return true;  // NVMPROG уже 1
  }
  key(KEY_NVMPROG);
  nvm_reset();
  for (uint16_t i = 0; i < 200; i++) {
    uint8_t st = ldcs(0x0B);                     // ASI_SYS_STATUS
    if (st != 0xEE && (st & 0x08)) return true;  // NVMPROG == 1 (bit 3)
    delay(1);
  }
  Serial.printf("SYS_STATUS after reset: 0x%02X\n", ldcs(0x0B));
  return false;
}

// Chip erase через NVM-контроллер (CMD=CHIP_ERASE=0x05). Требует progmode.
bool UPDI::chip_erase() {
  if (!wait_flash_ready()) return false;
  sts_byte(0x1000, 0x05);  // NVMCTRL.CTRLA = CHIP_ERASE
  return wait_flash_ready();
}

// Выход из progmode: сброс системы + double break (снимает NVMPROG, отпускает CPU).
void UPDI::leave_progmode() {
  nvm_reset();         // сброс системы — завершить NVM-программирование
  send_break();        // double break — сброс UPDI, снять NVMPROG
  send_break();
}

// Запись прошивки во flash (0x8000+), дополняя 0xFF до целой страницы (64 байта).
// Механизм (как pymcuprog): очистить page buffer (0x04) -> заполнить STS-словами
// -> команда WRITE_PAGE (0x01) -> дождаться готовности. Адрес страницы задаётся
// адресом записи в буфер; NVMCTRL.ADDR для flash не нужен.
void UPDI::write_flash(const uint8_t* firmware, size_t size) {
  const uint16_t FLASH_BASE = 0x8000;
  const size_t   PAGE_SIZE  = 64;   // байт на страницу

  size_t padded = ((size + PAGE_SIZE - 1) / PAGE_SIZE) * PAGE_SIZE;

  for (size_t page = 0; page < padded; page += PAGE_SIZE) {
    // 1. Очистить page buffer.
    sts_byte(0x1000, 0x04);  // NVMCTRL.CTRLA = PAGE_BUFFER_CLR
    wait_flash_ready();

    // 2. Заполнить page buffer (32 слова по 2 байта).
    for (size_t off = 0; off < PAGE_SIZE; off += 2) {
      size_t idx = page + off;
      uint8_t lo = (idx     < size) ? pgm_read_byte(&firmware[idx])     : 0xFF;
      uint8_t hi = (idx + 1 < size) ? pgm_read_byte(&firmware[idx + 1]) : 0xFF;
      sts_word(FLASH_BASE + idx, lo | ((uint16_t)hi << 8));
    }

    // 3. Записать страницу (WRITE_PAGE).
    sts_byte(0x1000, 0x01);  // NVMCTRL.CTRLA = WRITE_PAGE
    wait_flash_ready();
  }
}

// Запись одной страницы flash (64 байта) по адресу addr (должен быть кратен 64).
// data — источник в RAM; len байт данных (≤64), остаток страницы дополняется 0xFF.
// Используется веб-загрузчиком для пошаговой прошивки с отслеживанием прогресса.
void UPDI::write_flash_page(uint16_t addr, const uint8_t* data, size_t len) {
  const size_t PAGE_SIZE = 64;

  // 1. Очистить page buffer.
  sts_byte(0x1000, 0x04);  // NVMCTRL.CTRLA = PAGE_BUFFER_CLR
  wait_flash_ready();

  // 2. Заполнить page buffer (32 слова по 2 байта), недозаполненные — 0xFF.
  for (size_t off = 0; off < PAGE_SIZE; off += 2) {
    uint8_t lo = (off     < len) ? data[off]     : 0xFF;
    uint8_t hi = (off + 1 < len) ? data[off + 1] : 0xFF;
    sts_word(addr + off, lo | ((uint16_t)hi << 8));
  }

  // 3. Записать страницу (WRITE_PAGE).
  sts_byte(0x1000, 0x01);  // NVMCTRL.CTRLA = WRITE_PAGE
  wait_flash_ready();
}

// Полный цикл: NVM enable -> chip erase -> запись -> верификация -> выход.
void UPDI::program_firmware(const uint8_t* firmware, size_t size) {
  // Восстановление: сброс системы, если NVM-контроллер завис после сбоя.
  nvm_reset();
  delay(10);

  // 1. NVM enable (enter progmode).
  Serial.println(F("NVM enable..."));
  if (!nvm_enable()) { Serial.println(F("NVM enable FAILED")); return; }
  Serial.println(F("NVM enable OK"));

  // 2. Chip erase через NVM-контроллер.
  Serial.println(F("Chip erase..."));
  if (!chip_erase()) { Serial.println(F("Chip erase FAILED")); return; }
  Serial.println(F("Chip erase OK"));

  // 3. Запись flash.
  Serial.println(F("Writing flash..."));
  write_flash(firmware, size);
  Serial.println(F("Flash written"));

  // 4. Верификация. Одиночный сбой чтения (сдвиг бита 7 на стороне RX из-за
  // нестабильного baud RC-генератора ATtiny) не считаем ошибкой: перечитываем
  // байт; ошибкой считаем только устойчивое несовпадение.
  Serial.println(F("Verifying..."));
  bool ok = true;
  for (size_t i = 0; i < size; i++) {
    uint8_t expected = pgm_read_byte(&firmware[i]);
    uint16_t addr = 0x8000 + i;
    uint8_t actual = lds_byte(addr);
    if (actual != expected) {
      bool confirmed = true;
      for (uint8_t r = 0; r < 3; r++) {
        if (lds_byte(addr) == expected) { confirmed = false; break; }
      }
      if (confirmed) {
        Serial.printf("Mismatch @0x%04X: exp 0x%02X got 0x%02X\n", addr, expected, actual);
        ok = false;
        break;
      }
    }
  }
  Serial.println(ok ? F("Verify OK") : F("Verify FAILED"));

  // 5. Выход из progmode.
  leave_progmode();
}
