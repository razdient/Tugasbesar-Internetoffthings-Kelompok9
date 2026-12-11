// UNIT BELAKANG (final v6) - ESP32 + MPU6050 + buzzer + tombol kalibrasi (opsional)
// v3: sensor boleh menghadap ke arah mana pun (kalibrasi orientasi 2 langkah: perintah O),
//     kalibrasi nol menolak sampel saat bergerak, 'LURUS' bila miring < 5 derajat.
// v4: progres kalibrasi/orientasi dikirim ke LCD unit depan (bilah progres, sudut langsung), hasil sukses/gagal,
//     perintah Q = batal, perintah M bisa mute/unmute eksplisit (val 1 = mute, 2 = unmute, 0 = ganti).
// v6: pengendali PID untuk intensitas peringatan (error sudut -> frekuensi dan irama bunyi). Atur lewat USB:
//     'kp 2.5', 'ki 0.5', 'kd 1.0', 'pid on', 'pid off', 'pid' (lihat nilai). 'pid off' = perilaku on-off 2 tingkat lama.
// Terhubung ke unit depan lewat ESP-NOW; channel mengikuti unit depan secara otomatis.
// Motor getar dihapus.
// Tanpa library eksternal (MPU6050 dibaca lewat register I2C).
// Wire: MPU6050 SDA=21, SCL=22 | Buzzer=GPIO25 | Tombol=GPIO27 ke GND

#include <Wire.h>
#include <Preferences.h>
#include <math.h>
#include <ctype.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>

void initNow();   // didefinisikan di bagian komunikasi (di bawah)

// ===== Pin =====
const int PIN_SDA = 21;
const int PIN_SCL = 22;
const int PIN_BUZZER = 25;
const int PIN_BUTTON = 27;   // INPUT_PULLUP, tekan = LOW

// ===== Orientasi sensor =====
// Sensor boleh dipasang menghadap ke mana saja. Arah DEPAN dan ATAS badan dipelajari lewat
// kalibrasi orientasi 2 langkah (perintah O / menu Orientasi di unit depan):
//   1) duduk tegak, diam 2 detik   2) condongkan badan ke DEPAN sekitar 25 derajat, tahan 2 detik.
// Sebelum dikalibrasi dipakai asumsi bawaan: sumbu X sensor = depan, sumbu Z sensor = atas.
float axF[3] = {1, 0, 0}, axL[3] = {0, 1, 0}, axU[3] = {0, 0, 1};   // depan, kiri, atas badan (dalam sumbu sensor)
bool orientOK = false;

// ===== Parameter (nilai awal rancangan, bukan angka baku klinis) =====
float TILT_ON  = 20.0f;    // miring > 20 derajat ke ARAH MANA PUN (depan, belakang, kiri, kanan, serong)
const float HISTERESIS = 5.0f;   // alarm (status/kejadian) baru dianggap selesai bila sudut < batas - histeresis
float TILT_OFF = 15.0f;    // alarm mati di bawah ini (histeresis)
uint32_t HOLD_MS = 10000;  // harus bertahan 10 detik
const uint32_t ESC_MS  = 30000;  // setelah 30 detik bunyi makin cepat
const float ALPHA = 0.98f;       // bobot giroskop pada filter komplementer
const uint32_t LOOP_MS = 20;     // 50 Hz
const float LURUS_DEG = 5.0f;    // di bawah ini dianggap LURUS (arah belum bermakna, bergoyang karena derau)

const uint8_t MPU_ADDR = 0x68;   // AD0 ke GND
const float RAD2DEG = 57.2957795f;

// ===== Buzzer (LEDC) - mendukung ESP32 Arduino core 2.x dan 3.x =====
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
void buzzInit()            { ledcAttach(PIN_BUZZER, 2000, 10); }
void buzzTone(uint32_t f)  { ledcWriteTone(PIN_BUZZER, f); }
#else
const int BUZZ_CH = 0;
void buzzInit()            { ledcSetup(BUZZ_CH, 2000, 10); ledcAttachPin(PIN_BUZZER, BUZZ_CH); }
void buzzTone(uint32_t f)  { ledcWriteTone(BUZZ_CH, f); }
#endif

uint32_t curFreq = 0;
void buzzSet(uint32_t f) {            // hanya menulis bila berubah
  if (f == curFreq) return;
  curFreq = f;
  buzzTone(f);
}
void beepBlocking(uint32_t f, uint32_t ms) { buzzTone(f); delay(ms); buzzTone(0); curFreq = 0; }

// ===== MPU6050 =====
bool mpuWrite(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

bool readMPU(float a[3], float g[3]) {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(0x3B);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)MPU_ADDR, (uint8_t)14) != 14) return false;
  int16_t v[7];
  for (int i = 0; i < 7; i++) {
    uint8_t hi = Wire.read();
    uint8_t lo = Wire.read();
    v[i] = (int16_t)((hi << 8) | lo);
  }
  a[0] = v[0] / 4096.0f;  a[1] = v[1] / 4096.0f;  a[2] = v[2] / 4096.0f;   // +-8 g
  g[0] = v[4] / 65.5f;    g[1] = v[5] / 65.5f;    g[2] = v[6] / 65.5f;     // +-500 deg/s
  return true;
}

