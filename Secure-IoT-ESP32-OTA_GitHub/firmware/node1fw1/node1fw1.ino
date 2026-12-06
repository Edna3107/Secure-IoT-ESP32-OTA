// ===== NODE 1 (esp32-node-01): cảm biến DHT22 =====


// Dùng secrets.h của node 1.

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <PubSubClient.h>
#include <Update.h>
#include <Preferences.h>
#include <DHT.h>
#include <time.h>
#include "mbedtls/md.h"
#include "mbedtls/pk.h"
#include "mbedtls/ecp.h"
#include "mbedtls/base64.h"
#include "secrets.h"

// ====== CẤU HÌNH ======
#define FW_VERSION  1        // fw1
#define STATUS_LEDS 1        // fw1: co den trang thai

#define STR_(x) #x
#define STR(x) STR_(x)
// Thẻ nhận dạng nhúng trong file .bin: server quét thẻ này khi upload để
// đảm bảo version khai báo khớp với firmware thật.
const char FW_TAG[] = "FWTAG|dev=esp32-node-01|ver=" STR(FW_VERSION) "|END";

const char* MQTT_HOST    = "192.0.2.10";
const uint16_t MQTT_PORT = 8885;
const char* DEVICE_ID    = "esp32-node-01";
const char* TOPIC_DATA   = "thesis/esp32-node-01/data";
const char* TOPIC_STATUS = "thesis/esp32-node-01/status";
const char* TOPIC_CMD    = "thesis/esp32-node-01/cmd";
const char* TOPIC_OTA    = "thesis/esp32-node-01/ota";

#define DHT_PIN  4
#define DHT_TYPE DHT22
#define LED_GREEN 26
#define LED_RED   27
const unsigned long PUBLISH_MS      = 5000;
const unsigned long RECONNECT_MS    = 3000;
const unsigned long RED_HOLD_MS     = 3000;    // đèn đỏ sáng sau khi OTA thất bại
const unsigned long WIFI_TIMEOUT_MS = 30000;   // quá hạn thì khởi động lại
const unsigned long NTP_TIMEOUT_MS  = 30000;
// =======================

WiFiClientSecure secureClient;
PubSubClient mqtt(secureClient);
DHT dht(DHT_PIN, DHT_TYPE);
Preferences prefs;

unsigned long lastPublish = 0;
unsigned long lastReconnect = 0;
bool otaPending = false;
String otaCmd;
String otaReport;   // kết quả OTA thất bại chưa gửi được (gửi khi MQTT nối lại)

bool otaBusy = false;
unsigned long redUntil = 0;

// ---------- Log bộ nhớ + thời gian ----------
void logMem(const char* tag) {
  Serial.printf("[MEM] %-18s t=%lu ms | free=%u | minFree=%u | maxBlock=%u\n",
                tag, millis(), ESP.getFreeHeap(), ESP.getMinFreeHeap(),
                ESP.getMaxAllocHeap());
}

// ---------- LED ----------
//  Xanh sáng đứng      : đã nối MQTT (mTLS)
//  Xanh nháy nhanh     : đang OTA
//  Đỏ sáng đứng 3 giây : OTA bị từ chối / thất bại
//  Đỏ nháy chậm        : chưa nối WiFi / MQTT
void updateLeds() {
#if STATUS_LEDS
  unsigned long now = millis();
  if (otaBusy) {
    digitalWrite(LED_GREEN, (now / 150) % 2);
    digitalWrite(LED_RED, LOW);
  } else if (redUntil != 0 && (long)(redUntil - now) > 0) {
    digitalWrite(LED_GREEN, LOW);
    digitalWrite(LED_RED, HIGH);
  } else if (mqtt.connected()) {
    digitalWrite(LED_GREEN, HIGH);
    digitalWrite(LED_RED, LOW);
  } else {
    digitalWrite(LED_GREEN, LOW);
    digitalWrite(LED_RED, (now / 500) % 2);
  }
#endif
}

// ---------- tiện ích ----------
void connectWiFi() {
  Serial.printf("WiFi: ket noi %s", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(100);
    updateLeds();
    static uint8_t dots = 0;
    if (++dots % 5 == 0) Serial.print(".");
    if (millis() - start > WIFI_TIMEOUT_MS) {
      Serial.println("\nWiFi: qua han, khoi dong lai");
      delay(200);
      ESP.restart();
    }
  }
  Serial.printf("\nWiFi OK, IP: %s\n", WiFi.localIP().toString().c_str());
}

