// Прошивка ATtiny402 по UPDI через веб-интерфейс.
//
// Эндпоинты:
//   POST http://<ip>/updi-firmware/upload    — Intel HEX в теле запроса
//   GET  http://<ip>/updi-firmware/progress  — JSON-прогресс
//
// Пример загрузки:
//   curl -X POST --data-binary @firmware.hex -H "Content-Type: text/plain" \
//        http://<ip>/updi-firmware/upload
//   curl http://<ip>/updi-firmware/progress

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <Updi.h>
#include <UpdiWebServer.h>

const char* WIFI_SSID = "YOUR_SSID";
const char* WIFI_PASS = "YOUR_PASSWORD";

ESP8266WebServer server(80);
UpdiWebServer updiWeb;

void setup() {
  Serial.begin(115200);
  delay(10);

  WiFi.begin(WIFI_SSID, WIFI_PASS);
  while (WiFi.status() != WL_CONNECTED) delay(500);
  Serial.print("IP: ");
  Serial.println(WiFi.localIP());

  server.begin();

  // Регистрируем эндпоинты: префикс "/updi-firmware", UPDI на GPIO14.
  // Префикс и пин можно поменять:
  //   updiWeb.begin(server, "/firmware", 12);
  updiWeb.begin(server, "/updi-firmware", 14);
}

void loop() {
  server.handleClient();  // обслуживание HTTP
  updiWeb.loop();         // фоновая прошивка (шаг за шагом)
}
