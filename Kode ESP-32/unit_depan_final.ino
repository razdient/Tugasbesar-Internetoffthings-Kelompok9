// UNIT DEPAN (final v6) - ESP32 + LCD 16x2 (I2C) + rotary encoder + jembatan Wi-Fi/MQTT ke dashboard Laravel
//
// Alur:  unit belakang --(ESP-NOW)--> unit depan --(Wi-Fi/MQTT)--> broker --> Laravel --> dashboard
//        dashboard --(MQTT: perintah)--> unit depan --(ESP-NOW)--> unit belakang
//
// Wiring: LCD: GND, VCC=5V, SDA=GPIO21, SCL=GPIO22
//         Encoder KY-040: GND, "+"=3V3, CLK=GPIO32, DT=GPIO33, SW=GPIO25
// Library: PubSubClient (Nick O'Leary)
// Encoder: PANTAU: tekan=MENU, tahan 1 dtk=kalibrasi | MENU: putar=pilih, tekan=jalankan | BATAS: putar=ubah, tekan=kirim
// JANGAN unggah SSID/password asli ke GitHub publik.
// v4: panduan orientasi/kalibrasi otomatis di LCD (progres + sudut), rotary anti salah-tekan
//     (interupsi + dekoder kuadratur, penekanan setelah memutar diabaikan), mute/unmute jelas.
// v5: lampu latar LCD mati otomatis (hemat baterai), menu Sinyal (RSSI ESP-NOW untuk menguji jarak),
//     status 'Mulai Membungkuk' + timer ke dashboard, perintah web: orientation, mute, unmute.
// v6: PID: menu 'PID' (nyala/mati), perintah 'kp x', 'ki x', 'kd x', 'pid on|off' dari USB diteruskan ke unit belakang,
//     intensitas peringatan u (%) ikut dikirim ke dashboard.
// Saran perangkat keras bila rotary masih sering salah tekan: kapasitor 100 nF antara SW-GND, 10 nF antara CLK-GND dan DT-GND.

#include <WiFi.h>
#include <esp_now.h>
#include <Wire.h>
#include <PubSubClient.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <ctype.h>

// ===== PENGATURAN: isi sesuai jaringan dan dashboard Anda =====
const char *WIFI_SSID = "bebas";
const char *WIFI_PASS = "bebas123";
const char *MQTT_HOST = "broker.hivemq.com";
const int   MQTT_PORT = 1883;
const char *DEVICE_ID = "belt-01";      // HARUS sama dengan device_id di database Laravel (broker publik: pakai nama unik!)
const uint32_t PUBLISH_MS = 1000;       // kirim data ke dashboard tiap 1 detik
const uint32_t BL_TIMEOUT_MS = 30000;   // lampu latar LCD mati setelah 30 detik tanpa aktivitas (0 = selalu menyala)

const int PIN_SDA = 21, PIN_SCL = 22;
const int PIN_CLK = 32, PIN_DT = 33, PIN_SW = 25;
uint8_t BACK_MAC[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};   // FF.. = siaran; sebaiknya isi MAC unit belakang
const uint8_t MAGIC = 0xA5;
#define DEG "\xDF"
const float LURUS_DEG = 5.0f;           // sama dengan unit belakang

struct __attribute__((packed)) DataPkt { uint8_t magic, type; float pitch, roll, tilt, brg, yaw, hold, p0, r0; uint8_t flags, th, hs; uint16_t batt_mV; uint8_t pu, pm; int8_t pp, pi, pd; };  // sama dengan unit belakang
struct __attribute__((packed)) CmdPkt  { uint8_t magic, type; char cmd; float val; };

