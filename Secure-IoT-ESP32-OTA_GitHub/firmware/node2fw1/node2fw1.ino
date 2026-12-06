// ===== NODE 2 (esp32-node-02): relay + quạt =====


// Dùng secrets_node2.h (cần có FAN_PUBKEY).

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <PubSubClient.h>
#include <Update.h>
#include <Preferences.h>
#include <time.h>
#include "mbedtls/md.h"
#include "mbedtls/pk.h"
#include "mbedtls/ecp.h"
#include "mbedtls/base64.h"
#include "secrets_node2.h"

// ====== CẤU HÌNH ======
#define FW_VERSION  1        // fw1
#define STATUS_LEDS 1        // fw1: co den trang thai

#define STR_(x) #x
#define STR(x) STR_(x)
// Thẻ nhận dạng nhúng trong file .bin (server quét khi upload)
const char FW_TAG[] = "FWTAG|dev=esp32-node-02|ver=" STR(FW_VERSION) "|END";

const char* MQTT_HOST    = "192.0.2.10";
const uint16_t MQTT_PORT = 8885;
const char* DEVICE_ID    = "esp32-node-02";
const char* TOPIC_STATUS = "thesis/esp32-node-02/status";
const char* TOPIC_CMD    = "thesis/esp32-node-02/cmd";
const char* TOPIC_OTA    = "thesis/esp32-node-02/ota";
const char* TOPIC_CTRL   = "thesis/esp32-node-02/ctrl";
const char* TOPIC_STATE  = "thesis/esp32-node-02/state";

const int PIN_LED_GREEN = 25;
const int PIN_LED_RED   = 26;
const int PIN_RELAY     = 23;

const bool RELAY_ACTIVE_LOW = false;   // relay kích mức HIGH

const unsigned long RECONNECT_MS     = 3000;
const unsigned long STATE_MS         = 5000;
const unsigned long RED_HOLD_MS      = 3000;
const long          FAN_MAX_SKEW_S   = 60;
const unsigned long WIFI_TIMEOUT_MS  = 30000;   // quá hạn thì khởi động lại
const unsigned long NTP_TIMEOUT_MS   = 30000;
const unsigned long FAN_FAILSAFE_MS  = 45000;   // mất MQTT quá mức này thì tự tắt quạt
// =======================

WiFiClientSecure secureClient;
PubSubClient mqtt(secureClient);
Preferences prefs;

unsigned long lastReconnect = 0;
unsigned long lastState = 0;
unsigned long lastMqttOk = 0;     // lần cuối còn kết nối MQTT (cho fail-safe)

bool otaPending = false;
String otaCmd;
String otaReport;

bool fanOn = false;
bool statePending = false;

bool fanMsgPending = false;
String fanMsg;
unsigned long fanLastTs = 0;

bool otaBusy = false;
unsigned long redUntil = 0;

// ---------- Log bộ nhớ + thời gian ----------
void logMem(const char* tag) {
  Serial.printf("[MEM] %-18s t=%lu ms | free=%u | minFree=%u | maxBlock=%u\n",
                tag, millis(), ESP.getFreeHeap(), ESP.getMinFreeHeap(),
                ESP.getMaxAllocHeap());
}

// ====== LED ======
// Xanh sáng liên tục: MQTT mTLS kết nối
// Xanh nháy nhanh: đang OTA
// Đỏ sáng 3 giây: OTA lỗi hoặc lệnh quạt bị từ chối
// Đỏ nháy chậm: chưa kết nối MQTT
void ledUpdate() {
#if STATUS_LEDS
  unsigned long now = millis();
  if (otaBusy) {
    digitalWrite(PIN_LED_GREEN, (now / 150) % 2);
    digitalWrite(PIN_LED_RED, LOW);
  } else if (redUntil != 0 && (long)(redUntil - now) > 0) {
    digitalWrite(PIN_LED_GREEN, LOW);
    digitalWrite(PIN_LED_RED, HIGH);
  } else if (mqtt.connected()) {
    digitalWrite(PIN_LED_GREEN, HIGH);
    digitalWrite(PIN_LED_RED, LOW);
  } else {
    digitalWrite(PIN_LED_GREEN, LOW);
    digitalWrite(PIN_LED_RED, (now / 500) % 2);
  }
#endif
}

