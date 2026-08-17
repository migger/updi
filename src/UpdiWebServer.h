#pragma once

#include <Arduino.h>

// Веб-обвязка доступна только на ESP8266 (ESP8266WebServer).
#ifdef ESP8266

#include <ESP8266WebServer.h>
#include "Updi.h"

// Регистрирует на ESP8266WebServer эндпоинты прошивки по UPDI:
//   POST <prefix>/upload   — Intel HEX в теле запроса → фоновая прошивка
//   GET  <prefix>/progress — JSON: {"progress":{"bytesWritten":N,"bytesTotal":M},
//                             "finished":bool,"phase":"...","error":null|"..."}
class UpdiWebServer {
public:
  // server — инстанс веб-сервера; prefix — URL-префикс (по умолч. "/updi-firmware");
  // pin — GPIO, к которому подключён UPDI (по умолч. 14).
  void begin(ESP8266WebServer& server, const String& prefix = "/updi-firmware", uint8_t pin = 14);

  // Движок фоновой прошивки. Звать в loop() скетча рядом с server.handleClient().
  void loop();

  bool isFlashing() const { return _flashing; }

  ~UpdiWebServer();

private:
  enum Phase {
    PHASE_IDLE,     // не прошиваем (до/после сессии)
    PHASE_ENABLE,   // вход в progmode
    PHASE_ERASE,    // стирание чипа
    PHASE_WRITE,    // запись страницами
    PHASE_VERIFY,   // верификация
    PHASE_DONE,     // завершено
    PHASE_ERROR     // ошибка
  };

  ESP8266WebServer* _server = nullptr;
  UPDI* _updi = nullptr;
  String _prefix;

  bool _flashing = false;
  Phase _phase = PHASE_IDLE;
  bool _finished = false;

  uint8_t* _buf = nullptr;       // распарсенный образ прошивки
  uint32_t _size = 0;            // размер образа
  uint16_t _hexBase = 0;         // HEX-смещение первого байта (minAddr), не адрес во flash
  uint32_t _offset = 0;          // сколько байт записано (для прогресса)
  uint32_t _verify = 0;          // курсор верификации
  const char* _error = nullptr;  // текст последней ошибки (null, если её нет)

  void _handleUpload();
  void _handleProgress();
  bool _parseHex(const String& hex, uint8_t*& out, uint32_t& size, uint16_t& base);
  void _startFlash(uint8_t* buf, uint32_t size, uint16_t base);
  void _fail(const char* msg);
  String _progressJson() const;
  const char* _phaseName() const;
};

#endif  // ESP8266
