#include <ESP8266WiFi.h>
#include <ArduinoOTA.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>
#include <EEPROM.h>
#include "ESP8266Ping.h"

// ================== Пины и константы реле (как было) ==================
//const IPAddress remote_ip(87, 250, 250, 242); // адрес для пинга
unsigned long previousMillis = 0;
const long interval = 300;   // интервал между пингами в сек
const long T_ROUTER = 60;    // время ожидания загрузки роутера в сек
const long T_RELAY = 5;      // задержка от выключения реле до включения в сек

int PIN_RELAY = 12;
int PIN_LED = 13;
int PIN_BUTTON = 0;
int COUNT_PING = 0;          // количество попыток при отсутствии пинга
int COUNT_PING_MAX = 2;      // макс. количество отсутствия пинга до перезагрузки роутера
int COUNT_WIFI = 0;          // счетчик попыток подключения к WiFi
int COUNT_WIFI_MAX = 60;     // таймаут подключения к WiFi в сек
int COUNT_RELOAD = 0;        // сколько раз плата перезагружала роутер
String LAST_PING = "—";      // результат последнего пинга

// ================== Режим настройки WiFi ==================
const char* AP_NAME = "Relay_Setup";
const char* AP_PASS = "12345678";

// ================== Народный мониторинг ==================
const char* NM_HOST = "narodmon.ru";
const int   NM_PORT = 8283;
const unsigned long NM_INTERVAL = 300;  // период отправки данных, сек
unsigned long nmPrevious = 0;
bool manualRelay = false;               // true — реле выключено командой с народмона, автологика остановлена
String LAST_NM = "не отправлялось";

#define EEPROM_SIZE 512
#define SSID_ADDR   0
#define PASS_ADDR   32
#define DELAY_ADDR 100                 // адрес хранения задержки старта (4 байта)
#define PING_ADDR   150          // адрес хранения цели пинга (64 байта)

unsigned long START_DELAY = 60;        // задержка перед стартом реле, сек (значение по умолчанию)
bool startDelayActive = true;
unsigned long startDelayStart = 0;
unsigned long startDelayMs = 60000;    // загружается из EEPROM в setup()
String PING_TARGET = "87.250.250.242"; // цель пинга по умолчанию

ESP8266WebServer server(80);
DNSServer dns;
bool apMode = false;

//int CONNECT_FAILS = 0;                 // сколько раз подряд не удалось подключиться
//const int CONNECT_FAILS_MAX = 3;       // после стольких неудач открываем режим настройки

unsigned long apBlinkMillis = 0;

// ================== Работа с EEPROM ==================
void saveCredentials(const String& ssid, const String& pass) {
  EEPROM.begin(EEPROM_SIZE);
  for (int i = 0; i < 32; i++) EEPROM.write(SSID_ADDR + i, i < ssid.length() ? ssid[i] : 0);
  for (int i = 0; i < 64; i++) EEPROM.write(PASS_ADDR + i, i < pass.length() ? pass[i] : 0);
  EEPROM.commit();
  EEPROM.end();
}

void saveStartDelay(unsigned long sec) {
  EEPROM.begin(EEPROM_SIZE);
  EEPROM.put(DELAY_ADDR, sec);
  EEPROM.commit();
  EEPROM.end();
}

unsigned long readStartDelay() {
  EEPROM.begin(EEPROM_SIZE);
  unsigned long sec;
  EEPROM.get(DELAY_ADDR, sec);
  EEPROM.end();
  // если в EEPROM мусор (первый запуск) или неадекватное значение — дефолт
  if (sec == 0xFFFFFFFF || sec == 0 || sec > 3600) return 60;
  return sec;
}

void savePingTarget(const String& target) {
  EEPROM.begin(EEPROM_SIZE);
  for (int i = 0; i < 64; i++) EEPROM.write(PING_ADDR + i, i < target.length() ? target[i] : 0);
  EEPROM.commit();
  EEPROM.end();
}

String readPingTarget() {
  EEPROM.begin(EEPROM_SIZE);
  char buf[65]; memset(buf, 0, sizeof(buf));
  for (int i = 0; i < 64; i++) buf[i] = EEPROM.read(PING_ADDR + i);
  EEPROM.end();
  String s = "";
  for (int i = 0; i < 64; i++) {
    char c = buf[i];
    if (c == 0) break;
    if (c < 32 || c > 126) break; // мусор (0xFF) — обрываем
    s += c;
  }
  if (s.length() == 0) return "87.250.250.242"; // дефолт
  return s;
}

