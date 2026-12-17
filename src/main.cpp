#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <WebServer.h>
#include <Preferences.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "mbedtls/sha256.h"

#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET -1
#define BOOT_PIN 0

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
Preferences prefs;
WebServer server(80);
WiFiUDP udp;
WiFiClient stratum;

String wifi_ssid = "";
String wifi_pass = "";
String wallet_addr = "";
String active_node_ip = "";
int active_node_port = 3333;
bool config_mode = false;

uint32_t tickets_sent = 0;
float current_khs = 0.0;
String status_line = "Start...";

String job_id = "";
uint8_t header_template[80];
uint32_t target_prefix = 0x00001000;
bool has_job = false;
String extranonce1 = "";
int extranonce2_size = 4;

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
    html += "<button type='submit'>Сохранить и запустить</button></form></body></html>";
    server.send(200, "text/html", html);
  });

  server.on("/save", HTTP_POST, []() {
    prefs.begin("lot", false);
    prefs.putString("ssid", server.arg("s"));
    prefs.putString("pass", server.arg("p"));
    prefs.putString("wall", server.arg("w"));
    prefs.end();
    server.send(200, "text/html; charset=utf-8", "<h3>Сохранено! Перезагрузка...</h3>");
    delay(1000);
    ESP.restart();
  });

  server.begin();
}

void dsha256(const uint8_t* data, size_t len, uint8_t out[32]) {
  uint8_t tmp[32];
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  mbedtls_sha256_update(&ctx, data, len);
  mbedtls_sha256_finish(&ctx, tmp);
  mbedtls_sha256_starts(&ctx, 0);
  mbedtls_sha256_update(&ctx, tmp, 32);
  mbedtls_sha256_finish(&ctx, out);
  mbedtls_sha256_free(&ctx);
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

String extractJsonString(const String& src, const String& key) {
  int idx = src.indexOf("\"" + key + "\"");
  if (idx < 0) return "";
  int q1 = src.indexOf("\"", idx + key.length() + 2);
  if (q1 < 0) return "";
  int q2 = src.indexOf("\"", q1 + 1);
  if (q2 < 0) return "";
  return src.substring(q1 + 1, q2);
}

bool discoverLOTNode() {
  udp.begin(8546);
  unsigned long t0 = millis();
  while (millis() - t0 < 4500) {
    int pktSize = udp.parsePacket();
    if (pktSize > 0) {
      char buf[128];
      int n = udp.read(buf, sizeof(buf) - 1);
      buf[n] = 0;
      String msg = String(buf);
      if (msg.startsWith("LOT_NODE:")) {
        active_node_ip = udp.remoteIP().toString();
        active_node_port = 3333;
        udp.stop();
        return true;
      }
    }
    delay(20);
  }
  udp.stop();
  return false;
}

bool connectStratum() {
  if (active_node_ip.length() == 0) return false;
  if (!stratum.connect(active_node_ip.c_str(), active_node_port)) return false;
  stratum.println("{\"id\":1,\"method\":\"mining.subscribe\",\"params\":[\"LOT_ESP32/1.0\"]}");
  stratum.println("{\"id\":2,\"method\":\"mining.authorize\",\"params\":[\"" + wallet_addr + "\",\"x\"]}");
  has_job = false;
  status_line = "OK";
  return true;
}


void parseNotify(const String& line) {
  int pIdx = line.indexOf("\"params\":[");
  if (pIdx < 0) return;
  String arr = line.substring(pIdx + 10);
  String parts[9];
  int count = 0, pos = 0;
  while (count < 8 && pos < (int)arr.length()) {
    int q1 = arr.indexOf("\"", pos);
    if (q1 < 0) break;
    int q2 = arr.indexOf("\"", q1 + 1);
    if (q2 < 0) break;
    parts[count++] = arr.substring(q1 + 1, q2);
    pos = q2 + 1;
  }
  if (count < 8) return;

  job_id = parts[0];
  String prevhash = parts[1];
  String cb1 = parts[2];
  String cb2 = parts[3];
  String ver = parts[5];
  String nbits = parts[6];
  String ntime = parts[7];

  String en2 = "00000001";
  String cb_hex = cb1 + extranonce1 + en2 + cb2;
  size_t cb_len = cb_hex.length() / 2;
  uint8_t* cb_bytes = (uint8_t*)malloc(cb_len);
  if (!cb_bytes) return;
  hexToBytes(cb_hex, cb_bytes, cb_len);
  uint8_t merkle[32];
  dsha256(cb_bytes, cb_len, merkle);
  free(cb_bytes);

  int bStart = line.indexOf("[", pIdx + 12);
  int bEnd = line.indexOf("]", bStart);
  if (bStart > 0 && bEnd > bStart) {
    String bStr = line.substring(bStart + 1, bEnd);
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
  prefs.end();

  if (wifi_ssid.length() == 0 || wallet_addr.length() == 0 || digitalRead(BOOT_PIN) == LOW) {
    startConfigPortal();
    return;
  }

  WiFi.mode(WIFI_STA);
  WiFi.begin(wifi_ssid.c_str(), wifi_pass.c_str());
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
    delay(250);
    if (digitalRead(BOOT_PIN) == LOW) {
      startConfigPortal();
      return;
    }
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
  if (digitalRead(BOOT_PIN) == LOW) {
    startConfigPortal();
    return;
  }

  if (!stratum.connected()) {
    has_job = false;
    current_khs = 0.0;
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
      int q1 = line.indexOf("\"", rIdx + 12);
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
  static uint32_t nonce = 0;

  for (uint32_t i = 0; i < batch; i++) {
    nonce++;
    memcpy(header_template + 76, &nonce, 4);
    dsha256(header_template, 80, hash);
    if (hash[31] == 0 && hash[30] == 0 && hash[29] < 16) {
      char nHex[9];
      sprintf(nHex, "%08x", __builtin_bswap32(nonce));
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
  if (dt > 0) current_khs = (float)batch / (float)dt;
  drawScreen();
}