// ====== RELAY / QUẠT ======
void relaySet(bool on) {
  digitalWrite(PIN_RELAY, (on ^ RELAY_ACTIVE_LOW) ? HIGH : LOW);
}

void setFan(bool on) {
  fanOn = on;
  relaySet(on);
  Serial.printf("FAN: %s\n", on ? "ON" : "OFF");
}

// Fail-safe: mất MQTT quá FAN_FAILSAFE_MS thì tắt quạt (không ai điều khiển được nữa).
// Được gọi ở mọi vòng chờ (loop, chờ Wi-Fi, tải OTA) nên không bị treo.
void failsafeCheck() {
  if (mqtt.connected()) {
    lastMqttOk = millis();
    return;
  }
  if (fanOn && millis() - lastMqttOk > FAN_FAILSAFE_MS) {
    Serial.printf("FAILSAFE: mat MQTT > %lu ms, tu dong TAT quat\n", FAN_FAILSAFE_MS);
    setFan(false);
    statePending = true;   // báo trạng thái khi nối lại
  }
}

// ====== WIFI ======
void connectWiFi() {
  Serial.printf("WiFi: ket noi %s", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(100);
    ledUpdate();
    failsafeCheck();
    static uint8_t dots = 0;
    if (++dots % 5 == 0) Serial.print(".");
    if (millis() - start > WIFI_TIMEOUT_MS) {
      Serial.println("\nWiFi: qua han, khoi dong lai (relay tat khi khoi dong)");
      delay(200);
      ESP.restart();
    }
  }
  Serial.printf("\nWiFi OK, IP: %s\n", WiFi.localIP().toString().c_str());
}

// ====== NTP ======
void syncTime() {
  configTime(7 * 3600, 0, "pool.ntp.org", "time.google.com");
  Serial.print("NTP: dong bo gio");
  unsigned long start = millis();
  time_t now = time(nullptr);
  while (now < 1700000000) {
    delay(100);
    ledUpdate();
    static uint8_t dots = 0;
    if (++dots % 5 == 0) Serial.print(".");
    if (millis() - start > NTP_TIMEOUT_MS) {
      Serial.println("\nNTP: qua han, khoi dong lai");
      delay(200);
      ESP.restart();
    }
    now = time(nullptr);
  }
  Serial.println(" OK");
}

// ====== JSON ======
String jsonGet(const String& s, const char* key) {
  String k = String("\"") + key + "\"";
  int i = s.indexOf(k);
  if (i < 0) return "";
  i = s.indexOf(':', i + k.length());
  if (i < 0) return "";
  i++;
  while (i < (int)s.length() && s[i] == ' ') i++;
  if (i >= (int)s.length()) return "";
  if (s[i] == '"') {
    int j = s.indexOf('"', i + 1);
    if (j < 0) return "";
    return s.substring(i + 1, j);
  }
  int j = i;
  while (j < (int)s.length() && s[j] != ',' && s[j] != '}') j++;
  String v = s.substring(i, j);
  v.trim();
  return v;
}

// ====== GỬI TRẠNG THÁI QUẠT ======
void publishState() {
  char p[128];
  snprintf(p, sizeof(p), "{\"device\":\"%s\",\"fan\":%d,\"ts\":%lu,\"fw\":%d}",
           DEVICE_ID, fanOn ? 1 : 0, (unsigned long)time(nullptr), FW_VERSION);
  mqtt.publish(TOPIC_STATE, p, true);
  lastState = millis();
  statePending = false;
}