float dot3(const float u[3], const float v[3]) { return u[0] * v[0] + u[1] * v[1] + u[2] * v[2]; }
void cross3(const float u[3], const float v[3], float o[3]) {
  o[0] = u[1] * v[2] - u[2] * v[1]; o[1] = u[2] * v[0] - u[0] * v[2]; o[2] = u[0] * v[1] - u[1] * v[0];
}
bool norm3(float v[3]) {
  float n = sqrtf(dot3(v, v)); if (n < 1e-4f) return false;
  v[0] /= n; v[1] /= n; v[2] /= n; return true;
}

// Mengubah sumbu sensor menjadi sudut badan (memakai sumbu depan/kiri/atas hasil kalibrasi orientasi).
// pitch + = condong ke depan, roll + = condong ke kanan.
void bodyAngles(const float a[3], const float g[3],
                float &pitchAcc, float &rollAcc, float &pitchRate, float &rollRate, float &yawRate) {
  float fwd = dot3(a, axF), side = dot3(a, axL), up = dot3(a, axU);
  pitchAcc  = atan2f(-fwd, sqrtf(side * side + up * up)) * RAD2DEG;
  rollAcc   = atan2f(side, up) * RAD2DEG;
  pitchRate = dot3(g, axL);
  rollRate  = dot3(g, axF);
  yawRate   = -dot3(g, axU);          // + = berputar ke kanan
}

// Sudut miring total dari tegak, dan arahnya (0=depan, 90=kanan, 180=belakang, 270=kiri)
void tiltDir(float pitchDeg, float rollDeg, float &tilt, float &bearing) {
  float a = pitchDeg / RAD2DEG, b = rollDeg / RAD2DEG;
  float c = cosf(a) * cosf(b);
  if (c > 1) c = 1; if (c < -1) c = -1;
  tilt = acosf(c) * RAD2DEG;
  bearing = atan2f(cosf(a) * sinf(b), sinf(a)) * RAD2DEG;
  if (bearing < 0) bearing += 360.0f;
}
const char* arahTeks(float brg) {
  static const char* n[8] = {"depan", "serong kanan-depan", "kanan", "serong kanan-belakang",
                             "belakang", "serong kiri-belakang", "kiri", "serong kiri-depan"};
  return n[((int)roundf(brg / 45.0f)) % 8];
}

// ===== Status =====
Preferences prefs;
float pitch = 0, roll = 0;          // sudut terfilter (absolut)
float pitch0 = 0, roll0 = 0;
int pSign = 1, rSign = 1, ySign = 1;   // -1 = arah dibalik (disimpan di memori)
bool dbg = false;                      // true = cetak data mentah sensor
float yaw = 0, yaw0 = 0, yawBias = 0;   // arah hadap dari giroskop (perkiraan, bisa melayang)        // offset hasil kalibrasi (= 0 derajat)
bool inited = false;
uint32_t lastUs = 0, lastLoop = 0, lastPrint = 0;

bool over = false, alarmOn = false, muted = false;
float curTilt = 0;                // miring total terkini (setelah kalibrasi)
uint32_t tStart = 0;

bool calibrating = false;
float calP = 0, calR = 0;
int calN = 0;
uint32_t calT0 = 0;
const int CAL_SAMPLES = 40;         // 40 x 20 ms = 0,8 detik

// tombol: tekan singkat = kalibrasi, tahan 2 detik = mute/unmute
bool btnState = HIGH, btnLast = HIGH, longDone = false;
uint32_t btnT = 0, pressT = 0;

void startCalibration() {
  calibrating = true; calP = 0; calR = 0; calN = 0; calT0 = millis();
  over = false; alarmOn = false; buzzSet(0);
  Serial.println("# Kalibrasi: duduk tegak, jangan bergerak...");
}

// ===== Kalibrasi orientasi (2 langkah) =====
int oriStep = 0;                       // 0 = tidak aktif, 1 = tegak, 2 = condong ke depan
uint32_t oriT0 = 0; int oriN = 0; float oriSum[3] = {0, 0, 0}, oriU[3] = {0, 0, 1};
float oriAng = 0, oriProg = 0;           // sudut condong saat ini dan progres tahan (0-100), dikirim ke LCD unit depan
uint8_t resultBits = 0; uint32_t resultUntil = 0;
// hasil kalibrasi/orientasi ditampilkan 3 detik di LCD: bit5 = sukses, bit6 = gagal, bit7 = jenis (1 = orientasi, 0 = kalibrasi)
void setResult(bool ok, bool isOri) { resultBits = (ok ? 32 : 64) | (isOri ? 128 : 0); resultUntil = millis() + 3000; }

