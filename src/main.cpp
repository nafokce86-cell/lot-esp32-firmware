#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <WebServer.h>
#include <Preferences.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Crypto.h>
#include <SHA256.h>

#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET -1
#define BOOT_PIN 0

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
Preferences prefs;
WebServer server(80);
WiFiUDP udp;
WiFiClient stratum;
SHA256 sha256;

String wifi_ssid = "";
String wifi_pass = "";
String wallet_addr = "";
String manual_node_ip = "";
String active_node_ip = "";
int active_node_port = 3333;
bool config_mode = false;

uint32_t tickets_sent = 0;
float current_khs = 0.0;
String status_line = "Start...";

String job_id = "";
uint8_t header_template[80];
bool has_job = false;
String extranonce1 = "00000000";

void drawScreen() {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println("LOT MINER  [P2P]");
  display.drawLine(0, 10, 128, 10, SSD1306_WHITE);

  if (config_mode) {
    display.setCursor(0, 16);
    display.println("WiFi: LOT-Miner_Setup");
    display.setCursor(0, 28);
    display.println("IP:   192.168.4.1");
    display.setCursor(0, 44);
    display.println("Vvedite WiFi i BTC");
    display.display();
    return;
  }

  display.setCursor(0, 15);
  display.print("Uzel: ");
  display.println(active_node_ip.length() > 0 ? active_node_ip : "Poisk...");

  display.setTextSize(2);
  display.setCursor(0, 28);
  display.print(current_khs, 1);
  display.setTextSize(1);
  display.println(" kH/s");

  display.setCursor(0, 50);
  display.print("Biletov: ");
  display.print(tickets_sent);
  display.print("  ");
  display.println(status_line);
  display.display();
}

void startConfigPortal() {
  config_mode = true;
  WiFi.mode(WIFI_AP);
  WiFi.softAP("LOT-Miner_Setup");
  drawScreen();

  server.on("/", HTTP_GET, []() {
    String html = "<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>";
    html += "<style>body{background:#0b0907;color:#fef3c7;font-family:sans-serif;padding:20px}";
    html += "input{width:100%;padding:12px;margin:8px 0;border-radius:8px;border:1px solid #f7931a;background:#1c1610;color:#fff;box-sizing:border-box}";
    html += "button{width:100%;padding:14px;background:#f7931a;color:#fff;border:none;border-radius:8px;font-weight:bold;font-size:16px}</style></head><body>";
    html += "<h2>LOT Miner ESP32</h2><form method='POST' action='/save'>";
    html += "Имя Wi-Fi (2.4 ГГц):<input name='s' value='" + wifi_ssid + "'>";
    html += "Пароль Wi-Fi:<input name='p' type='password' value='" + wifi_pass + "'>";
    html += "BTC-кошелёк:<input name='w' value='" + wallet_addr + "'>";
    html += "IP ПК (необязательно, напр. 192.168.1.3):<input name='ip' value='" + manual_node_ip + "'>";
    html += "<button type='submit'>Сохранить и запустить</button></form></body></html>";
    server.send(200, "text/html", html);
  });

  server.on("/save", HTTP_POST, []() {
    prefs.begin("lot", false);
    prefs.putString("ssid", server.arg("s"));
    prefs.putString("pass", server.arg("p"));
    prefs.putString("wall", server.arg("w"));
    prefs.putString("ip", server.arg("ip"));
    prefs.end();
    server.send(200, "text/html; charset=utf-8", "<h3>Сохранено! Перезагрузка...</h3>");
    delay(1000);
    ESP.restart();
  });

  server.begin();
}

void dsha256(const uint8_t* data, size_t len, uint8_t out[32]) {
  uint8_t tmp[32];
  sha256.reset();
  sha256.update(data, len);
  sha256.finalize(tmp, 32);
  sha256.reset();
  sha256.update(tmp, 32);
  sha256.finalize(out, 32);
}

void hexToBytes(const String& hex, uint8_t* out, size_t maxBytes) {
  size_t len = min(hex.length() / 2, maxBytes);
  for (size_t i = 0; i < len; i++) {
    out[i] = (uint8_t)strtol(hex.substring(i * 2, i * 2 + 2).c_str(), nullptr, 16);
  }
}

String bytesToHex(const uint8_t* data, size_t len) {
  String res = "";
  char buf[3];
  for (size_t i = 0; i < len; i++) {
    sprintf(buf, "%02x", data[i]);
    res += buf;
  }
  return res;
}