// ====== PHÂN LOẠI LỖI CHỮ KÝ ======
const char* describeVerifyError(int rc) {
  if (rc == 0) return "hop le";
  if (rc == MBEDTLS_ERR_ECP_VERIFY_FAILED) return "chu ky SAI (verify failed)";
  if (rc == MBEDTLS_ERR_PK_SIG_LEN_MISMATCH) return "chu ky thua byte sau DER";
  if (((-rc) & 0xFF80) == 0x4F80) return "chu ky SAI DINH DANG (khong parse duoc DER)";
  return "loi khac";
}

// ====== LỆNH QUẠT CÓ CHỮ KÝ ======
void rejectFan(const String& reason) {
  Serial.println("CTRL: TU CHOI lenh quat: " + reason);
#if STATUS_LEDS
  redUntil = millis() + RED_HOLD_MS;
#endif
}

bool verifyFanSignature(const String& text, const uint8_t* sig, size_t sigLen) {
  uint8_t hash[32];
  if (mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
                 (const unsigned char*)text.c_str(), text.length(), hash) != 0)
    return false;

  mbedtls_pk_context pk;
  mbedtls_pk_init(&pk);
  int rc = mbedtls_pk_parse_public_key(
      &pk, (const unsigned char*)FAN_PUBKEY, strlen(FAN_PUBKEY) + 1);
  if (rc != 0) {
    Serial.printf("CTRL: loi doc FAN_PUBKEY, rc=-0x%04X\n", -rc);
    mbedtls_pk_free(&pk);
    return false;
  }
  rc = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, hash, 32, sig, sigLen);
  mbedtls_pk_free(&pk);
  if (rc != 0)
    Serial.printf("CTRL: verify that bai, rc=-0x%04X (%s)\n", -rc, describeVerifyError(rc));
  return rc == 0;
}

// Lệnh: {"fan":0|1,"ts":<epoch>,"sig":"<base64 ECDSA>"}
// Chữ ký phủ: ctrl|dev=<DEVICE_ID>|fan=<0/1>|ts=<epoch>
// Thứ tự kiểm tra: định dạng -> chữ ký -> độ lệch giờ -> ts phải lớn hơn ts lần trước
void handleFanCommand(const String& msg) {
  if (msg.indexOf('{') < 0) {
    rejectFan("lenh khong co chu ky");
    return;
  }
  String fanS = jsonGet(msg, "fan");
  String tsS  = jsonGet(msg, "ts");
  String sigB64 = jsonGet(msg, "sig");
  if ((fanS != "0" && fanS != "1") || tsS.length() == 0 || sigB64.length() == 0) {
    rejectFan("thieu truong fan/ts/sig");
    return;
  }
  unsigned long ts = strtoul(tsS.c_str(), nullptr, 10);

  uint8_t sig[160];
  size_t sigLen = 0;
  if (mbedtls_base64_decode(sig, sizeof(sig), &sigLen,
        (const unsigned char*)sigB64.c_str(), sigB64.length()) != 0) {
    rejectFan("chu ky base64 sai");
    return;
  }

  String text = String("ctrl|dev=") + DEVICE_ID + "|fan=" + fanS + "|ts=" + String(ts);
  if (!verifyFanSignature(text, sig, sigLen)) {
    rejectFan("chu ky khong hop le");
    return;
  }

  long diff = (long)time(nullptr) - (long)ts;
  if (diff > FAN_MAX_SKEW_S || diff < -FAN_MAX_SKEW_S) {
    Serial.printf("CTRL: ts=%lu, gio node=%lu, lech=%lds (cho phep +-%lds)\n",
                  ts, (unsigned long)time(nullptr), diff, FAN_MAX_SKEW_S);
    rejectFan(String("ts lech gio qua muc cho phep (") + diff + "s)");
    return;
  }
  if (ts <= fanLastTs) {
    Serial.printf("CTRL: ts=%lu <= fanLastTs=%lu (lech gio=%lds, trong cua so)\n",
                  ts, fanLastTs, diff);
    rejectFan("ts cu hoac trung, nghi phat lai");
    return;
  }

  // Lưu ts vào NVS và đọc lại để xác nhận; không lưu được thì từ chối lệnh (fail-closed),
  // vì nếu không chống phát lại sẽ mất tác dụng sau khi khởi động lại.
  bool tsSaved = false;
  if (prefs.begin("fan", false)) {
    prefs.putULong("lastts", ts);
    unsigned long back = prefs.getULong("lastts", 0);
    prefs.end();
    tsSaved = (back == ts);
    Serial.printf("CTRL: ghi NVS lastts=%lu, doc lai=%lu -> %s\n", ts, back, tsSaved ? "OK" : "LOI");
  }
  if (!tsSaved) {
    rejectFan("khong luu duoc lastts vao NVS");
    return;
  }
  fanLastTs = ts;

  Serial.printf("CTRL: lenh quat hop le (ts=%lu, fanLastTs moi=%lu)\n", ts, fanLastTs);
  setFan(fanS == "1");
  statePending = true;
}