String readSsid() {
  EEPROM.begin(EEPROM_SIZE);
  char buf[33]; memset(buf, 0, sizeof(buf));
  for (int i = 0; i < 32; i++) buf[i] = EEPROM.read(SSID_ADDR + i);
  EEPROM.end();
  return String(buf);
}

String readPass() {
  EEPROM.begin(EEPROM_SIZE);
  char buf[65]; memset(buf, 0, sizeof(buf));
  for (int i = 0; i < 64; i++) buf[i] = EEPROM.read(PASS_ADDR + i);
  EEPROM.end();
  return String(buf);
}

// ================== Список сетей для страницы настройки ==================
String getNetworksList() {
  int n = WiFi.scanNetworks();
  String options = "";
  for (int i = 0; i < n; i++) {
    int rssi = WiFi.RSSI(i);
    int quality = constrain(2 * (rssi + 100), 0, 100);
    String ssid = WiFi.SSID(i);
    ssid.replace("\\", "\\\\");
    ssid.replace("\"", "\\\"");
    options += "<option value=\"" + ssid + "\">" + ssid + " (" + String(quality) + "%)</option>";
  }
  return options;
}

//Страница настроек для обычного режима
const char SETTINGS_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="ru">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Настройки</title>
<style>
  body{font-family:Arial,sans-serif;background:#f0f2f5;margin:0;padding:20px}
  .card{max-width:400px;margin:30px auto;background:#fff;border-radius:12px;
        padding:24px;box-shadow:0 2px 10px rgba(0,0,0,.1)}
  h2{text-align:center;color:#333;margin-top:0}
  label{display:block;margin-top:14px;color:#555;font-size:14px}
  input[type=number]{width:100%;padding:10px;margin-top:6px;
        border:1px solid #ccc;border-radius:8px;box-sizing:border-box;font-size:15px}
  button{width:100%;padding:12px;margin-top:20px;border:none;border-radius:8px;
        background:#0078d7;color:#fff;font-size:16px;cursor:pointer}
  .info{text-align:center;color:#888;font-size:13px;margin-top:16px}
</style>
</head>
<body>
<div class="card">
  <h2>Настройки</h2>
  <form method="POST" action="/savesettings">
    <label>Задержка перед стартом реле после подачи питания (секунды):</label>
    <input type="number" name="delay" min="0" max="3600" value="%DELAY%">
    <label>Адрес для пинга (IP или имя, например ya.ru):</label>
    <input type="text" name="ping" value="%PING%">
    <button type="submit">Сохранить</button>
  </form>
  <div class="info">Вступает в силу после сохранения</div>
</div>
</body>
</html>
)rawliteral";

// ================== Страница настройки WiFi ==================
const char PAGE_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="ru">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Настройка WiFi</title>
<style>
  body{font-family:Arial,sans-serif;background:#f0f2f5;margin:0;padding:20px}
  .card{max-width:400px;margin:30px auto;background:#fff;border-radius:12px;
        padding:24px;box-shadow:0 2px 10px rgba(0,0,0,.1)}
  h2{text-align:center;color:#333}
  label{display:block;margin-top:14px;color:#555;font-size:14px}
  select,input[type=text],input[type=password]{width:100%;padding:10px;margin-top:6px;
        border:1px solid #ccc;border-radius:8px;box-sizing:border-box;font-size:15px}
  button{width:100%;padding:12px;margin-top:20px;border:none;border-radius:8px;
        background:#0078d7;color:#fff;font-size:16px;cursor:pointer}
  .info{text-align:center;color:#888;font-size:13px;margin-top:16px}
</style>
</head>
<body>
<div class="card">
  <h2>Настройка WiFi</h2>
  <form method="POST" action="/save">
    <label>Сеть (выберите из списка):</label>
    <select id="net" onchange="document.getElementById('ssid').value=this.value">%NETWORKS%</select>
    <label>Имя сети (SSID):</label>
    <input type="text" id="ssid" name="ssid" value="%SAVEDSSID%">
    <label>Пароль:</label>
    <input type="password" name="pass" value="%SAVEDPASS%">
    <label>Задержка перед стартом реле (сек):</label>
    <input type="number" name="delay" min="0" max="3600" value="%DELAY%">
    <label>Адрес для пинга (IP или имя, например ya.ru):</label>
    <input type="text" name="ping" value="%PING%">
    <button type="submit">Сохранить и перезагрузить</button>
  </form>
  <div class="info">После сохранения плата перезагрузится и подключится к сети</div>
</div>
</body>
</html>
)rawliteral";

const char SAVE_PAGE[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html><head><meta charset="UTF-8"><title>Готово</title></head>
<body style="font-family:Arial;text-align:center;padding-top:60px">
  <h2>Настройки сохранены</h2>
  <p>Плата перезагружается...</p>
</body></html>
)rawliteral";

// ================== Страница статуса (обычный режим, JS-обновление) ==================
const char STATUS_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="ru">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Статус реле</title>
<style>
  body{font-family:Arial,sans-serif;background:#f0f2f5;margin:0;padding:20px}
  .card{max-width:420px;margin:30px auto;background:#fff;border-radius:12px;
        padding:24px;box-shadow:0 2px 10px rgba(0,0,0,.1)}
  h2{text-align:center;color:#333;margin-top:0}
  table{width:100%;border-collapse:collapse;font-size:15px}
  td{padding:8px 4px;border-bottom:1px solid #eee;color:#444}
  td:first-child{color:#888;width:50%}
  .ok{color:#1a9b4b;font-weight:bold}
  .bad{color:#c0392b;font-weight:bold}
  .footer{text-align:center;color:#aaa;font-size:12px;margin-top:14px}
</style>
</head>
<body>
<div class="card">
  <h2>Статус реле</h2>
  <table>
    <tr><td>Сеть</td><td id="ssid">—</td></tr>
    <tr><td>IP адрес</td><td id="ip">—</td></tr>
    <tr><td>Сигнал WiFi</td><td id="rssi">—</td></tr>
    <tr><td>Время работы</td><td id="uptime">—</td></tr>
    <tr><td>Реле</td><td id="relay">—</td></tr>
    <tr><td>Последний пинг</td><td id="ping">—</td></tr>
    <tr><td>Цель пинга</td><td id="target">—</td></tr>
    <tr><td>Пропущено пингов подряд</td><td id="pingcount">—</td></tr>
    <tr><td>Народный мониторинг</td><td id="nm">—</td></tr>
    <tr><td>Перезагрузок роутера</td><td id="reboots">—</td></tr>
  </table>
  <p style="text-align:center"><a href="/settings">Настройки</a></p>
  <div class="footer">Обновляется каждые 5 секунд</div>
</div>
<script>
function update() {
  fetch('/status')
    .then(r => r.json())
    .then(d => {
      document.getElementById('ssid').textContent = d.ssid;
      document.getElementById('ip').textContent = d.ip;
      document.getElementById('rssi').textContent = d.rssi + ' dBm (' + d.qual + '%)';
      document.getElementById('uptime').textContent = d.uptime;
      let relay = document.getElementById('relay');
      relay.textContent = d.relay;
      relay.className = d.relayOk ? 'ok' : 'bad';
      let ping = document.getElementById('ping');
      ping.textContent = d.ping;
      ping.className = d.pingOk ? 'ok' : 'bad';
      document.getElementById('pingcount').textContent = d.pingCount + ' из ' + d.pingMax;
      document.getElementById('target').textContent = d.target;
      document.getElementById('reboots').textContent = d.reboots;
      document.getElementById('nm').textContent = d.nm;
    })
    .catch(() => {}); // если плата занята (Relay/ConnectWIFI), просто ждем следующего обновления
}
setInterval(update, 5000);
update(); // первое обновление сразу при загрузке
</script>
</body>
</html>
)rawliteral";

// ================== Вспомогательное для страницы статуса ==================
String getUptime() {
  unsigned long sec = millis() / 1000;
  unsigned long d = sec / 86400;
  unsigned long h = (sec % 86400) / 3600;
  unsigned long m = (sec % 3600) / 60;
  unsigned long s = sec % 60;
  if (d > 0) return String(d) + " д " + String(h) + " ч " + String(m) + " мин";
  if (h > 0) return String(h) + " ч " + String(m) + " мин";
  if (m > 0) return String(m) + " мин " + String(s) + " с";
  return String(s) + " с";
}

// возвращает true, если значение корректно, и записывает его
bool applyPingTarget(String target) {
  target.trim();
  if (target.length() == 0 || target.length() > 63) return false;
  PING_TARGET = target;
  savePingTarget(target);
  return true;
}

// ================== Обработчики веб-сервера ==================
void handleRoot() {
  if (apMode) {
    String html = PAGE_HTML;
    html.replace("%NETWORKS%", getNetworksList());
    html.replace("%SAVEDSSID%", readSsid());
    html.replace("%SAVEDPASS%", readPass());
    html.replace("%DELAY%", String(readStartDelay()));
    html.replace("%PING%", PING_TARGET);
    server.send(200, "text/html; charset=utf-8", html);
  } else {
    int rssi = WiFi.RSSI();
    int quality = constrain(2 * (rssi + 100), 0, 100);
    String html = STATUS_HTML;
    html.replace("%SSID%", WiFi.SSID());
    html.replace("%IP%", WiFi.localIP().toString());
    html.replace("%RSSI%", String(rssi));
    html.replace("%QUAL%", String(quality) + "%");
    html.replace("%UPTIME%", getUptime());
    bool relayOn = digitalRead(PIN_RELAY) == HIGH;
    html.replace("%RELAYCLS%", relayOn ? "ok" : "bad");
    html.replace("%RELAY%", relayOn ? "Включено (розетка под напряжением)" : "Выключено");
    html.replace("%PINGCLS%", COUNT_PING == 0 ? "ok" : "bad");
    html.replace("%LASTPING%", LAST_PING);
    html.replace("%PINGCOUNT%", String(COUNT_PING));
    html.replace("%PINGMAX%", String(COUNT_PING_MAX));
    html.replace("%REBOOTS%", String(COUNT_RELOAD));
    server.send(200, "text/html; charset=utf-8", html);
  }
}

void handleSave() {
  if (!apMode) {
    // сохранение WiFi возможно только в режиме настройки
    server.send(403, "text/html; charset=utf-8", "Доступно только в режиме настройки");
    return;
  }
  String ssid = server.arg("ssid");
  String pass = server.arg("pass");
  if (ssid.length() > 0) {
    long delaySec = server.arg("delay").toInt();
    if (delaySec < 0) delaySec = 0;
    if (delaySec > 3600) delaySec = 3600;
    saveStartDelay(delaySec);

    applyPingTarget(server.arg("ping"));

    saveCredentials(ssid, pass);
    server.send(200, "text/html; charset=utf-8", SAVE_PAGE);
    delay(1500);
    ESP.restart();
  } else {
    server.send(400, "text/html; charset=utf-8", "Ошибка: имя сети не задано");
  }
}

void handleNotFound() {
  if (apMode) {
    // все запросы ведем на страницу настроек (captive portal)
    server.sendHeader("Location", "http://192.168.4.1/", true);
    server.send(302, "text/plain; charset=utf-8", "");
  } else {
    server.send(404, "text/html; charset=utf-8", "Страница не найдена");
  }
}

void handleStatus() {
  int rssi = WiFi.RSSI();
  int quality = constrain(2 * (rssi + 100), 0, 100);

  String json = "{";
  json += "\"ssid\":\"" + WiFi.SSID() + "\",";
  json += "\"ip\":\"" + WiFi.localIP().toString() + "\",";
  json += "\"rssi\":" + String(rssi) + ",";
  json += "\"qual\":" + String(quality) + ",";
  json += "\"uptime\":\"" + getUptime() + "\",";
  json += "\"relay\":\"" + String(digitalRead(PIN_RELAY) == HIGH ? "Включено (розетка под напряжением)" : "Выключено") + "\",";
  json += "\"relayOk\":" + String(digitalRead(PIN_RELAY) == HIGH ? "true" : "false") + ",";
  json += "\"ping\":\"" + LAST_PING + "\",";
  json += "\"pingOk\":" + String(COUNT_PING == 0 ? "true" : "false") + ",";
  json += "\"pingCount\":" + String(COUNT_PING) + ",";
  json += "\"target\":\"" + PING_TARGET + "\",";
  json += "\"pingMax\":" + String(COUNT_PING_MAX) + ",";
  json += "\"nm\":\"" + LAST_NM + "\",";
  json += "\"reboots\":" + String(COUNT_RELOAD);
  json += "}";

  server.send(200, "application/json", json);
}

void handleSettings() {
  String html = SETTINGS_HTML;
  html.replace("%DELAY%", String(readStartDelay()));
  html.replace("%PING%", PING_TARGET);
  server.send(200, "text/html; charset=utf-8", html);
}

void handleSaveSettings() {
  long delaySec = server.arg("delay").toInt();
  if (delaySec < 0) delaySec = 0;
  if (delaySec > 3600) delaySec = 3600;
  saveStartDelay(delaySec);
  START_DELAY = delaySec;
  startDelayMs = delaySec * 1000UL;

  String pingMsg;
  if (!applyPingTarget(server.arg("ping"))) {
    pingMsg = "<p style='color:#c0392b'>Адрес пинга не сохранён: пустой или слишком длинный</p>";
  }
  
  server.send(200, "text/html; charset=utf-8",
    "<html><body style='font-family:Arial;text-align:center;padding-top:60px'>"
    "<h2>Сохранено</h2><p><a href='/'>Назад к статусу</a></p></body></html>");
}

void setupServer() {
  server.on("/", HTTP_GET, handleRoot);
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/save", HTTP_POST, handleSave);
  server.on("/settings", HTTP_GET, handleSettings);
  server.on("/savesettings", HTTP_POST, handleSaveSettings);
  server.onNotFound(handleNotFound);
  server.begin();
}

// ================== Режим точки доступа ==================
void startApMode() {
  apMode = true;
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_NAME, AP_PASS);
  dns.start(53, "*", WiFi.softAPIP());

  Serial.println();
  Serial.println("=== РЕЖИМ НАСТРОЙКИ ===");
  Serial.print("Точка доступа: "); Serial.println(AP_NAME);
  Serial.print("Пароль:        "); Serial.println(AP_PASS);
  Serial.print("Адрес:         http://");
  Serial.println(WiFi.softAPIP());
}

// ================== Подключение к WiFi ==================
// Возвращает true, если подключились за COUNT_WIFI_MAX секунд
bool ConnectWIFI()
{
  String ssid = readSsid();
  String pass = readPass();

  Serial.println("Подключаюсь к WiFi");
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), pass.c_str());

  while (WiFi.status() != WL_CONNECTED)
  {
    if (pollButton() == 2) return false; // вошли в режим настройки, прерываем подключение
    
    if (COUNT_WIFI <= COUNT_WIFI_MAX)
    {
      COUNT_WIFI++;
    }
    else
    {
      COUNT_WIFI = 0;
      Serial.println();
      Relay(); //перезагружаемся так как нет подключения к WiFi
      Serial.println("Подключаюсь к WiFi");
      WiFi.begin(ssid.c_str(), pass.c_str()); // пробуем снова
    }
    digitalWrite(PIN_LED, !digitalRead(PIN_LED)); //моргаем зеленым светодиодом
    delay(1000);
    Serial.print(".");
  }
  
  COUNT_WIFI = 0;
  Serial.println();
  Serial.print("WiFi подключен, ip: ");
  Serial.println(WiFi.localIP());
  digitalWrite(PIN_LED, LOW);
  COUNT_PING = 0;
  return true;
}

// ================== Народный мониторинг ==================
void narodmonSend() {
  WiFiClient nm;
  if (!nm.connect(NM_HOST, NM_PORT)) {
    LAST_NM = "ошибка подключения";
    Serial.println("Народмон: нет связи с сервером");
    return;
  }

  // шапка устройства: MAC и имя (без имени можно, но с ним удобнее)
  String buf = "#" + WiFi.macAddress() + "#RelayWatch#\n";

  // каналы данных
  buf += "#RELAY#" + String(digitalRead(PIN_RELAY) == HIGH ? "1" : "0") + "#\n";
  buf += "#PINGOK#" + String(COUNT_PING == 0 ? "1" : "0") + "#\n";
  buf += "#RSSI#" + String(WiFi.RSSI()) + "#\n";
  buf += "#UPTIME#" + String(millis() / 1000) + "#\n";
  buf += "#RELOADS#" + String(COUNT_RELOAD) + "#\n";

  buf += "##\n"; // конец передачи — после этого сервер шлет команды управления
  nm.print(buf);

  // читаем ответ до #END# или 3 секунды
  String resp = "";
  unsigned long t = millis();
  while (millis() - t < 3000) {
    while (nm.available()) resp += (char)nm.read();
    if (resp.indexOf("#END#") >= 0) break;
    delay(10);
  }
  nm.stop();

  Serial.println(resp);

  LAST_NM = "OK";
  Serial.println("Народмон: данные отправлены");
  Serial.print("Народмон, ответ сервера: ");
  Serial.println(resp);

  // сервер может прислать команду в разных форматах:
  // "#CMD#RELAY#ON#...#END#", "#CMD#RELAY=0#", или просто "RELAY=0"
  int relayPos = resp.indexOf("RELAY");
  if (relayPos < 0) return; // команд нет — выходим

  // разделитель значения: '=' или '#'
  int sepEq   = resp.indexOf('=', relayPos);
  int sepHash = resp.indexOf('#', relayPos + 5);
  int sep;
  if (sepEq >= 0 && (sepHash < 0 || sepEq < sepHash)) sep = sepEq;
  else sep = sepHash;

  if (sep < 0) return; // значение не найдено

  // значение — до ближайшего '#', перевода строки или конца ответа
  int valEnd = resp.indexOf('#', sep + 1);
  int nl     = resp.indexOf('\n', sep + 1);
  if (nl >= 0 && (valEnd < 0 || nl < valEnd)) valEnd = nl;
  if (valEnd < 0) valEnd = resp.length();

  String val = resp.substring(sep + 1, valEnd);
  val.trim();
  val.toUpperCase();

  if (val == "ON" || val == "1") {
    digitalWrite(PIN_RELAY, HIGH);
    manualRelay = false;
    COUNT_PING = 0;
    previousMillis = 0;
    LAST_PING = "есть";
    Serial.println("Народмон: команда ВКЛ — реле включено");
  } else if (val == "OFF" || val == "0") {
    digitalWrite(PIN_RELAY, LOW);
    manualRelay = true;
    LAST_PING = "выключено с народмона";
    Serial.println("Народмон: команда ВЫКЛ — реле выключено");
  } else {
    Serial.print("Народмон: неизвестное значение RELAY=");
    Serial.println(val);
  }

  // по протоколу народмона рекомендуется вернуть новое состояние
  // в этот же открытый сокет
  String state = "#RELAY#" + String(digitalRead(PIN_RELAY) == HIGH ? "1" : "0") + "\n##";
  nm.print(state);

}

// ================== Реле (как было, + счетчик перезагрузок) ==================
void Relay()
{
  if (digitalRead(PIN_RELAY) == HIGH)
  {
    digitalWrite(PIN_RELAY, LOW);
    Serial.println("Реле ВЫключено");
    COUNT_RELOAD++;
    LAST_PING = "нет (роутер перезагружен)";
  }

  // вместо delay(T_RELAY*1000)
  unsigned long t0 = millis();
  while (millis() - t0 < (unsigned long)T_RELAY * 1000UL) {
    if (pollButton() == 2) return; // ушли в настройку, реле остаётся как есть
    delay(10);
  }
  
  if (!manualRelay) // реле, выключенное с народмона, автоматически не включаем
  {
    digitalWrite(PIN_RELAY, HIGH);
    Serial.println("Реле Включено, ждем загрузки роутера");
    
    // вместо delay(T_ROUTER*1000)
    t0 = millis();
    while (millis() - t0 < (unsigned long)T_ROUTER * 1000UL) {
      if (pollButton() == 2) return;
      delay(10);
    }
  }
  else
  {
    Serial.println("Реле отключено с Народного мониторинга — автоматически не включаем");
  }

  COUNT_PING = 0;
  COUNT_WIFI = 0;
  previousMillis = 0;
}

// ================== Setup / Loop ==================
void setup() {
  ArduinoOTA.setHostname("RelayWatch");   // как плата будет видна в сети
  ArduinoOTA.setPassword("12345678"); // пароль, настоятельно рекомендую раскомментировать
  ArduinoOTA.begin();
  Serial.println("OTA готова");
  
  pinMode(PIN_LED, OUTPUT);
  pinMode(PIN_RELAY, OUTPUT);
  pinMode(PIN_BUTTON, INPUT_PULLUP);

  digitalWrite(PIN_RELAY, LOW);  // розетка погашена до конца задержки
  digitalWrite(PIN_LED, LOW);

  Serial.begin(115200);
  delay(10);
  Serial.print("SETUP");

  EEPROM.begin(EEPROM_SIZE);

  // загружаем задержку из EEPROM
  startDelayMs = readStartDelay() * 1000UL;

  PING_TARGET = readPingTarget();

  // зажата кнопка при включении или сеть не настроена — режим настройки
  if (digitalRead(PIN_BUTTON) == LOW || readSsid().length() == 0) {
    startApMode();
  }

  setupServer();

  startDelayActive = true;
  startDelayStart = millis();
  Serial.print("Ожидание перед стартом: ");
  Serial.print(startDelayMs / 1000);
  Serial.println(" сек...");
}

// 0 — не нажата, 1 — короткое нажатие, 2 — удержание 3 сек (режим настройки уже включён)
int pollButton() {
  if (digitalRead(PIN_BUTTON) != LOW) return 0;
  unsigned long holdStart = millis();
  while (digitalRead(PIN_BUTTON) == LOW && millis() - holdStart < 3000) {
    delay(10);
  }
  if (digitalRead(PIN_BUTTON) == LOW) {
    Serial.println("Удержание 3 сек — режим настройки");
    startApMode();
    return 2;
  }
  return 1;
}

void loop() {
  ArduinoOTA.handle();
  // ===== задержка старта =====
  if (startDelayActive) {
    static unsigned long ledBlinkMillis = 0;
    if (millis() - ledBlinkMillis >= 500) {
      ledBlinkMillis = millis();
      digitalWrite(PIN_LED, !digitalRead(PIN_LED));
    }

    if (pollButton() == 2) {  // удержание 3 сек во время задержки — в настройку
      startDelayActive = false;
      return;
    }
    
    if (millis() - startDelayStart >= startDelayMs) {
      startDelayActive = false;
      digitalWrite(PIN_LED, LOW);
      Serial.println("Задержка завершена, старт работы.");
      if (!apMode) {
        digitalWrite(PIN_RELAY, HIGH); // включаем розетку
        Serial.println("Реле Включено");
      }
    }
    server.handleClient();
    return;
  }

  // ===== режим настройки =====
  if (apMode) {
    dns.processNextRequest();
    server.handleClient();
    if (millis() - apBlinkMillis > 500) {
      apBlinkMillis = millis();
      digitalWrite(PIN_LED, !digitalRead(PIN_LED));
    }
    return;
  }

  server.handleClient();

  // кнопка: короткое нажатие — перезагрузка роутера, 3 сек — настройка
  int b = pollButton();
  if (b == 2) return; // ушли в настройку
  if (b == 1) {
    Serial.println("Кнопка нажата, перезагружаем роутер");
    Relay();
    return;
  }

  // подключение к WiFi
  if (WiFi.status() != WL_CONNECTED) {
    ConnectWIFI();
    return;
  }

  // пинг и логика перезагрузки роутера
  unsigned long currentMillis = millis();
  if (((currentMillis - previousMillis) >= interval * 1000) && (digitalRead(PIN_RELAY) == HIGH)) {
    previousMillis = currentMillis;
    Serial.print("Попытка пинга: ");
    Serial.println(PING_TARGET);
    if (Ping.ping(PING_TARGET.c_str())) {
      Serial.println("Пинг есть!!");
      COUNT_PING = 0;
      LAST_PING = "есть";
    } else {
      Serial.print("Пинг отсутствует :( ");
      COUNT_PING++;
      Serial.println(COUNT_PING);
      LAST_PING = "нет";
    }
  }
  if (COUNT_PING >= COUNT_PING_MAX) {
    Relay();
  }
  // народный мониторинг: отправка данных и прием команд управления
  if (millis() - nmPrevious >= NM_INTERVAL * 1000UL) {
    nmPrevious = millis();
    narodmonSend();
  }
}