// ===== LCD 16x2 lewat I2C (PCF8574), tanpa library =====
uint8_t lcdAddr = 0;
char shadow[2][17] = {"", ""};
void i2cByte(uint8_t b) { Wire.beginTransmission(lcdAddr); Wire.write(b); Wire.endTransmission(); }
uint8_t blBit = 0x08; bool blOn = true; uint32_t lastActivity = 0;       // bit lampu latar PCF8574 (P3)
void lcdNib(uint8_t n, uint8_t rs) { uint8_t b = (n & 0xF0) | blBit | rs; i2cByte(b | 0x04); delayMicroseconds(2); i2cByte(b); delayMicroseconds(60); }
void lcdSend(uint8_t v, uint8_t rs) { lcdNib(v, rs); lcdNib((uint8_t)(v << 4), rs); }
void lcdBacklight(bool on) { blBit = on ? 0x08 : 0x00; if (lcdAddr) i2cByte(blBit); }
void lcdCmd(uint8_t c) { lcdSend(c, 0); if (c <= 3) delay(2); }
void lcdHwInit() {
  delay(50); lcdNib(0x30, 0); delay(5); lcdNib(0x30, 0); delayMicroseconds(150); lcdNib(0x30, 0); lcdNib(0x20, 0);
  lcdCmd(0x28); lcdCmd(0x0C); lcdCmd(0x06); lcdCmd(0x01); delay(2);
  shadow[0][0] = shadow[1][0] = 0;                 // paksa semua baris ditulis ulang
}
bool lcdInit() {
  static bool warned = false;
  Wire.begin(PIN_SDA, PIN_SCL); Wire.setClock(100000);
  lcdAddr = 0;
  for (uint8_t a = 0x08; a < 0x78; a++) {          // pindai seluruh bus I2C, tampilkan semua perangkat
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) {
      if (!warned) Serial.printf("# I2C: perangkat ditemukan di 0x%02X\n", a);
      if (!lcdAddr && ((a >= 0x20 && a <= 0x27) || (a >= 0x38 && a <= 0x3F))) lcdAddr = a;   // PCF8574 / PCF8574A
    }
  }
  if (!lcdAddr) {
    if (!warned) Serial.println("# LCD TIDAK ditemukan di I2C. Cek SDA=GPIO21, SCL=GPIO22, VCC=5V, GND. Akan dicoba lagi tiap 2 detik.");
    warned = true; return false;
  }
  Serial.printf("# LCD I2C ditemukan di alamat 0x%02X\n", lcdAddr);
  warned = false;
  lcdHwInit();
  return true;
}
uint32_t lcdChk = 0;
// LCD dicari ulang bila belum ketemu, dan di-init ulang berkala agar pulih dari gangguan daya (mis. saat Wi-Fi menyala)
void lcdService(uint32_t now) {
  if (now - lcdChk < (lcdAddr ? 20000UL : 2000UL)) return;
  lcdChk = now;
  if (lcdAddr) lcdHwInit(); else lcdInit();
}
void lcdLine(int row, const char *s) {
  char b[17]; snprintf(b, sizeof(b), "%-16s", s);
  if (!lcdAddr || !strcmp(b, shadow[row])) return;
  strcpy(shadow[row], b);
  lcdCmd(0x80 | (row ? 0x40 : 0));
  for (int i = 0; i < 16; i++) lcdSend((uint8_t)b[i], 1);
}

// ===== Data, antrean perintah, menu =====
DataPkt last; volatile bool gotNew = false; bool haveData = false;
volatile int lastRssi = -127;           // kekuatan sinyal ESP-NOW terakhir (dBm)
uint8_t prevPm = 255; uint8_t prevFlags = 0; uint32_t lastRx = 0, lastWarn = 0, lastAck = 0;
enum Mode { PANTAU, MENU, BATAS };
Mode mode = PANTAU; int menuIdx = 0; int thEdit = 20;
const int NMENU = 8;
char msg[17] = "", msg2[17] = ""; uint32_t msgUntil = 0;
bool swState = HIGH, swLast = HIGH, longDone = false, swIgnore = false, swWake = false; uint32_t swT = 0, pressT = 0;
// ===== Rotary: dibaca lewat interupsi + tabel kuadratur (tahan putaran cepat) =====
const int ENC_STEPS_PER_DETENT = 4;      // KY-040 umumnya 4 transisi per klik; bila 1 klik terasa 2 langkah, ubah ke 2
const uint32_t ROT_LOCK_MS = 350;        // tekan tombol dalam waktu ini setelah memutar dianggap salah-tekan dan diabaikan
volatile uint8_t encState = 0; volatile int encAcc = 0, encSteps = 0; volatile uint32_t lastRotMs = 0;
portMUX_TYPE encMux = portMUX_INITIALIZER_UNLOCKED;
const int8_t ENC_TAB[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};   // indeks = (keadaan lama << 2) | keadaan baru
void IRAM_ATTR encISR() {
  uint8_t cur = (uint8_t)((digitalRead(PIN_CLK) << 1) | digitalRead(PIN_DT));
  int8_t d = ENC_TAB[(encState << 2) | cur];
  encState = cur;
  if (!d) return;                          // transisi tidak sah (pantulan kontak): abaikan
  lastRotMs = millis();
  encAcc += d;
  if (encAcc >= ENC_STEPS_PER_DETENT) { encSteps++; encAcc = 0; }
  else if (encAcc <= -ENC_STEPS_PER_DETENT) { encSteps--; encAcc = 0; }
}