void startOrientation() {
  oriStep = 1; oriT0 = millis(); oriN = 0; oriSum[0] = oriSum[1] = oriSum[2] = 0; oriAng = 0; oriProg = 0;
  calibrating = false; over = false; alarmOn = false; buzzSet(0);
  Serial.println("# ORIENTASI 1/2: duduk TEGAK dan diam sekitar 2 detik...");
}
void abortOrientation(const char *why) {
  oriStep = 0; setResult(false, true); Serial.printf("# Orientasi dibatalkan: %s\n", why); beepBlocking(500, 250);
}
void resetOrientation() {
  const float F0[3] = {1, 0, 0}, L0[3] = {0, 1, 0}, U0[3] = {0, 0, 1};
  memcpy(axF, F0, sizeof(axF)); memcpy(axL, L0, sizeof(axL)); memcpy(axU, U0, sizeof(axU));
  orientOK = false; prefs.remove("ori");
  pSign = rSign = ySign = 1; prefs.putInt("ps", 1); prefs.putInt("rs", 1); prefs.putInt("ys", 1);
  pitch0 = 0; roll0 = 0; prefs.putFloat("p0", 0); prefs.putFloat("r0", 0);
  inited = false; yaw0 = yaw;
}
void updateOrientation(const float a[3], const float g[3], uint32_t now) {
  if (now - oriT0 > 30000) { abortOrientation("waktu habis (30 detik)"); return; }
  float gm = sqrtf(dot3(g, g));
  float an[3] = {a[0], a[1], a[2]};
  if (!norm3(an)) return;
  if (oriStep == 1) {
    if (gm > 20.0f) { oriN = 0; oriProg = 0; oriSum[0] = oriSum[1] = oriSum[2] = 0; return; }   // bergerak: ulangi
    oriSum[0] += an[0]; oriSum[1] += an[1]; oriSum[2] += an[2]; oriN++; oriProg = oriN;
    if (oriN >= 100) {                                                            // 100 x 20 ms = 2 detik
      memcpy(oriU, oriSum, sizeof(oriU)); norm3(oriU);
      oriStep = 2; oriN = 0; oriProg = 0; oriAng = 0; oriSum[0] = oriSum[1] = oriSum[2] = 0;
      beepBlocking(1500, 80);
      Serial.println("# ORIENTASI 2/2: condongkan badan ke DEPAN sekitar 25 derajat, tahan diam 2 detik...");
    }
    return;
  }
  float c = dot3(an, oriU); if (c > 1) c = 1; if (c < -1) c = -1;
  float ang = acosf(c) * RAD2DEG;
  oriAng = ang;
  if (gm > 20.0f || ang < 12.0f || ang > 60.0f) { oriN = 0; oriProg = 0; oriSum[0] = oriSum[1] = oriSum[2] = 0; return; }
  oriSum[0] += an[0]; oriSum[1] += an[1]; oriSum[2] += an[2]; oriN++; oriProg = oriN;
  if (oriN < 100) return;
  float m[3] = {oriSum[0], oriSum[1], oriSum[2]}; norm3(m);
  float d = dot3(m, oriU);
  float v[3] = {m[0] - d * oriU[0], m[1] - d * oriU[1], m[2] - d * oriU[2]};      // komponen condong, tegak lurus "atas"
  if (!norm3(v)) { abortOrientation("condong ke depan kurang jelas"); return; }
  float F[3] = {-v[0], -v[1], -v[2]};                                             // condong ke depan: gravitasi bergeser ke arah BELAKANG
  float L[3]; cross3(oriU, F, L); norm3(L);
  memcpy(axF, F, sizeof(axF)); memcpy(axL, L, sizeof(axL)); memcpy(axU, oriU, sizeof(axU));
  orientOK = true;
  float all[9] = {F[0], F[1], F[2], L[0], L[1], L[2], oriU[0], oriU[1], oriU[2]};
  prefs.putBytes("ori", all, sizeof(all));
  pSign = rSign = ySign = 1; prefs.putInt("ps", 1); prefs.putInt("rs", 1); prefs.putInt("ys", 1);
  pitch0 = 0; roll0 = 0; prefs.putFloat("p0", 0); prefs.putFloat("r0", 0);       // pose tegak langkah 1 = titik 0
  inited = false; yaw0 = yaw; oriStep = 0;
  Serial.printf("# Orientasi tersimpan. Depan=(%.2f,%.2f,%.2f) Atas=(%.2f,%.2f,%.2f). Titik 0 = pose tegak langkah 1.\n",
                F[0], F[1], F[2], oriU[0], oriU[1], oriU[2]);
  setResult(true, true);
  beepBlocking(1500, 80); delay(80); beepBlocking(1500, 80);
}

void handleButton() {
  bool r = digitalRead(PIN_BUTTON);
  uint32_t now = millis();
  if (r != btnLast) { btnT = now; btnLast = r; }
  if (now - btnT > 30 && r != btnState) {
    btnState = r;
    if (btnState == LOW) {
      pressT = now; longDone = false;
      Serial.println("# Tombol DITEKAN");
      beepBlocking(2000, 30);            // bunyi pendek = tombol terbaca
    } else {
      Serial.println("# Tombol DILEPAS");
      if (!longDone) startCalibration();
    }
  }
  if (btnState == LOW && !longDone && now - pressT >= 2000) {
    longDone = true;
    muted = !muted;
    buzzSet(0);
    Serial.println(muted ? "# Buzzer dimatikan (mute)" : "# Buzzer aktif");
  }
}

