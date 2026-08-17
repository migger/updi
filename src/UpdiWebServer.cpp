#include "UpdiWebServer.h"

#ifdef ESP8266

// Flash в data-space UPDI tinyAVR 0/1-серии расположен с адреса 0x8000. Intel HEX
// от avr-objcopy адресует прошивку с 0x0000 (смещение внутри flash), поэтому к
// HEX-смещению (_hexBase) при записи/чтении нужно прибавлять эту базу.
static const uint16_t FLASH_BASE = 0x8000;

// ── Intel HEX: утилиты разбора ────────────────────────────

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static int hexByte(const char* s) {
  int hi = hexVal(s[0]);
  int lo = hexVal(s[1]);
  if (hi < 0 || lo < 0) return -1;
  return (hi << 4) | lo;
}

UpdiWebServer::~UpdiWebServer() {
  if (_updi) { delete _updi; _updi = nullptr; }
  if (_buf)  { free(_buf);  _buf = nullptr; }
}

// ── Регистрация эндпоинтов ────────────────────────────────
void UpdiWebServer::begin(ESP8266WebServer& server, const String& prefix, uint8_t pin) {
  _server = &server;
  _prefix = prefix;
  if (_updi) { delete _updi; }
  _updi = new UPDI(pin);

  // Инициализация UPDI-сессии (double break + CCDETDIS + длинный guard time).
  _updi->init_session();

  String up = prefix + "/upload";
  String pg = prefix + "/progress";
  server.on(up, HTTP_POST, [this]() { _handleUpload(); });
  server.on(pg, HTTP_GET,  [this]() { _handleProgress(); });
}

// ── Обработчики HTTP ──────────────────────────────────────
void UpdiWebServer::_handleUpload() {
  if (_flashing) {
    _server->send(409, "application/json", "{\"error\":\"busy\"}");
    return;
  }

  // Тело запроса: Intel HEX (Content-Type: text/plain).
  String body = _server->arg("plain");
  if (body.length() == 0) {
    _server->send(400, "application/json", "{\"error\":\"empty body\"}");
    return;
  }

  uint8_t* buf = nullptr;
  uint32_t size = 0;
  uint16_t base = 0;
  if (!_parseHex(body, buf, size, base)) {
    _server->send(400, "application/json", "{\"error\":\"invalid Intel HEX\"}");
    return;
  }

  _startFlash(buf, size, base);
  _server->send(200, "application/json", "{\"ok\":true}");
}

void UpdiWebServer::_handleProgress() {
  _server->send(200, "application/json", _progressJson());
}

// ── Фоновая прошивка ──────────────────────────────────────
void UpdiWebServer::_startFlash(uint8_t* buf, uint32_t size, uint16_t base) {
  _buf = buf;
  _size = size;
  _hexBase = base;
  _offset = 0;
  _verify = 0;
  _finished = false;
  _error = nullptr;
  _phase = PHASE_ENABLE;
  _flashing = true;
}

void UpdiWebServer::_fail(const char* msg) {
  Serial.println(msg);
  _error = msg;
  _phase = PHASE_ERROR;
}

// Один шаг прошивки. Звать из loop(): между шагами успевает работать веб-сервер,
// поэтому /progress отвечает и во время прошивки.
void UpdiWebServer::loop() {
  if (!_flashing) return;

  switch (_phase) {
    case PHASE_IDLE:   // не прошиваем — loop() сюда не заходит при !_flashing
      break;

    case PHASE_ENABLE:
      if (_updi->nvm_enable()) _phase = PHASE_ERASE;
      else _fail("NVM enable FAILED");
      break;

    case PHASE_ERASE:
      if (_updi->chip_erase()) _phase = PHASE_WRITE;
      else _fail("Chip erase FAILED");
      break;

    case PHASE_WRITE: {
      const size_t PAGE = 64;
      uint32_t pageStart = _offset;                 // _hexBase кратен 64
      size_t rem = (pageStart < _size) ? (_size - pageStart) : 0;
      size_t n = (rem > PAGE) ? PAGE : rem;
      _updi->write_flash_page((uint16_t)(FLASH_BASE + _hexBase + pageStart),
                              _buf + pageStart, n);
      _offset = pageStart + PAGE;
      if (_offset >= _size) _phase = PHASE_VERIFY;
      break;
    }

    case PHASE_VERIFY: {
      const uint32_t CHUNK = 32;
      for (uint32_t i = 0; i < CHUNK && _verify < _size; i++, _verify++) {
        uint16_t addr = (uint16_t)(FLASH_BASE + _hexBase + _verify);
        uint8_t actual = _updi->lds_byte(addr);
        if (actual != _buf[_verify]) {
          // Перечитываем: одиночный сбой чтения (сдвиг бита 7) — не ошибка.
          bool confirmed = true;
          for (uint8_t r = 0; r < 3; r++) {
            if (_updi->lds_byte(addr) == _buf[_verify]) { confirmed = false; break; }
          }
          if (confirmed) {
            Serial.printf("Verify mismatch @0x%04X: exp 0x%02X got 0x%02X\n",
                          addr, _buf[_verify], actual);
            _fail("Verify FAILED");
            return;
          }
        }
      }
      if (_verify >= _size) _phase = PHASE_DONE;
      break;
    }

    case PHASE_DONE:
      _updi->leave_progmode();
      _finished = true;
      _flashing = false;
      free(_buf);
      _buf = nullptr;
      Serial.println(F("Flashing done"));
      break;

    case PHASE_ERROR:
      _finished = true;
      _flashing = false;
      free(_buf);
      _buf = nullptr;
      break;
  }
}