void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (len != (int)sizeof(DataPkt)) return;
  DataPkt d; memcpy(&d, data, sizeof(d));
  if (d.magic == MAGIC && d.type == 1) {
    last = d; gotNew = true; lastRx = millis();
    if (info && info->rx_ctrl) lastRssi = info->rx_ctrl->rssi;
  }
}
void sendCmd(char c, float v) {
  CmdPkt p; p.magic = MAGIC; p.type = 2; p.cmd = c; p.val = v;
  esp_now_send(BACK_MAC, (uint8_t *)&p, sizeof(p));
}
// Perintah diantre dan dikirim berjarak 150 ms agar unit belakang tidak kehilangan perintah beruntun
struct QC { char c; float v; };
QC cq[8]; int cqH = 0, cqT = 0; uint32_t lastCmdAt = 0;
void qCmd(char c, float v) { int n = (cqT + 1) % 8; if (n == cqH) return; cq[cqT].c = c; cq[cqT].v = v; cqT = n; }
void serviceCmd(uint32_t now) {
  if (cqH == cqT || now - lastCmdAt < 150) return;
  lastCmdAt = now; sendCmd(cq[cqH].c, cq[cqH].v); cqH = (cqH + 1) % 8;
}
void showMsg2(const char *a, const char *b, uint32_t ms) { snprintf(msg, sizeof(msg), "%s", a); snprintf(msg2, sizeof(msg2), "%s", b); msgUntil = millis() + ms; lastActivity = millis(); }
void showMsg(const char *m) { showMsg2(m, "", 2000); }
// bilah progres n kotak (kotak penuh = 0xFF pada ROM LCD HD44780)
void bar(char *dst, int n, float pct) {
  int fl = (int)roundf(pct * n / 100.0f); if (fl < 0) fl = 0; if (fl > n) fl = n;
  for (int i = 0; i < n; i++) dst[i] = (i < fl) ? (char)0xFF : '-';
  dst[n] = 0;
}

const char *arahTeks(float brg) {
  static const char *n[8] = {"depan", "serong kanan-depan", "kanan", "serong kanan-belakang",
                             "belakang", "serong kiri-belakang", "kiri", "serong kiri-depan"};
  return n[((int)roundf(brg / 45.0f)) % 8];
}
const char *arahPendek(float brg) {
  static const char *n[8] = {"Depan", "Depan-Kanan", "Kanan", "Belakang-Kanan", "Belakang", "Belakang-Kiri", "Kiri", "Depan-Kiri"};
  return n[((int)roundf(brg / 45.0f)) % 8];
}
const char *arahEvent(float brg) {        // maksimal 14 huruf, muat di kolom database (20)
  static const char *n[8] = {"depan", "depan-kanan", "kanan", "belakang-kanan", "belakang", "belakang-kiri", "kiri", "depan-kiri"};
  return n[((int)roundf(brg / 45.0f)) % 8];
}

// ===== Wi-Fi dan MQTT =====
WiFiClient wifiClient; PubSubClient mqtt(wifiClient);
char tData[56], tEvent[56], tCmd[56], clientId[40];
uint32_t lastPub = 0, lastMqttTry = 0; bool pendingEvent = false; char evBuf[160];
bool epActive = false; float epMax = 0, epBrg = 0, epHold = 0;