// ===== Pengendali PID: error sudut -> intensitas peringatan (bunyi) =====
// Sensor  : MPU6050 + filter komplementer (sudut miring 'tilt').   Aktuator: buzzer.   Plant: postur pengguna (manusia di dalam loop).
// Setpoint: batas miring TILT_ON (20 derajat). Error e = tilt - TILT_ON, hanya bila positif (di bawah batas tidak ada peringatan).
// Keluaran: u = Kp*e + Ki*integral(e dt) + Kd*d(tilt)/dt, dibatasi 0..100 %.
//   P : makin jauh melewati batas, makin mendesak.
//   I : makin lama membungkuk, makin mendesak. Anti-windup: integrasi berhenti saat u jenuh, dan I dibatasi.
//   D : turunan terhadap PENGUKURAN (tanpa 'derivative kick'), disaring (konstanta waktu D_TAU) dan dibatasi +-D_MAX.
//       Bernilai negatif saat pengguna sedang memperbaiki postur sehingga bunyi melunak.
// u dipetakan ke bunyi: frekuensi 1000 + 10*u Hz, jeda 2000 - 15*u ms (u = 0 dan u = 100 sama dengan perilaku lama).
float KP = 2.5f, KI = 0.5f, KD = 1.0f;       // satuan: %/derajat, %/(derajat*detik), %/(derajat/detik)
bool pidOn = true;
const float U_MAX = 100.0f, I_MAX = 100.0f, D_MAX = 40.0f, D_TAU = 0.3f;
float pidI = 0, pidDf = 0, pidU = 0, pidTermP = 0, pidTermD = 0, pidPrev = 0, loopDt = 0.02f;

void pidReset() { pidI = 0; pidDf = 0; pidU = 0; pidTermP = 0; pidTermD = 0; }
void pidStep(float tilt, float dt, bool active) {
  if (!active) { pidReset(); pidPrev = tilt; return; }          // tidak sedang membungkuk: semua keadaan dikosongkan
  float e = tilt - TILT_ON; if (e < 0) e = 0;
  float dRaw = (tilt - pidPrev) / dt; pidPrev = tilt;           // turunan terhadap pengukuran
  pidDf += (dRaw - pidDf) * dt / (D_TAU + dt);                  // penyaring orde satu
  float P = KP * e;
  float D = KD * pidDf; if (D > D_MAX) D = D_MAX; if (D < -D_MAX) D = -D_MAX;
  float raw = P + pidI + D;
  if (!(raw >= U_MAX && e > 0)) pidI += KI * e * dt;            // anti-windup (conditional integration)
  if (pidI > I_MAX) pidI = I_MAX; if (pidI < 0) pidI = 0;
  float u = P + pidI + D; if (u > U_MAX) u = U_MAX; if (u < 0) u = 0;
  pidU = u; pidTermP = P; pidTermD = D;
}
float uOut() { return pidOn ? pidU : ((alarmOn && (millis() - tStart) >= ESC_MS) ? 100.0f : 0.0f); }   // u yang dipakai buzzer
int8_t i8(float v) { v = roundf(v); if (v > 127) v = 127; if (v < -127) v = -127; return (int8_t)v; }
void pidPrint() {
  float u = uOut();
  Serial.printf("# PID %s: Kp=%.2f Ki=%.2f Kd=%.2f | u=%.0f%% (P=%.1f I=%.1f D=%.1f) | bunyi %d Hz tiap %d ms\n",
                pidOn ? "AKTIF" : "MATI (on-off 2 tingkat)", KP, KI, KD, u, pidTermP, pidI, pidTermD, (int)(1000 + 10 * u), (int)(2000 - 15 * u));
}

void updatePosture(uint32_t now) {
  float relP = pitch - pitch0;
  float relR = roll - roll0;
  float tilt, brg;
  tiltDir(relP, relR, tilt, brg);
  curTilt = tilt;
  bool bad  = tilt > TILT_ON;
  bool good = tilt < TILT_OFF;

  if (bad) {
    if (!over) { over = true; tStart = now; }
    if (!alarmOn && now - tStart >= HOLD_MS) {
      alarmOn = true;
      Serial.println("# ALARM: membungkuk lama");
    }
  } else if (good) {
    if (alarmOn) Serial.println("# Postur kembali normal");
    over = false; alarmOn = false;
  } else if (!alarmOn) {
    over = false;                   // zona histeresis: timer dibatalkan bila belum alarm
  }
  pidStep(tilt, loopDt, over || alarmOn);
}