// ── JSON прогресса ────────────────────────────────────────
String UpdiWebServer::_progressJson() const {
  uint32_t written = (_offset > _size) ? _size : _offset;
  String j;
  j.reserve(128);
  j = "{\"progress\":{\"bytesWritten\":";
  j += written;
  j += ",\"bytesTotal\":";
  j += _size;
  j += "},\"finished\":";
  j += (_finished ? "true" : "false");
  j += ",\"phase\":\"";
  j += _phaseName();
  j += "\"";
  if (_error) {
    j += ",\"error\":\"";
    j += _error;
    j += "\"";
  } else {
    j += ",\"error\":null";
  }
  j += "}";
  return j;
}

const char* UpdiWebServer::_phaseName() const {
  switch (_phase) {
    case PHASE_IDLE:   return "idle";
    case PHASE_ENABLE: return "enable";
    case PHASE_ERASE:  return "erase";
    case PHASE_WRITE:  return "write";
    case PHASE_VERIFY: return "verify";
    case PHASE_DONE:   return "done";
    case PHASE_ERROR:  return "error";
  }
  return "idle";
}

// ── Парсер Intel HEX ──────────────────────────────────────
// Собирает из HEX-строки плоский образ: out — malloc-буфер (0xFF в пропусках),
// size — длина, base — адрес первого байта. Возвращает false при синтаксической
// ошибке или неверной контрольной сумме.
bool UpdiWebServer::_parseHex(const String& hex, uint8_t*& out, uint32_t& size, uint16_t& base) {
  uint32_t extBase = 0;
  uint32_t minAddr = 0xFFFFFFFFUL;
  uint32_t maxAddr = 0;
  bool hasData = false;

  const int total = hex.length();

  // Проход 1: границы адресов + валидация синтаксиса/контрольных сумм.
  for (int pos = 0; pos < total; ) {
    int nl = hex.indexOf('\n', pos);
    if (nl < 0) nl = total;
    int len = nl - pos;
    const char* line = hex.c_str() + pos;
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) len--;

    if (len > 0 && line[0] == ':') {
      if (len < 11) return false;                       // запись короче минимума
      int cnt = hexByte(line + 1);
      if (cnt < 0) return false;
      int ah = hexByte(line + 3);
      int al = hexByte(line + 5);
      if (ah < 0 || al < 0) return false;
      int a = (ah << 8) | al;
      int type = hexByte(line + 7);
      if (type < 0) return false;
      if (9 + cnt * 2 + 2 > len) return false;          // не хватает данных/суммы

      int sum = cnt + (a >> 8) + (a & 0xFF) + type;
      for (int i = 0; i < cnt; i++) {
        int b = hexByte(line + 9 + i * 2);
        if (b < 0) return false;
        sum += b;
      }
      int ck = hexByte(line + 9 + cnt * 2);
      if (ck < 0) return false;
      if (((sum + ck) & 0xFF) != 0) return false;       // контрольная сумма

      if (type == 0x04) {                               // extended linear address
        extBase = (uint32_t)((hexByte(line + 9) << 8) | hexByte(line + 11)) << 16;
      } else if (type == 0x02) {                        // extended segment address
        extBase = (uint32_t)((hexByte(line + 9) << 8) | hexByte(line + 11)) << 4;
      } else if (type == 0x00) {                        // data
        uint32_t eff = extBase + (uint32_t)a;
        if (eff < minAddr) minAddr = eff;
        if (eff + cnt - 1 > maxAddr) maxAddr = eff + cnt - 1;
        hasData = true;
      } else if (type == 0x01) {                        // EOF
        break;
      }
    }

    pos = (nl < total) ? nl + 1 : total;
  }

  if (!hasData || minAddr > 0xFFFFUL || maxAddr > 0xFFFFUL) return false;

  size = maxAddr - minAddr + 1;
  base = (uint16_t)minAddr;
  out = (uint8_t*)malloc(size);
  if (!out) return false;
  memset(out, 0xFF, size);

  // Проход 2: заполнение образа.
  for (int pos = 0; pos < total; ) {
    int nl = hex.indexOf('\n', pos);
    if (nl < 0) nl = total;
    int len = nl - pos;
    const char* line = hex.c_str() + pos;
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) len--;

    if (len > 0 && line[0] == ':') {
      int cnt = hexByte(line + 1);
      int a = (hexByte(line + 3) << 8) | hexByte(line + 5);
      int type = hexByte(line + 7);

      if (type == 0x04) {
        extBase = (uint32_t)((hexByte(line + 9) << 8) | hexByte(line + 11)) << 16;
      } else if (type == 0x02) {
        extBase = (uint32_t)((hexByte(line + 9) << 8) | hexByte(line + 11)) << 4;
      } else if (type == 0x00) {
        uint32_t eff = extBase + (uint32_t)a;
        for (int i = 0; i < cnt; i++) {
          out[eff + i - minAddr] = (uint8_t)hexByte(line + 9 + i * 2);
        }
      } else if (type == 0x01) {
        break;
      }
    }

    pos = (nl < total) ? nl + 1 : total;
  }

  return true;
}

#endif  // ESP8266