bool jnum(const char *j, const char *key, float *out) {
  char k[24]; snprintf(k, sizeof(k), "\"%s\"", key);
  const char *p = strstr(j, k); if (!p) return false;
  p = strchr(p + strlen(k), ':'); if (!p) return false;
  *out = (float)atof(p + 1); return true;
}
bool jstr(const char *j, const char *key, char *out, size_t n) {
  char k[24]; snprintf(k, sizeof(k), "\"%s\"", key);
  const char *p = strstr(j, k); if (!p) return false;
  p = strchr(p + strlen(k), ':'); if (!p) return false;
  p = strchr(p, '"'); if (!p) return false; p++;
  const char *e = strchr(p, '"'); if (!e) return false;
  size_t L = (size_t)(e - p); if (L >= n) L = n - 1;
  memcpy(out, p, L); out[L] = 0; return true;
}

// Perintah dari dashboard (Laravel menerbitkan JSON ke posture/{id}/command)
void onMqtt(char *topic, uint8_t *payload, unsigned int len) {
  char j[200]; if (len >= sizeof(j)) len = sizeof(j) - 1; memcpy(j, payload, len); j[len] = 0;
  char cmd[24] = "";
  if (!jstr(j, "command", cmd, sizeof(cmd))) return;
  Serial.printf("# Perintah dari dashboard: %s\n", j);
  if (!strcmp(cmd, "calibrate")) { qCmd('C', 0); showMsg("Kalibrasi (web)"); }
  else if (!strcmp(cmd, "set_threshold")) {
    float a, d;
    if (jnum(j, "angle", &a))    { if (a < 10) a = 10; if (a > 40) a = 40; qCmd('S', a); }
    if (jnum(j, "duration", &d)) { if (d < 3) d = 3; if (d > 120) d = 120; qCmd('H', d); }
    showMsg("Batas (web)");
  }
  else if (!strcmp(cmd, "test_buzzer")) { qCmd('B', 0); showMsg("Tes buzzer (web)"); }
  else if (!strcmp(cmd, "orientation")) { qCmd('O', 0); lastActivity = millis(); }       // petunjuk langkah tampil di LCD
  else if (!strcmp(cmd, "mute")) { qCmd('M', 1); }                                       // notifikasi tampil saat status mute berubah
  else if (!strcmp(cmd, "unmute")) { qCmd('M', 2); }
}

void wifiConnect() {
  lcdLine(0, "Menghubungkan"); lcdLine(1, "Wi-Fi...");
  WiFi.mode(WIFI_STA); WiFi.setAutoReconnect(true); WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 12000) delay(250);
  if (WiFi.status() == WL_CONNECTED) Serial.printf("# Wi-Fi terhubung, channel %d, IP %s\n", (int)WiFi.channel(), WiFi.localIP().toString().c_str());
  else Serial.println("# Wi-Fi GAGAL: alat tetap jalan tanpa dashboard (cek SSID/password)");
}