void updateBuzzer(uint32_t now) {
  // Buzzer hanya berbunyi selama miring masih di atas batas. Status alarm (layar/dashboard) tetap
  // bertahan sampai sudut < batas - histeresis agar tidak berkedip-kedip.
  static uint32_t phase0 = 0;
  if (!alarmOn || muted || curTilt <= TILT_ON) { buzzSet(0); phase0 = now; return; }
  float u = uOut();                                         // PID aktif: dari pengendali. PID mati: 0, lalu 100 setelah 30 detik (lama)
  uint32_t period = (uint32_t)(2000.0f - 15.0f * u);        // 2000 ms ... 500 ms
  uint32_t freq = (uint32_t)(1000.0f + 10.0f * u);          // 1000 Hz ... 2000 Hz
  if (now - phase0 >= period) phase0 = now;
  if (now - phase0 < 150) buzzSet(freq); else buzzSet(0);
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  buzzInit();
  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setClock(400000);

  if (!mpuWrite(0x6B, 0x00)) Serial.println("# ERROR: MPU6050 tidak terdeteksi, cek SDA/SCL/AD0");
  delay(100);
  mpuWrite(0x1A, 0x04);   // filter digital 21 Hz
  mpuWrite(0x1B, 0x08);   // giroskop +-500 deg/s
  mpuWrite(0x1C, 0x10);   // akselerometer +-8 g

  Wire.beginTransmission(MPU_ADDR); Wire.write(0x75); Wire.endTransmission(false);
  Wire.requestFrom((uint8_t)MPU_ADDR, (uint8_t)1);
  uint8_t who = Wire.available() ? Wire.read() : 0xFF;
  Serial.printf("# MPU WHO_AM_I=0x%02X (normal 0x68; 0xFF = sensor tidak terbaca)\n", who);
  Serial.printf("# Tombol saat boot: %s\n", digitalRead(PIN_BUTTON) ? "HIGH (benar)" : "LOW (kaki tombol salah / terhubung terus)");
  prefs.begin("posture", false);
  {
    float all[9];
    if (prefs.getBytesLength("ori") == sizeof(all)) {
      prefs.getBytes("ori", all, sizeof(all));
      memcpy(axF, all, sizeof(axF)); memcpy(axL, all + 3, sizeof(axL)); memcpy(axU, all + 6, sizeof(axU));
      orientOK = true;
    }
    Serial.println(orientOK ? "# Orientasi sensor: dari kalibrasi (tersimpan)"
                            : "# Orientasi sensor: BAWAAN (X=depan, Z=atas). Bila arah salah, kirim O untuk kalibrasi orientasi");
  }
  {                                 // ukur bias giroskop saat diam (jangan digerakkan saat menyala)
    float sum = 0; int n = 0;
    for (int i = 0; i < 100; i++) {
      float a[3], g[3], pa, ra, pr, rr, yr;
      if (readMPU(a, g)) { bodyAngles(a, g, pa, ra, pr, rr, yr); sum += yr; n++; }
      delay(5);
    }
    if (n) yawBias = sum / n;
    Serial.printf("# Bias giroskop yaw=%.2f deg/s (jangan gerakkan sensor saat menyala)\n", yawBias);
  }
  pSign = prefs.getInt("ps", 1); rSign = prefs.getInt("rs", 1); ySign = prefs.getInt("ys", 1);
  pitch0 = prefs.getFloat("p0", 0.0f);
  roll0  = prefs.getFloat("r0", 0.0f);
  Serial.printf("# Titik 0 tersimpan: pitch=%.1f roll=%.1f\n", pitch0, roll0);
  TILT_ON = prefs.getFloat("th", 20.0f); TILT_OFF = TILT_ON - HISTERESIS;
  HOLD_MS = prefs.getUInt("hs", 10) * 1000UL;
  Serial.printf("# Batas miring: %.0f derajat, waktu tahan: %u detik\n", TILT_ON, (unsigned)(HOLD_MS / 1000));
  KP = prefs.getFloat("kp", 2.5f); KI = prefs.getFloat("ki", 0.5f); KD = prefs.getFloat("kd", 1.0f); pidOn = prefs.getInt("pid", 1) != 0;
  pidPrint();
  initNow();
  Serial.println("# Siap. Tombol: tekan = kalibrasi 0 derajat, tahan 2 detik = mute");
  beepBlocking(1500, 80);
  lastUs = micros();
}

// ===== Komunikasi ESP-NOW dengan unit depan =====
uint8_t FRONT_MAC[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};   // FF.. = siaran ke semua; ganti dengan MAC unit depan
const uint8_t MAGIC = 0xA5;
struct __attribute__((packed)) DataPkt { uint8_t magic, type; float pitch, roll, tilt, brg, yaw, hold, p0, r0; uint8_t flags, th, hs; uint16_t batt_mV; uint8_t pu, pm; int8_t pp, pi, pd; };  // type 1
struct __attribute__((packed)) CmdPkt  { uint8_t magic, type; char cmd; float val; };                                                          // type 2
volatile char pendingCmd = 0; volatile float pendingVal = 0;
uint8_t nowCh = 1; volatile uint32_t lastHeard = 0; uint32_t lastHop = 0; bool searching = true;