// ====== XÁC THỰC CHỮ KÝ OTA ======
bool verifySignature(const uint8_t* hash, const uint8_t* sig, size_t sigLen) {
  mbedtls_pk_context pk;
  mbedtls_pk_init(&pk);
  int rc = mbedtls_pk_parse_public_key(
      &pk, (const unsigned char*)OTA_PUBKEY, strlen(OTA_PUBKEY) + 1);
  if (rc != 0) {
    Serial.printf("OTA: loi doc public key, rc=-0x%04X\n", -rc);
    mbedtls_pk_free(&pk);
    return false;
  }
  rc = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, hash, 32, sig, sigLen);
  mbedtls_pk_free(&pk);
  if (rc != 0)
    Serial.printf("OTA: verify that bai, rc=-0x%04X (%s), sigLen=%u\n",
                  -rc, describeVerifyError(rc), (unsigned)sigLen);
  return rc == 0;
}

// ====== OTA ======
String runOta(const String& cmd) {
  unsigned long t0 = millis();
  // ver = 0 là hợp lệ (dùng kiểm thử hạ cấp), nên phân biệt "thiếu trường" với "bằng 0"
  String verS = jsonGet(cmd, "ver");
  long ver = verS.toInt();
  bool verOk = verS.length() > 0 && verS.length() <= 9;
  for (size_t i = 0; i < verS.length(); i++)
    if (!isDigit(verS[i])) verOk = false;
  String url = jsonGet(cmd, "url");
  String sigB64 = jsonGet(cmd, "sig");
  if (!verOk || url.length() == 0 || sigB64.length() == 0)
    return "FAIL: lenh thieu truong";

  // Chống hạ cấp
  prefs.begin("ota", true);
  long minVer = prefs.getLong("maxver", 0);
  prefs.end();
  if (minVer < FW_VERSION) minVer = FW_VERSION;
  if (ver <= minVer) {
    return String("FAIL: tu choi ha cap/trung version (cmd=") + ver +
           ", hien tai=" + minVer + ")";
  }

  uint8_t sig[160];
  size_t sigLen = 0;
  if (mbedtls_base64_decode(sig, sizeof(sig), &sigLen,
        (const unsigned char*)sigB64.c_str(), sigB64.length()) != 0)
    return "FAIL: chu ky base64 sai";

  // Ngắt MQTT để giải phóng RAM
  mqtt.disconnect();
  secureClient.stop();
  logMem("OTA truoc HTTPS");

  WiFiClientSecure otaClient;
  otaClient.setCACert(CA_CERT);
  otaClient.setCertificate(CLIENT_CERT);
  otaClient.setPrivateKey(CLIENT_KEY);

  HTTPClient http;
  http.setTimeout(15000);
  if (!http.begin(otaClient, url)) return "FAIL: khong mo duoc URL";
  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    http.end();
    return String("FAIL: HTTP ") + code;
  }
  logMem("OTA sau bat tay TLS");
  int total = http.getSize();
  if (total <= 0) {
    http.end();
    return "FAIL: khong biet kich thuoc firmware";
  }
  if (!Update.begin(total)) {
    http.end();
    return String("FAIL: Update.begin, ") + Update.errorString();
  }

  mbedtls_md_context_t md;
  mbedtls_md_init(&md);
  mbedtls_md_setup(&md, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 0);
  mbedtls_md_starts(&md);

  WiFiClient* stream = http.getStreamPtr();
  uint8_t buf[1024];
  int written = 0;
  unsigned long lastData = millis();
  int lastPct = -1;

  while (written < total) {
    ledUpdate();
    failsafeCheck();
    size_t avail = stream->available();
    if (avail == 0) {
      if (!stream->connected() || millis() - lastData > 15000) break;
      delay(5);
      continue;
    }
    int n = stream->readBytes(buf, min(avail, sizeof(buf)));
    if (n <= 0) continue;
    lastData = millis();
    mbedtls_md_update(&md, buf, n);
    if (Update.write(buf, n) != (size_t)n) {
      mbedtls_md_free(&md);
      Update.abort();
      http.end();
      return String("FAIL: ghi flash, ") + Update.errorString();
    }
    written += n;
    int pct = written * 100 / total;
    if (pct / 10 != lastPct / 10) {
      Serial.printf("OTA: %d%%\n", pct);
      lastPct = pct;
    }
  }
  http.end();
  logMem("OTA tai xong");
  Serial.printf("[OTA] thoi gian tai: %lu ms\n", millis() - t0);

  // SHA256(firmware || "|dev=...|ver=...")
  String vtag = String("|dev=") + DEVICE_ID + "|ver=" + ver;
  mbedtls_md_update(&md, (const unsigned char*)vtag.c_str(), vtag.length());

  uint8_t hash[32];
  mbedtls_md_finish(&md, hash);
  mbedtls_md_free(&md);

  if (written != total) {
    Update.abort();
    return String("FAIL: tai thieu (") + written + "/" + total + ")";
  }
  if (!verifySignature(hash, sig, sigLen)) {
    Update.abort();
    return "FAIL: chu ky khong hop le, da huy";
  }
  if (!Update.end(true) || !Update.isFinished()) {
    return String("FAIL: Update.end, ") + Update.errorString();
  }

  // Ghi maxver SAU khi Update.end() thành công (OTA thất bại không làm tăng ngưỡng).
  // Ghi thử tối đa 3 lần và đọc lại để xác nhận. Nếu vẫn lỗi, ngưỡng vẫn được giữ
  // nhờ max(maxver, FW_VERSION) ở bản mới sau khi khởi động lại.
  bool saved = false;
  for (int attempt = 1; attempt <= 3 && !saved; attempt++) {
    if (prefs.begin("ota", false)) {
      prefs.putLong("maxver", ver);
      saved = (prefs.getLong("maxver", -1) == ver);
      prefs.end();
    }
    Serial.printf("[OTA] ghi maxver=%ld lan %d: %s\n", ver, attempt, saved ? "OK" : "LOI");
  }
  Serial.printf("[OTA] tong thoi gian: %lu ms\n", millis() - t0);
  return String("OK: cap nhat len v") + ver + ", khoi dong lai" +
         (saved ? "" : " (canh bao: chua luu duoc maxver, van chan ha cap nho FW_VERSION)");
}