void publishData(const DataPkt &d) {
  if (!mqtt.connected()) return;
  // Status: saat kalibrasi/orientasi (hold = progres %), lalu Membungkuk (alarm), Mulai Membungkuk (timer jalan), Normal
  const char *status = (d.flags & 8) ? "Orientasi 1/2" : (d.flags & 16) ? "Orientasi 2/2" : (d.flags & 4) ? "Kalibrasi"
                     : (d.flags & 1) ? "Membungkuk" : (d.hold > 0.1f) ? "Mulai Membungkuk" : "Normal";
  char b[220];
  snprintf(b, sizeof(b), "{\"sudut\":%.1f,\"pitch\":%.1f,\"roll\":%.1f,\"arah\":\"%s\",\"status\":\"%s\",\"hold\":%.1f,\"u\":%d,\"pid\":%d}",
           d.tilt, d.pitch, d.roll, d.tilt < LURUS_DEG ? "lurus" : arahEvent(d.brg), status, d.hold, (int)d.pu, (int)d.pm);
  mqtt.publish(tData, b);
}
void trackEvent(const DataPkt &d) {
  bool nowAlarm = d.flags & 1, wasAlarm = prevFlags & 1;
  if (nowAlarm && !wasAlarm) { epActive = true; epMax = d.tilt; epBrg = d.brg; epHold = d.hold; }
  if (epActive && nowAlarm) { if (d.tilt > epMax) { epMax = d.tilt; epBrg = d.brg; } if (d.hold > epHold) epHold = d.hold; }
  if (epActive && !nowAlarm) {                  // alarm selesai: kirim satu kejadian ke dashboard
    epActive = false;
    snprintf(evBuf, sizeof(evBuf), "{\"device_id\":\"%s\",\"angle\":%.1f,\"direction\":\"%s\",\"duration\":%d}",
             DEVICE_ID, epMax, arahEvent(epBrg), (int)roundf(epHold));
    pendingEvent = true;
  }
}
void mqttService(uint32_t now) {
  if (WiFi.status() != WL_CONNECTED) return;
  if (!mqtt.connected()) {
    if (now - lastMqttTry < 5000) return;
    lastMqttTry = now;
    if (mqtt.connect(clientId)) { mqtt.subscribe(tCmd); Serial.printf("# MQTT tersambung, perintah dari %s\n", tCmd); }
    else { Serial.printf("# MQTT gagal (kode %d), coba lagi 5 detik\n", mqtt.state()); return; }
  }
  mqtt.loop();
  if (pendingEvent && mqtt.publish(tEvent, evBuf)) { pendingEvent = false; Serial.printf("# Kejadian dikirim ke dashboard: %s\n", evBuf); }
}