void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (len != (int)sizeof(CmdPkt)) return;
  const CmdPkt *c = (const CmdPkt *)data;
  if (c->magic != MAGIC || c->type != 2) return;
  lastHeard = millis();                                   // dengar unit depan = channel sudah cocok
  if (c->cmd != 'A') { pendingVal = c->val; pendingCmd = c->cmd; }   // 'A' = ack saja
}

void initNow() {
  WiFi.mode(WIFI_STA); WiFi.disconnect();
  esp_wifi_set_channel(nowCh, WIFI_SECOND_CHAN_NONE);
  Serial.printf("# MAC unit belakang: %s\n", WiFi.macAddress().c_str());
  if (esp_now_init() != ESP_OK) { Serial.println("# ERROR: ESP-NOW gagal dimulai"); return; }
  esp_now_register_recv_cb(onRecv);
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, FRONT_MAC, 6); peer.channel = 0; peer.encrypt = false;
  if (esp_now_add_peer(&peer) != ESP_OK) Serial.println("# ERROR: gagal menambah peer unit depan");
}

// Unit depan berada di channel router Wi-Fi (bisa berubah). Unit belakang menyisir channel 1-13
// sampai mendengar balasan (ack) dari unit depan, lalu bertahan di channel itu.
void followChannel(uint32_t now) {
  bool linked = lastHeard && (now - lastHeard < 5000);
  if (linked) {
    if (searching) { searching = false; Serial.printf("# Terhubung ke unit depan, channel %d\n", nowCh); }
    return;
  }
  if (!searching) { searching = true; Serial.println("# Kontak dengan unit depan hilang, mencari channel..."); }
  if (now - lastHop < 600) return;
  lastHop = now;
  nowCh = nowCh % 13 + 1;
  esp_wifi_set_channel(nowCh, WIFI_SECOND_CHAN_NONE);
}

void sendNow(float p, float r, float tilt, float brg, float yw, float hold) {
  DataPkt d; d.magic = MAGIC; d.type = 1;
  d.pitch = p; d.roll = r; d.tilt = tilt; d.brg = brg; d.yaw = yw; d.hold = hold; d.p0 = pitch0; d.r0 = roll0;
  d.flags = (alarmOn ? 1 : 0) | (muted ? 2 : 0) | (calibrating ? 4 : 0) | (oriStep == 1 ? 8 : 0) | (oriStep == 2 ? 16 : 0)
            | (((int32_t)(resultUntil - millis()) > 0) ? resultBits : 0);
  // bit0 alarm, bit1 mute, bit2 kalibrasi, bit3 orientasi 1/2, bit4 orientasi 2/2, bit5 sukses, bit6 gagal, bit7 jenis hasil (1 = orientasi)
  d.hs = (uint8_t)(HOLD_MS / 1000);
  d.th = (uint8_t)roundf(TILT_ON);                                        // batas miring aktif, agar unit depan sinkron
  d.batt_mV = 0;                                                          // isi nanti dari pembagi tegangan baterai
  d.pm = pidOn ? 1 : 0; d.pu = (uint8_t)roundf(uOut());                  // PID: mode dan keluaran u (%)
  d.pp = pidOn ? i8(pidTermP) : 0; d.pi = pidOn ? i8(pidI) : 0; d.pd = pidOn ? i8(pidTermD) : 0;
  esp_now_send(FRONT_MAC, (uint8_t *)&d, sizeof(d));
}

