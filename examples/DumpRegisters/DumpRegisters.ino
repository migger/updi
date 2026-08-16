// Чтение регистров и Device ID ATtiny402 по UPDI.
//
// Подключение: UPDI (PA0, pin 5) → GPIO хоста через резистор 4.7 кОм.
// Здесь взят D5 NodeMCU v3 = GPIO14.

#include <Updi.h>

const uint8_t UPDI_PIN = 14;

UPDI updi(UPDI_PIN);

void setup() {
  Serial.begin(115200);
  delay(10);

  Serial.println(F("UPDI init..."));

  // Сброс UPDI в известное состояние (double break).
  updi.send_break();
  updi.send_break();

  // Стартовая настройка сессии: CTRLB.CCDETDIS = 1.
  updi.stcs(0x03, 0x08);

  if (updi.target_present()) {
    Serial.println(F("Target present"));
  } else {
    Serial.println(F("Target NOT found"));
    return;
  }

  updi.dump_registers();
  updi.read_device_id();
}

void loop() {
}
