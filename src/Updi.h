#pragma once

#include <Arduino.h>

// IRAM_ATTR — атрибут размещения кода в IRAM (ESP8266/ESP32): без него
// cache-miss при вызове из flash сбивает битовый тайминг. На других ядрах
// (AVR и т.п.) макроса нет — оставляем пустым, чтобы библиотека собиралась везде.
#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif

// Драйвер UPDI-интерфейса (bit-bang) для микроконтроллеров 0/1-серии Microchip
// (ATtiny402 и т.п.). Экземпляр привязывается к одному GPIO, к которому
// подключена линия UPDI цели.
class UPDI {
public:
  explicit UPDI(uint8_t pin);

  // ── Физический уровень ──
  void send_break();          // BREAK: сброс UPDI в исходное состояние
  bool target_present();      // есть ли цель на линии (линия подтянута вверх)
  void init_session();        // double break + CCDETDIS + длинный guard time (GTVAL=7)

  // ── Примитивы протокола ──
  uint8_t ldcs(uint8_t addr);                // LDCS — чтение CS-регистра
  uint8_t lds_byte(uint16_t addr);           // LDS — чтение байта data-space
  void stcs(uint8_t addr, uint8_t value);    // STCS — запись CS-регистра
  void key(const uint8_t k[8]);              // KEY — активация защищённых интерфейсов
  void sts_word(uint16_t addr, uint16_t word); // STS — запись слова data-space
  void sts_byte(uint16_t addr, uint8_t value); // STS — запись байта data-space
  void st_ptr(uint16_t addr);                // ST ptr — установить указатель
  uint8_t ld_ptr_inc();                      // LD ptr++ — чтение из указателя

  // ── Диагностика ──
  void dump_registers();      // распечатать все CS-регистры с расшифровкой полей
  void read_device_id();      // прочитать и напечатать Device ID (SIGROW)

  // ── NVM-программирование ──
  void nvm_reset();           // сброс системы через ASI_RESET_REQ
  bool wait_flash_ready();    // ждать готовности NVM-контроллера
  bool nvm_enable();          // вход в progmode (NVMPROG KEY + reset)
  bool chip_erase();          // erase чипа через NVMCTRL (CMD=0x05)
  void leave_progmode();      // выход из progmode (reset + double break)
  void write_flash(const uint8_t* firmware, size_t size);      // запись во flash 0x8000+
  void write_flash_page(uint16_t addr, const uint8_t* data, size_t len); // запись одной страницы flash (RAM)
  void program_firmware(const uint8_t* firmware, size_t size); // полный цикл прошивки

private:
  uint8_t _pin;

  void IRAM_ATTR send_byte(uint8_t b);
  uint8_t IRAM_ATTR receive_byte();
};