void swap32(uint8_t* buf, size_t len) {
  for (size_t i = 0; i < len; i += 4) {
    uint8_t t0 = buf[i], t1 = buf[i + 1];
    buf[i] = buf[i + 3];
    buf[i + 1] = buf[i + 2];
    buf[i + 2] = t1;
    buf[i + 3] = t0;
  }
}

bool discoverLOTNode() {
  if (manual_node_ip.length() > 0) {
    WiFiClient probe;
    if (probe.connect(manual_node_ip.c_str(), 3333, 1000)) {
      probe.stop();
      active_node_ip = manual_node_ip;
      active_node_port = 3333;
      return true;
    }
  }

  udp.begin(8546);
  unsigned long t0 = millis();
  while (millis() - t0 < 2500) {
    int pktSize = udp.parsePacket();
    if (pktSize > 0) {
      char buf[128];
      int n = udp.read(buf, sizeof(buf) - 1);
      buf[n] = 0;
      if (String(buf).startsWith("LOT_NODE:")) {
        active_node_ip = udp.remoteIP().toString();
        active_node_port = 3333;
        udp.stop();
        return true;
      }
    }
    delay(20);
  }
  udp.stop();

  IPAddress myIP = WiFi.localIP();
  for (int i = 2; i <= 254; i++) {
    if (i == myIP[3]) continue;
    IPAddress cand(myIP[0], myIP[1], myIP[2], i);
    WiFiClient probe;
    if (probe.connect(cand, 3333, 50)) {
      probe.stop();
      active_node_ip = cand.toString();
      active_node_port = 3333;
      return true;
    }
    yield();
  }
  return false;
}

bool connectStratum() {
  if (active_node_ip.length() == 0) return false;
  if (!stratum.connect(active_node_ip.c_str(), active_node_port, 1500)) return false;
  stratum.setTimeout(50);
  stratum.println("{\"id\":1,\"method\":\"mining.subscribe\",\"params\":[\"LOT_ESP32/1.0\"]}");
  stratum.println("{\"id\":2,\"method\":\"mining.authorize\",\"params\":[\"" + wallet_addr + "\",\"x\"]}");
  has_job = false;
  status_line = "OK";
  return true;
}

void parseNotify(const String& line) {
  int pIdx = line.indexOf("\"params\":");
  if (pIdx < 0) return;
  String arr = line.substring(pIdx + 9);

  int bStart = arr.indexOf("[", 2);
  int bEnd = arr.indexOf("]", bStart);
  if (bStart < 0 || bEnd < bStart) return;

  String before = arr.substring(0, bStart);
  String after = arr.substring(bEnd + 1);

  String pBefore[4];
  int c1 = 0, pos = 0;
  while (c1 < 4 && pos < (int)before.length()) {
    int q1 = before.indexOf("\"", pos);
    if (q1 < 0) break;
    int q2 = before.indexOf("\"", q1 + 1);
    if (q2 < 0) break;
    pBefore[c1++] = before.substring(q1 + 1, q2);
    pos = q2 + 1;
  }
  if (c1 < 4) return;

  String pAfter[3];
  int c2 = 0;
  pos = 0;
  while (c2 < 3 && pos < (int)after.length()) {
    int q1 = after.indexOf("\"", pos);
    if (q1 < 0) break;
    int q2 = after.indexOf("\"", q1 + 1);
    if (q2 < 0) break;
    pAfter[c2++] = after.substring(q1 + 1, q2);
    pos = q2 + 1;
  }
  if (c2 < 3) return;

  job_id = pBefore[0];
  String prevhash = pBefore[1];
  String cb1 = pBefore[2];
  String cb2 = pBefore[3];
  String ver = pAfter[0];
  String nbits = pAfter[1];
  String ntime = pAfter[2];

  String en2 = "00000001";
  String cb_hex = cb1 + extranonce1 + en2 + cb2;
  size_t cb_len = cb_hex.length() / 2;
  uint8_t* cb_bytes = (uint8_t*)malloc(cb_len);
  if (!cb_bytes) return;
  hexToBytes(cb_hex, cb_bytes, cb_len);
  uint8_t merkle[32];
  dsha256(cb_bytes, cb_len, merkle);
  free(cb_bytes);

  if (bEnd > bStart + 1) {
    String bStr = arr.substring(bStart + 1, bEnd);
    int bPos = 0;
    while (bPos < (int)bStr.length()) {
      int q1 = bStr.indexOf("\"", bPos);
      if (q1 < 0) break;
      int q2 = bStr.indexOf("\"", q1 + 1);
      if (q2 < 0) break;
      uint8_t branch[32], cat[64];
      hexToBytes(bStr.substring(q1 + 1, q2), branch, 32);
      memcpy(cat, merkle, 32);
      memcpy(cat + 32, branch, 32);
      dsha256(cat, 64, merkle);
      bPos = q2 + 1;
    }
  }

  uint8_t v_b[4], pv_b[32], nt_b[4], nb_b[4];
  hexToBytes(ver, v_b, 4); swap32(v_b, 4);
  hexToBytes(prevhash, pv_b, 32); swap32(pv_b, 32);
  hexToBytes(ntime, nt_b, 4); swap32(nt_b, 4);
  hexToBytes(nbits, nb_b, 4); swap32(nb_b, 4);

  memcpy(header_template, v_b, 4);
  memcpy(header_template + 4, pv_b, 32);
  memcpy(header_template + 36, merkle, 32);
  memcpy(header_template + 68, nt_b, 4);
  memcpy(header_template + 72, nb_b, 4);
  has_job = true;
}