void syncTime() {
  configTime(7 * 3600, 0, "pool.ntp.org", "time.google.com");
  Serial.print("NTP: dong bo gio");
  unsigned long start = millis();
  time_t now = time(nullptr);
  while (now < 1700000000) {
    delay(100);
    updateLeds();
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

// Lấy giá trị của key trong JSON phẳng (chuỗi hoặc số)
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

// ---------- OTA ----------
// Phân loại mã lỗi mbedTLS để log rõ nguyên nhân
const char* describeVerifyError(int rc) {
  if (rc == 0) return "hop le";
  if (rc == MBEDTLS_ERR_ECP_VERIFY_FAILED) return "chu ky SAI (verify failed)";
  if (rc == MBEDTLS_ERR_PK_SIG_LEN_MISMATCH) return "chu ky thua byte sau DER";
  if (((-rc) & 0xFF80) == 0x4F80) return "chu ky SAI DINH DANG (khong parse duoc DER)";
  return "loi khac";
}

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

// Trả về chuỗi kết quả; bắt đầu bằng "OK" nếu thành công (sau đó reboot)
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

  // Chống hạ cấp: chỉ nhận version lớn hơn mức cao nhất đã từng chạy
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

  // Giải phóng RAM của kết nối MQTT trước khi mở kết nối TLS thứ hai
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
    updateLeds();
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

  // Chữ ký phủ cả firmware, id thiết bị và version:
  //   SHA256(firmware || "|dev=<DEVICE_ID>|ver=<N>")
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

// ---------- MQTT ----------
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  if (strcmp(topic, TOPIC_CMD) != 0) return;
  otaCmd = "";
  otaCmd.reserve(length + 1);
  for (unsigned int i = 0; i < length; i++) otaCmd += (char)payload[i];
  otaPending = true;   // xử lý trong loop(), không tải firmware trong callback
  Serial.printf("CMD: nhan lenh OTA (t=%lu ms)\n", millis());
}

void tryConnectMQTT() {
  if (millis() - lastReconnect < RECONNECT_MS) return;
  lastReconnect = millis();
  Serial.printf("MQTT: ket noi %s:%u ... ", MQTT_HOST, MQTT_PORT);

#if STATUS_LEDS
  // mqtt.connect() là hàm chặn: bật đèn đỏ sáng đứng trước để biết đang cố nối
  digitalWrite(LED_GREEN, LOW);
  digitalWrite(LED_RED, HIGH);
#endif

  bool ok = mqtt.connect(DEVICE_ID, nullptr, nullptr,
                         TOPIC_STATUS, 1, true, "offline");
  if (ok) {
    Serial.println("OK (mTLS)");
    logMem("MQTT da noi");
    mqtt.publish(TOPIC_STATUS, "online", true);
    mqtt.subscribe(TOPIC_CMD, 1);
    char v[48];
    snprintf(v, sizeof(v), "{\"device\":\"%s\",\"fw\":%d}", DEVICE_ID, FW_VERSION);
    mqtt.publish(TOPIC_OTA, v, true);
    if (otaReport.length()) {
      mqtt.publish(TOPIC_OTA, otaReport.c_str());
      otaReport = "";
    }
  } else {
    char err[100];
    int code = secureClient.lastError(err, sizeof(err));
    Serial.printf("that bai, rc=%d, tls=%d (%s)\n", mqtt.state(), code, err);
  }
}

// ---------- Arduino ----------
void setup() {
  Serial.begin(115200);
  delay(500);

  pinMode(LED_GREEN, OUTPUT);
  pinMode(LED_RED, OUTPUT);
  digitalWrite(LED_GREEN, LOW);
  digitalWrite(LED_RED, LOW);
#if STATUS_LEDS
  // Tự kiểm tra dây đèn: cả hai sáng 1 giây rồi tắt
  digitalWrite(LED_GREEN, HIGH);
  digitalWrite(LED_RED, HIGH);
  delay(1000);
  digitalWrite(LED_GREEN, LOW);
  digitalWrite(LED_RED, LOW);
#endif

  Serial.printf("Firmware v%d (den trang thai: %s)\n", FW_VERSION, STATUS_LEDS ? "co" : "khong");
  Serial.println(FW_TAG);   // dùng FW_TAG để trình biên dịch không loại bỏ chuỗi
  dht.begin();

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

void loop() {
  if (WiFi.status() != WL_CONNECTED) connectWiFi();

  if (!mqtt.connected()) tryConnectMQTT();
  else mqtt.loop();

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

    // Từ chối sớm thì MQTT vẫn nối: gửi báo cáo ngay.
    // Thất bại sau khi đã ngắt MQTT thì để tryConnectMQTT() gửi lúc nối lại.
    if (mqtt.connected() && mqtt.publish(TOPIC_OTA, result.c_str())) {
      otaReport = "";
    } else {
      otaReport = result;
      lastReconnect = 0;
    }
  }

  updateLeds();

  if (mqtt.connected() && millis() - lastPublish >= PUBLISH_MS) {
    lastPublish = millis();

    float t = dht.readTemperature();
    float h = dht.readHumidity();
    if (isnan(t) || isnan(h)) {
      Serial.println("DHT22: doc loi, kiem tra day noi");
      return;
    }

    char payload[128];
    snprintf(payload, sizeof(payload),
             "{\"device\":\"%s\",\"temp\":%.1f,\"hum\":%.1f,\"ts\":%lu,\"fw\":%d}",
             DEVICE_ID, t, h, (unsigned long)time(nullptr), FW_VERSION);

    bool ok = mqtt.publish(TOPIC_DATA, payload);
    Serial.printf("Publish %s -> %s\n", payload, ok ? "OK" : "FAIL");
  }
}