// ===== Tampilan LCD dan menu =====
void render(uint32_t now) {
  char a[40], b[40];
  if (now < msgUntil) { lcdLine(0, msg); lcdLine(1, msg2); return; }
  if (prevFlags & 4) {                                   // kalibrasi titik 0: progres tahan diam
    lcdLine(0, "Kalibrasi: DIAM"); bar(b, 11, last.hold); snprintf(a, sizeof(a), "Tegak %s", b); lcdLine(1, a); return;
  }
  if (prevFlags & 8) {                                   // orientasi langkah 1: duduk tegak, diam 2 detik
    lcdLine(0, "1/2 Duduk TEGAK");
    if (last.hold <= 0) lcdLine(1, "Diam 2 detik...");
    else { bar(b, 11, last.hold); snprintf(a, sizeof(a), "Diam %s", b); lcdLine(1, a); }
    return;
  }
  if (prevFlags & 16) {                                  // orientasi langkah 2: condong ke depan ~25 derajat, diam 2 detik
    lcdLine(0, "Condong ke DEPAN");
    if (last.hold <= 0) snprintf(a, sizeof(a), "%2d/25" DEG " (condong)", (int)roundf(last.tilt));
    else { bar(b, 9, last.hold); snprintf(a, sizeof(a), "%2d/25" DEG " %s", (int)roundf(last.tilt), b); }
    lcdLine(1, a); return;
  }
  if (prevFlags & 32) {                                  // hasil sukses (3 detik)
    lcdLine(0, (prevFlags & 128) ? "Orientasi OK!" : "Kalibrasi OK!"); lcdLine(1, "Titik 0 disimpan"); return;
  }
  if (prevFlags & 64) {                                  // hasil gagal / dibatalkan (3 detik)
    lcdLine(0, (prevFlags & 128) ? "Orientasi batal" : "Kalibrasi batal"); lcdLine(1, "Ulangi dari menu"); return;
  }
  if (mode == MENU) {
    char it[NMENU][20]; snprintf(it[0], 20, "Kalibrasi"); snprintf(it[1], 20, "Orientasi"); snprintf(it[2], 20, "Batas: %d" DEG, haveData ? last.th : thEdit);
    snprintf(it[3], 20, "%s", (haveData && (last.flags & 2)) ? "Unmute buzzer" : "Mute buzzer"); snprintf(it[4], 20, "Tes buzzer"); snprintf(it[5], 20, "Sinyal"); snprintf(it[6], 20, "%s", (haveData && last.pm) ? "Matikan PID" : "Nyalakan PID"); snprintf(it[7], 20, "Kembali");
    snprintf(a, sizeof(a), "> %s", it[menuIdx]); snprintf(b, sizeof(b), "  %s", it[(menuIdx + 1) % NMENU]);
    lcdLine(0, a); lcdLine(1, b); return;
  }
  if (mode == BATAS) { lcdLine(0, "Batas miring:"); snprintf(b, sizeof(b), "%d" DEG " (tekan=OK)", thEdit); lcdLine(1, b); return; }
  if (!haveData) { lcdLine(0, "Menunggu data..."); lcdLine(1, "unit belakang"); return; }
  if (last.tilt < LURUS_DEG) { lcdLine(0, "Posisi: LURUS"); snprintf(b, sizeof(b), "(0 derajat)%s", (last.flags & 2) ? "   M" : ""); lcdLine(1, b); return; }
  snprintf(a, sizeof(a), "Miring:%d" DEG "%s", (int)roundf(last.tilt), (last.flags & 1) ? " ALARM" : "");
  snprintf(b, sizeof(b), "%-14s%s", arahPendek(last.brg), (last.flags & 2) ? " M" : "");
  lcdLine(0, a); lcdLine(1, b);
}
void onRotate(int dir) {
  if (!blOn) return;                         // lampu latar mati: putaran pertama hanya membangunkan layar
  if (mode == MENU) menuIdx = (menuIdx + dir + NMENU) % NMENU;
  else if (mode == BATAS) { thEdit += dir; if (thEdit < 10) thEdit = 10; if (thEdit > 40) thEdit = 40; }
}
void onShortPress() {
  if (prevFlags & 28) { qCmd('Q', 0); Serial.println("# Perintah batal dikirim"); return; }   // tekan saat kalibrasi/orientasi = batal
  if (mode == PANTAU) { mode = MENU; menuIdx = 0; }
  else if (mode == MENU) {
    switch (menuIdx) {
      case 0: qCmd('C', 0); showMsg("Kalibrasi kirim"); Serial.println("# Perintah kalibrasi dikirim ke unit belakang"); mode = PANTAU; break;
      case 1: qCmd('O', 0); Serial.println("# Perintah orientasi dikirim ke unit belakang"); mode = PANTAU; break;
      case 2: thEdit = haveData ? last.th : 20; mode = BATAS; break;
      case 3: {                                           // perintah eksplisit: mute bila sedang aktif, unmute bila sedang mute
        bool muted = haveData && (last.flags & 2);
        qCmd('M', muted ? 2 : 1); Serial.println(muted ? "# Perintah unmute dikirim" : "# Perintah mute dikirim"); mode = PANTAU; break;
      }
      case 4: qCmd('B', 0); showMsg("Tes buzzer"); mode = PANTAU; break;
      case 5: {                                           // info sinyal ESP-NOW: untuk menguji jarak unit belakang - unit depan
        char s0[20]; snprintf(s0, sizeof(s0), "Sinyal: %d dBm", (int)lastRssi);
        const char *q = lastRssi > -65 ? "Bagus" : lastRssi > -78 ? "Cukup" : lastRssi > -88 ? "Lemah: dekatkan" : "Hampir putus!";
        if (!haveData) q = "Belum ada data";
        showMsg2(s0, q, 3500); mode = PANTAU; break;
      }
      case 6: {                                           // PID nyala/mati (mati = on-off 2 tingkat seperti versi lama)
        bool on = haveData && last.pm;
        qCmd('G', on ? 2 : 1); Serial.println(on ? "# Perintah PID mati dikirim" : "# Perintah PID nyala dikirim"); mode = PANTAU; break;
      }
      default: mode = PANTAU;
    }
  } else {
    qCmd('S', thEdit); char m[17]; snprintf(m, sizeof(m), "Batas: %d" DEG, thEdit); showMsg(m);
    Serial.printf("# Batas %d derajat dikirim ke unit belakang\n", thEdit); mode = PANTAU;
  }
}
void onLongPress() {
  if (prevFlags & 28) { qCmd('Q', 0); return; }
  if (mode == PANTAU) { qCmd('C', 0); showMsg("Kalibrasi kirim"); Serial.println("# Perintah kalibrasi dikirim ke unit belakang"); }
  else mode = PANTAU;
}