// Perintah dari USB (halaman) atau dari unit depan (ESP-NOW). O=kalibrasi orientasi, Q=batal, Z=reset semua, C=kalibrasi, M=mute, Y=nol-kan arah, P/R/T=balik arah, D=data mentah, S=ubah batas
void handleCmd(char ch, float val) {
    if (ch == 'c' || ch == 'C') startCalibration();
    else if (ch == 'p' || ch == 'P') { pSign = -pSign; pitch = -pitch; pitch0 = -pitch0; prefs.putInt("ps", pSign); prefs.putFloat("p0", pitch0); Serial.println("# Arah depan-belakang DIBALIK"); }
    else if (ch == 'r' || ch == 'R') { rSign = -rSign; roll = -roll; roll0 = -roll0; prefs.putInt("rs", rSign); prefs.putFloat("r0", roll0); Serial.println("# Arah kiri-kanan DIBALIK"); }
    else if (ch == 't' || ch == 'T') { ySign = -ySign; yaw = -yaw; yaw0 = -yaw0; prefs.putInt("ys", ySign); Serial.println("# Arah putar DIBALIK"); }
    else if (ch == 'd' || ch == 'D') { dbg = !dbg; Serial.println(dbg ? "# Data mentah ON" : "# Data mentah OFF"); }
    else if (ch == 'y' || ch == 'Y') { yaw0 = yaw; Serial.println("# Arah hadap di-nol-kan"); }
    else if (ch == 'm' || ch == 'M') {
      if (val == 1) muted = true; else if (val == 2) muted = false; else muted = !muted;   // 1 = mute, 2 = unmute, lainnya = ganti
      buzzSet(0); Serial.println(muted ? "# Buzzer dimatikan (mute)" : "# Buzzer aktif");
    }
    else if (ch == 'q' || ch == 'Q') {
      if (oriStep) abortOrientation("dibatalkan pengguna");
      else if (calibrating) { calibrating = false; setResult(false, false); Serial.println("# Kalibrasi dibatalkan pengguna"); }
    }
    else if (ch == 'h' || ch == 'H') {
      if (val >= 3 && val <= 120) { HOLD_MS = (uint32_t)val * 1000UL; prefs.putUInt("hs", (uint32_t)val); Serial.printf("# Waktu tahan diubah: %u detik\n", (unsigned)val); }
    }
    else if (ch == 'b' || ch == 'B') { beepBlocking(1000, 150); delay(80); beepBlocking(2000, 150); Serial.println("# Tes buzzer"); }
    else if (ch == 'o' || ch == 'O') startOrientation();
    else if (ch == 'z' || ch == 'Z') { resetOrientation(); Serial.println("# RESET orientasi, arah, dan titik 0 ke bawaan. Kirim O untuk kalibrasi orientasi."); }
    else if (ch == 'g' || ch == 'G') {                              // PID: 1 = nyala, 2 = mati, 3 = tampilkan, lainnya = ganti
      if (val != 3) { if (val == 1) pidOn = true; else if (val == 2) pidOn = false; else pidOn = !pidOn; prefs.putInt("pid", pidOn ? 1 : 0); pidReset(); }
      pidPrint();
    }
    else if (ch == 'k') { if (val >= 0 && val <= 20) { KP = val; prefs.putFloat("kp", KP); pidPrint(); } }
    else if (ch == 'i') { if (val >= 0 && val <= 20) { KI = val; prefs.putFloat("ki", KI); pidPrint(); } }
    else if (ch == 'j') { if (val >= 0 && val <= 20) { KD = val; prefs.putFloat("kd", KD); pidPrint(); } }
    else if (ch == 'x' || ch == 'X') {
      pSign = rSign = ySign = 1; prefs.putInt("ps", 1); prefs.putInt("rs", 1); prefs.putInt("ys", 1);
      Serial.println("# Arah dikembalikan ke bawaan. Kalibrasi ulang dimulai.");
      startCalibration();
    }
    else if (ch == 's' || ch == 'S') {
      if (val >= 10 && val <= 40) { TILT_ON = val; TILT_OFF = val - HISTERESIS; prefs.putFloat("th", TILT_ON); Serial.printf("# Batas miring diubah: %.0f derajat\n", TILT_ON); }
    }
}

// Perintah teks lewat USB: "kp 2.5", "ki 0.5", "kd 1.0", "pid on", "pid off", "pid". Satu karakter tetap perintah biasa.
char serBuf[24]; int serLen = 0; uint32_t serLast = 0;
void serialLine(char *s) {
  int n = (int)strlen(s);
  if (n == 1) { if (strchr("kijKIJ", s[0])) Serial.println("# Gunakan 'kp 2.5', 'ki 0.5', atau 'kd 1.0'"); else handleCmd(s[0], 0); return; }
  for (char *p = s; *p; p++) *p = (char)tolower((unsigned char)*p);
  float v;
  if (!strncmp(s, "kp ", 3)) { v = (float)atof(s + 3); if (v >= 0 && v <= 20) { KP = v; prefs.putFloat("kp", KP); pidPrint(); } else Serial.println("# Kp harus 0..20"); }
  else if (!strncmp(s, "ki ", 3)) { v = (float)atof(s + 3); if (v >= 0 && v <= 20) { KI = v; prefs.putFloat("ki", KI); pidPrint(); } else Serial.println("# Ki harus 0..20"); }
  else if (!strncmp(s, "kd ", 3)) { v = (float)atof(s + 3); if (v >= 0 && v <= 20) { KD = v; prefs.putFloat("kd", KD); pidPrint(); } else Serial.println("# Kd harus 0..20"); }
  else if (!strcmp(s, "pid on")) handleCmd('G', 1);
  else if (!strcmp(s, "pid off")) handleCmd('G', 2);
  else if (!strcmp(s, "pid")) handleCmd('G', 3);
  else Serial.printf("# Perintah tidak dikenal: %s\n", s);
}
void serialPoll(uint32_t now) {
  while (Serial.available()) {
    char ch = (char)Serial.read();
    if (ch == '\n' || ch == '\r') { if (serLen) { serBuf[serLen] = 0; serLen = 0; serialLine(serBuf); } }
    else if (serLen < (int)sizeof(serBuf) - 1) { serBuf[serLen++] = ch; serLast = now; }
  }
  if (serLen && now - serLast > 80) { serBuf[serLen] = 0; serLen = 0; serialLine(serBuf); }   // tanpa akhir baris: anggap selesai
}