// ====== MQTT CALLBACK ======
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String msg;
  msg.reserve(length + 1);
  for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];

  if (strcmp(topic, TOPIC_CMD) == 0) {
    otaCmd = msg;
    otaPending = true;   // xử lý trong loop()
    Serial.printf("CMD: nhan lenh OTA (t=%lu ms)\n", millis());
  } else if (strcmp(topic, TOPIC_CTRL) == 0) {
    fanMsg = msg;
    fanMsgPending = true;   // kiểm tra chữ ký trong loop()
  }
}

// ====== MQTT CONNECT ======
void tryConnectMQTT() {
  if (millis() - lastReconnect < RECONNECT_MS) return;
  lastReconnect = millis();
  Serial.printf("MQTT: ket noi %s:%u ... ", MQTT_HOST, MQTT_PORT);

#if STATUS_LEDS
  digitalWrite(PIN_LED_GREEN, LOW);
  digitalWrite(PIN_LED_RED, HIGH);
#endif

  bool ok = mqtt.connect(DEVICE_ID, nullptr, nullptr,
                         TOPIC_STATUS, 1, true, "offline");
  if (ok) {
    Serial.println("OK (mTLS)");
    logMem("MQTT da noi");
    lastMqttOk = millis();
    mqtt.publish(TOPIC_STATUS, "online", true);
    mqtt.subscribe(TOPIC_CMD, 1);
    mqtt.subscribe(TOPIC_CTRL, 1);

    char v[48];
    snprintf(v, sizeof(v), "{\"device\":\"%s\",\"fw\":%d}", DEVICE_ID, FW_VERSION);
    mqtt.publish(TOPIC_OTA, v, true);

    if (otaReport.length()) {
      mqtt.publish(TOPIC_OTA, otaReport.c_str());
      otaReport = "";
    }
    publishState();
  } else {
    char err[100];
    int code = secureClient.lastError(err, sizeof(err));
    Serial.printf("that bai, rc=%d, tls=%d (%s)\n", mqtt.state(), code, err);
  }
}