// Perintah dari USB: satu karakter (kalibrasi, dll.) atau teks "kp 2.5", "ki 0.5", "kd 1.0", "pid on", "pid off", "pid"
char serBuf[24]; int serLen = 0; uint32_t serLast = 0;
void serialLine(char *s) {
  int n = (int)strlen(s);
  if (n == 1) { if (strchr("cCmMyYpPrRtTdDxXbBoOzZqQ", s[0])) qCmd(s[0], 0); return; }
  for (char *p = s; *p; p++) *p = (char)tolower((unsigned char)*p);
  if (!strncmp(s, "kp ", 3)) qCmd('k', (float)atof(s + 3));
  else if (!strncmp(s, "ki ", 3)) qCmd('i', (float)atof(s + 3));
  else if (!strncmp(s, "kd ", 3)) qCmd('j', (float)atof(s + 3));
  else if (!strcmp(s, "pid on")) qCmd('G', 1);
  else if (!strcmp(s, "pid off")) qCmd('G', 2);
  else if (!strcmp(s, "pid")) qCmd('G', 3);
}
void serialPoll(uint32_t now) {
  while (Serial.available()) {
    char ch = (char)Serial.read();
    if (ch == '\n' || ch == '\r') { if (serLen) { serBuf[serLen] = 0; serLen = 0; serialLine(serBuf); } }
    else if (serLen < (int)sizeof(serBuf) - 1) { serBuf[serLen++] = ch; serLast = now; }
  }
  if (serLen && now - serLast > 80) { serBuf[serLen] = 0; serLen = 0; serialLine(serBuf); }
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_CLK, INPUT_PULLUP); pinMode(PIN_DT, INPUT_PULLUP); pinMode(PIN_SW, INPUT_PULLUP);
  encState = (uint8_t)((digitalRead(PIN_CLK) << 1) | digitalRead(PIN_DT));
  attachInterrupt(digitalPinToInterrupt(PIN_CLK), encISR, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_DT), encISR, CHANGE);
  lcdInit(); lcdLine(0, "Unit depan"); lcdLine(1, "Memulai...");
  snprintf(tData, sizeof(tData), "smartposture/%s/data", DEVICE_ID);
  snprintf(tEvent, sizeof(tEvent), "posture/%s/event", DEVICE_ID);
  snprintf(tCmd, sizeof(tCmd), "posture/%s/command", DEVICE_ID);
  snprintf(clientId, sizeof(clientId), "posture-depan-%06X", (unsigned)(ESP.getEfuseMac() >> 24));
  wifiConnect();
  mqtt.setServer(MQTT_HOST, MQTT_PORT); mqtt.setBufferSize(320); mqtt.setKeepAlive(15); mqtt.setSocketTimeout(2); mqtt.setCallback(onMqtt);
  Serial.printf("# MAC unit depan: %s\n", WiFi.macAddress().c_str());
  if (esp_now_init() != ESP_OK) { Serial.println("# ERROR: ESP-NOW gagal dimulai"); return; }
  esp_now_register_recv_cb(onRecv);
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, BACK_MAC, 6); peer.channel = 0; peer.encrypt = false;   // 0 = pakai channel yang sedang aktif
  if (esp_now_add_peer(&peer) != ESP_OK) Serial.println("# ERROR: gagal menambah peer unit belakang");
  Serial.println("# Unit depan siap. Menunggu data dari unit belakang...");
  lastActivity = millis();                       // lampu latar menyala penuh dulu sebelum hitung mundur mati otomatis
}