void setup() {
  pinMode(BOOT_PIN, INPUT_PULLUP);
  Wire.begin(21, 22);
  display.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  drawScreen();

  prefs.begin("lot", true);
  wifi_ssid = prefs.getString("ssid", "");
  wifi_pass = prefs.getString("pass", "");
  wallet_addr = prefs.getString("wall", "");
  manual_node_ip = prefs.getString("ip", "");
  prefs.end();
  wifi_ssid.trim();
  wifi_pass.trim();
  wallet_addr.trim();
  manual_node_ip.trim();

  if (wifi_ssid.length() == 0 || wallet_addr.length() == 0 || digitalRead(BOOT_PIN) == LOW) {
    startConfigPortal();
    return;
  }

  WiFi.mode(WIFI_STA);
  WiFi.begin(wifi_ssid.c_str(), wifi_pass.c_str());
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
    delay(250);
  }
  if (WiFi.status() != WL_CONNECTED) {
    startConfigPortal();
    return;
  }
}

void loop() {
  if (config_mode) {
    server.handleClient();
    return;
  }

  if (!stratum.connected()) {
    has_job = false;
    current_khs = 0.0;
    active_node_ip = "";
    status_line = "Poisk...";
    drawScreen();
    if (discoverLOTNode()) {
      connectStratum();
    }
    drawScreen();
    return;
  }

  while (stratum.available()) {
    String line = stratum.readStringUntil('\n');
    line.trim();
    if (line.indexOf("\"id\":1") >= 0 && line.indexOf("\"result\"") >= 0) {
      int rIdx = line.indexOf("\"result\"");
      int q1 = line.indexOf("\"", rIdx + 8);
      int q2 = line.indexOf("\"", q1 + 1);
      int q3 = line.indexOf("\"", q2 + 1);
      int q4 = line.indexOf("\"", q3 + 1);
      if (q3 > 0 && q4 > q3) extranonce1 = line.substring(q3 + 1, q4);
    } else if (line.indexOf("\"mining.notify\"") >= 0) {
      parseNotify(line);
    }
  }

  if (!has_job) {
    delay(50);
    return;
  }

  uint8_t hash[32];
  uint32_t tStart = millis();
  uint32_t batch = 25000;
  uint32_t hashes_done = 0;
  static uint32_t nonce = 0;

  for (uint32_t i = 0; i < batch; i++) {
    if ((i & 2047) == 0) yield();
    nonce++;
    hashes_done++;
    memcpy(header_template + 76, &nonce, 4);
    dsha256(header_template, 80, hash);
    if (hash[31] == 0 && hash[30] == 0 && hash[29] < 16) {
      char nHex[9];
      sprintf(nHex, "%08lx", (unsigned long)__builtin_bswap32(nonce));
      String ntimeHex = bytesToHex(header_template + 68, 4);
      uint8_t nt_rev[4];
      hexToBytes(ntimeHex, nt_rev, 4);
      swap32(nt_rev, 4);
      String sub = "{\"id\":4,\"method\":\"mining.submit\",\"params\":[\"" + wallet_addr + "\",\"" + job_id + "\",\"00000001\",\"" + bytesToHex(nt_rev, 4) + "\",\"" + String(nHex) + "\"]}";
      stratum.println(sub);
      tickets_sent++;
      status_line = "+BILET!";
      break;
    }
  }

  uint32_t dt = millis() - tStart;
  if (dt > 0) current_khs = (float)hashes_done / (float)dt;
  drawScreen();
}