void loop() {
  serialPoll(millis());
  if (pendingCmd) { char c = pendingCmd; float v = pendingVal; pendingCmd = 0; handleCmd(c, v); }
  followChannel(millis());
  handleButton();
  uint32_t now = millis();
  if (now - lastLoop < LOOP_MS) return;
  lastLoop = now;

  float a[3], g[3];
  if (!readMPU(a, g)) {
    static uint32_t lastErr = 0;
    if (now - lastErr > 1000) { lastErr = now; Serial.println("# ERROR: gagal membaca MPU6050 (cek SDA/SCL/VCC/GND)"); }
    return;
  }
  static uint32_t lastWarn = 0;
  float upG = dot3(a, axU);
  if (!orientOK && !oriStep && upG < 0.6f && now - lastWarn > 5000) {
    lastWarn = now;
    Serial.println("# PERINGATAN: sensor tampaknya TIDAK terpasang seperti asumsi bawaan (X=depan, Z=atas). Kirim O untuk kalibrasi orientasi");
  }

  float pAcc, rAcc, pRate, rRate, yRate;
  bodyAngles(a, g, pAcc, rAcc, pRate, rRate, yRate);
  pAcc *= pSign; pRate *= pSign; rAcc *= rSign; rRate *= rSign;

  uint32_t us = micros();
  float dt = (us - lastUs) / 1e6f;
  lastUs = us;
  if (dt <= 0 || dt > 0.2f) dt = LOOP_MS / 1000.0f;
  loopDt = dt;

  if (!inited) { pitch = pAcc; roll = rAcc; inited = true; }
  else {
    pitch = ALPHA * (pitch + pRate * dt) + (1 - ALPHA) * pAcc;
    roll  = ALPHA * (roll  + rRate * dt) + (1 - ALPHA) * rAcc;
    yaw  += (yRate - yawBias) * ySign * dt;
  }

  float gm = sqrtf(dot3(g, g));
  if (oriStep) {
    pidReset();
    updateOrientation(a, g, now);
  } else if (calibrating) {
    pidReset();
    if (now - calT0 > 15000) { calibrating = false; setResult(false, false); Serial.println("# Kalibrasi dibatalkan: sensor terus bergerak. Coba lagi dan duduk diam."); }
    else if (gm > 25.0f) { calP = 0; calR = 0; calN = 0; }          // bergerak: ulangi pengumpulan sampel
    else { calP += pitch; calR += roll; calN++; }
    if (calibrating && calN >= CAL_SAMPLES) {
      pitch0 = calP / calN; roll0 = calR / calN; yaw0 = yaw;
      prefs.putFloat("p0", pitch0); prefs.putFloat("r0", roll0);
      calibrating = false; setResult(true, false);
      Serial.printf("# Kalibrasi selesai: offset pitch=%.1f roll=%.1f\n", pitch0, roll0);
      beepBlocking(1500, 80); delay(80); beepBlocking(1500, 80);
    }
  } else {
    updatePosture(now);
    updateBuzzer(now);
  }

  if (now - lastPrint >= 200) {     // format cocok untuk Serial Plotter
    lastPrint = now;
    float hold = over ? (now - tStart) / 1000.0f : 0.0f;
    float yw = fmodf(yaw - yaw0, 360.0f);
    if (yw > 180) yw -= 360; if (yw < -180) yw += 360;
    float p = pitch - pitch0, r = roll - roll0;
    float tilt, brg;
    tiltDir(p, r, tilt, brg);
    char txt[64];
    if (tilt < LURUS_DEG) snprintf(txt, sizeof(txt), "LURUS (0 derajat)");
    else snprintf(txt, sizeof(txt), "miring %d derajat ke %s", (int)roundf(tilt), arahTeks(brg));
    // satu baris: kalimat untuk dibaca manusia | data untuk monitor_postur.html
    Serial.printf("Posisi: %s%s | pitch:%.1f,roll:%.1f,tilt:%.1f,brg:%.0f,yaw:%.1f,alarm:%d,hold:%.1f,p0:%.1f,r0:%.1f,u:%d,pp:%d,pi:%d,pd:%d,pm:%d\n",
                  txt, alarmOn ? " [ALARM]" : "", p, r, tilt, brg, yw, alarmOn ? 1 : 0, hold, pitch0, roll0,
                  (int)roundf(uOut()), pidOn ? i8(pidTermP) : 0, pidOn ? i8(pidI) : 0, pidOn ? i8(pidTermD) : 0, pidOn ? 1 : 0);
    if (oriStep) { tilt = oriAng; hold = oriProg; }                      // saat orientasi: tilt = sudut condong, hold = progres (%)
    else if (calibrating) { hold = 100.0f * calN / CAL_SAMPLES; }       // saat kalibrasi: hold = progres (%)
    sendNow(p, r, tilt, brg, yw, hold);
    if (dbg) Serial.printf("# mentah: accel=(%.2f, %.2f, %.2f) g | gyro=(%.1f, %.1f, %.1f) deg/s\n", a[0], a[1], a[2], g[0], g[1], g[2]);
  }
}