// ====== SETUP ======
void setup() {
  Serial.begin(115200);
  delay(300);

  // Relay tắt ngay từ lúc khởi động
  pinMode(PIN_RELAY, OUTPUT);
  relaySet(false);

  pinMode(PIN_LED_GREEN, OUTPUT);
  pinMode(PIN_LED_RED, OUTPUT);
  digitalWrite(PIN_LED_GREEN, LOW);
  digitalWrite(PIN_LED_RED, LOW);

#if STATUS_LEDS
  digitalWrite(PIN_LED_GREEN, HIGH);
  digitalWrite(PIN_LED_RED, HIGH);
  delay(1000);
  digitalWrite(PIN_LED_GREEN, LOW);
  digitalWrite(PIN_LED_RED, LOW);
#endif

  prefs.begin("fan", false);
  fanLastTs = prefs.getULong("lastts", 0);
  prefs.end();

  Serial.printf("Node 2 - Firmware v%d (den trang thai: %s)\n",
                FW_VERSION, STATUS_LEDS ? "co" : "khong");
  Serial.println(FW_TAG);   // giữ chuỗi FW_TAG trong file .bin
  lastMqttOk = millis();

  connectWiFi();
  syncTime();

  secureClient.setCACert(CA_CERT);
  secureClient.setCertificate(CLIENT_CERT);
  secureClient.setPrivateKey(CLIENT_KEY);

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setKeepAlive(30);
  mqtt.setBufferSize(1024);
  mqtt.setCallback(mqttCallback);
  logMem("khoi dong xong");
}

// ====== LOOP ======
void loop() {
  if (WiFi.status() != WL_CONNECTED) connectWiFi();

  if (!mqtt.connected()) tryConnectMQTT();
  else mqtt.loop();

  failsafeCheck();

  if (fanMsgPending) {
    fanMsgPending = false;
    handleFanCommand(fanMsg);
  }

  if (otaPending) {
    otaPending = false;
    otaBusy = true;
    String result = runOta(otaCmd);
    otaBusy = false;
    Serial.println("OTA: " + result);
    if (result.startsWith("OK")) {
      logMem("truoc restart");
      delay(500);
      ESP.restart();
    }
    redUntil = millis() + RED_HOLD_MS;

    if (mqtt.connected() && mqtt.publish(TOPIC_OTA, result.c_str())) {
      otaReport = "";
    } else {
      otaReport = result;
      lastReconnect = 0;
    }
  }

  ledUpdate();

  if (mqtt.connected() && (statePending || millis() - lastState >= STATE_MS))
    publishState();
}