void loop() {
  uint32_t now = millis();
  serialPoll(now);                               // perintah dari monitor_postur.html (USB) diteruskan ke unit belakang
  {                                              // putaran rotary (dari interupsi); bila arah terbalik, tukar +1 dan -1
    int st; portENTER_CRITICAL(&encMux); st = encSteps; encSteps = 0; portEXIT_CRITICAL(&encMux);
    if (st) lastActivity = now;
    while (st > 0) { onRotate(1); st--; }
    while (st < 0) { onRotate(-1); st++; }
  }
  bool sw = digitalRead(PIN_SW);
  if (sw != swLast) { swT = now; swLast = sw; lastActivity = now; if (sw == LOW && !blOn) swWake = true; }   // tekan saat layar mati = hanya membangunkan
  if (now - swT > 50 && sw != swState) {         // debounce 50 ms
    swState = sw;
    if (swState == LOW) { pressT = now; longDone = false; if (swWake) { swIgnore = true; swWake = false; } else { int32_t dr = (int32_t)(swT - lastRotMs); swIgnore = (dr > -200 && dr < (int32_t)ROT_LOCK_MS); } }   // baru saja memutar = salah-tekan
    else { swWake = false; if (!longDone && !swIgnore) onShortPress(); }
  }
  if (swState == LOW) { int32_t dp = (int32_t)(lastRotMs - pressT); if (dp > 0 && dp < 600000) swIgnore = true; }   // memutar sambil tertekan = bukan klik
  if (swState == LOW && !longDone && !swIgnore && now - pressT >= 1000) { longDone = true; onLongPress(); }

  if (gotNew) {
    gotNew = false;
    DataPkt d = last; haveData = true;
    if (now - lastAck > 500) { lastAck = now; sendCmd('A', 0); }        // ack: memberi tahu unit belakang bahwa channel cocok
    trackEvent(d);
    if (now - lastPub >= PUBLISH_MS || ((d.flags ^ prevFlags) & 1)) { lastPub = now; publishData(d); }
    if ((prevFlags & 4) && !(d.flags & 4)) Serial.printf("# Kalibrasi selesai: offset pitch=%.1f roll=%.1f\n", d.p0, d.r0);
    if ((d.flags & 2) != (prevFlags & 2)) {
      Serial.println((d.flags & 2) ? "# Buzzer dimatikan (mute)" : "# Buzzer aktif");
      if (d.flags & 2) showMsg2("Buzzer MUTE", "(tidak berbunyi)", 1500); else showMsg2("Buzzer AKTIF", "(bunyi alarm)", 1500);
    }
    if ((prevFlags & 8) && (d.flags & 16)) showMsg2("1/2 selesai!", "Sekarang condong", 1800);
    if (prevPm != 255 && d.pm != prevPm) { if (d.pm) showMsg2("PID AKTIF", "(bunyi bertahap)", 1500); else showMsg2("PID MATI", "(on-off 2 level)", 1500); }
    prevPm = d.pm;
    if (!(prevFlags & 1) && (d.flags & 1)) { Serial.println("# ALARM: membungkuk lama"); lastActivity = now; }
    prevFlags = d.flags;
    if (!(d.flags & 28)) {
    char txt[64];
    if (d.tilt < LURUS_DEG) snprintf(txt, sizeof(txt), "LURUS (0 derajat)");
    else snprintf(txt, sizeof(txt), "miring %d derajat ke %s", (int)roundf(d.tilt), arahTeks(d.brg));
    Serial.printf("Posisi: %s%s | pitch:%.1f,roll:%.1f,tilt:%.1f,brg:%.0f,yaw:%.1f,alarm:%d,hold:%.1f,p0:%.1f,r0:%.1f,rssi:%d,u:%d,pp:%d,pi:%d,pd:%d,pm:%d\n",
                  txt, (d.flags & 1) ? " [ALARM]" : "", d.pitch, d.roll, d.tilt, d.brg, d.yaw, (d.flags & 1) ? 1 : 0, d.hold, d.p0, d.r0, (int)lastRssi, (int)d.pu, (int)d.pp, (int)d.pi, (int)d.pd, (int)d.pm);
    }
  }
  if (lastRx && now - lastRx > 2000 && now - lastWarn > 3000) { lastWarn = now; Serial.println("# PERINGATAN: tidak ada data dari unit belakang (cek daya dan jarak)"); }
  serviceCmd(now);
  mqttService(now);
  lcdService(now);
  {                                              // lampu latar: nyala saat ada aktivitas, alarm, kalibrasi/orientasi, atau pesan
    bool wantOn = (BL_TIMEOUT_MS == 0) || (now - lastActivity < BL_TIMEOUT_MS) || (now < msgUntil) || (prevFlags & 0x7D);
    if (wantOn != blOn) { blOn = wantOn; lcdBacklight(blOn); }
  }
  render(now);
}