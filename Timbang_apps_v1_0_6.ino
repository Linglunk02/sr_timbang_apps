#include <WiFi.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include "HX711.h"

const char* ssid     = "SR_SOLID";
const char* password = "STRES123";

const float BERAT_MAKS_KG = 20.0;
const float ZERO_DEADBAND = 0.02; // kg — noise kecil di sekitar nol

AsyncWebServer server(80);
HX711 scale;
LiquidCrystal_I2C lcd(0x27, 16, 2);

// Pin disesuaikan dengan wiring fisik alat (bukan pin default kode v1.0.2)
const int LOADCELL_DOUT_PIN = 23;
const int LOADCELL_SCK_PIN  = 19;
const int BUZZER_PIN        = 25;
const int LED_PIN           = 14;  // opsional - sesuaikan/lepas kalau LED tidak dipasang

float faktor_kalibrasi = 2300.0;

const int TOTAL_SAMPEL = 10;
float riwayat_bacaan[TOTAL_SAMPEL];
int   indeks_sampel         = 0;
bool  array_penuh           = false;
float berat_terakhir_stabil = 0.0;
bool  status_stabil         = false;

float berat_live_terkini = 0.0;
volatile bool permintaan_tare = false; // [FIX-RACE] diset handler HTTP, dieksekusi loop()

enum LcdTempMsg { LCD_NONE, LCD_TARE_OK, LCD_DATA_TERSIMPAN, LCD_ERROR_BERAT };

struct {
  bool        buzzerAktif      = false;
  unsigned long buzzerMulai    = 0;
  unsigned long buzzerDurasi   = 0;

  LcdTempMsg  lcdPesan         = LCD_NONE;
  unsigned long lcdMulai       = 0;
  unsigned long lcdDurasi      = 0;
  String      lcdBaris2        = "";     // baris ke-2 dinamis (mis. jumlah Rp)
} state;

// Beep non-blocking: set flag, dieksekusi & dimatikan otomatis di loop()
void beepAsync(unsigned long durasiMs) {
  digitalWrite(BUZZER_PIN, HIGH);
  state.buzzerAktif  = true;
  state.buzzerMulai  = millis();
  state.buzzerDurasi = durasiMs;
}

// Tampilkan pesan LCD sementara tanpa delay(); otomatis kembali ke status
// normal timbangan setelah durasiMs oleh loop()
void lcdTampilkanSementara(LcdTempMsg pesan, unsigned long durasiMs, String baris2 = "") {
  state.lcdPesan    = pesan;
  state.lcdMulai    = millis();
  state.lcdDurasi   = durasiMs;
  state.lcdBaris2   = baris2;

  lcd.clear();
  switch (pesan) {
    case LCD_TARE_OK:
      lcd.setCursor(0, 0); lcd.print("Tare Berhasil!");
      break;
    case LCD_DATA_TERSIMPAN:
      lcd.setCursor(0, 0); lcd.print("DATA TERSIMPAN!");
      lcd.setCursor(0, 1); lcd.print(baris2);
      break;
    case LCD_ERROR_BERAT:
      lcd.setCursor(0, 0); lcd.print("ERROR BERAT!");
      lcd.setCursor(0, 1); lcd.print(baris2);
      break;
    default: break;
  }
}

// ── Helper: getValue (tidak berubah dari v2.0.1.0) ──────────────────────────
String getValue(String data, char separator, int index) {
  int found = 0;
  int strIndex[] = {0, -1};
  int maxIndex = data.length() - 1;
  for (int i = 0; i <= maxIndex && found <= index; i++) {
    if (data.charAt(i) == separator || i == maxIndex) {
      found++;
      strIndex[0] = strIndex[1] + 1;
      strIndex[1] = (i == maxIndex) ? i + 1 : i;
    }
  }
  return found > index ? data.substring(strIndex[0], strIndex[1]) : "";
}

// ── Forward declarations handler ─────────────────────────────────────────────
void handleGetBeratLive(AsyncWebServerRequest *request);
void handleSimpanTransaksi(AsyncWebServerRequest *request);
void handleProsesCRUD(AsyncWebServerRequest *request);
void handleDownloadCSV(AsyncWebServerRequest *request);
void handleClearHistory(AsyncWebServerRequest *request);
void handleTare(AsyncWebServerRequest *request);
void handleSetCal(AsyncWebServerRequest *request);
void handleResetStabilisasi(AsyncWebServerRequest *request);
String buatOptionsNama();
String buatOptionsBarang(bool withHarga);

// [EDITABLE] Handler REST API baru
void handleApiNamaGet(AsyncWebServerRequest *request);
void handleApiNamaPost(AsyncWebServerRequest *request, uint8_t *data, size_t len);
void handleApiNamaPut(AsyncWebServerRequest *request, uint8_t *data, size_t len);
void handleApiNamaDelete(AsyncWebServerRequest *request, uint8_t *data, size_t len);
void handleApiBarangGet(AsyncWebServerRequest *request);
void handleApiBarangPost(AsyncWebServerRequest *request, uint8_t *data, size_t len);
void handleApiBarangPut(AsyncWebServerRequest *request, uint8_t *data, size_t len);
void handleApiBarangDelete(AsyncWebServerRequest *request, uint8_t *data, size_t len);
void handleApiHistoryGet(AsyncWebServerRequest *request);
void handleApiHistoryPut(AsyncWebServerRequest *request, uint8_t *data, size_t len);
void handleApiHistoryDelete(AsyncWebServerRequest *request, uint8_t *data, size_t len);
String jsonEscape(String s);
String extractJsonString(String body, String key);
long   extractJsonInt(String body, String key);
float  extractJsonFloat(String body, String key);

// ── setup() ──────────────────────────────────────────────────────────────────
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n\n=== BOOT MULAI (v1.0.2) ===");

  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);
  digitalWrite(LED_PIN, LOW);

  // WiFi dinyalakan paling awal, sebelum langkah apapun yang bisa macet
  // (mis. scale.tare() kalau HX711 belum terpasang), supaya AP tetap
  // bisa diakses untuk debugging walau ada modul lain yang bermasalah.
  WiFi.mode(WIFI_AP);
  WiFi.softAP(ssid, password);
  Serial.print("WiFi AP nyala, SSID: ");
  Serial.println(ssid);
  Serial.print("IP AP: ");
  Serial.println(WiFi.softAPIP());

  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("Memulai System..");

  if (!LittleFS.begin(true)) {
    Serial.println("Gagal memuat LittleFS!");
    return;
  }
  Serial.println("LittleFS OK");

  // Data master (sama seperti sebelumnya)
  if (LittleFS.exists("/cal.txt")) {
    File fCal = LittleFS.open("/cal.txt", FILE_READ);
    String sCal = fCal.readStringUntil('\n');
    fCal.close();
    sCal.trim();
    if (sCal != "") faktor_kalibrasi = sCal.toFloat();
  }
  if (!LittleFS.exists("/names.txt")) {
    File f = LittleFS.open("/names.txt", FILE_WRITE);
    f.println("Warga_RT01\nWarga_RT02\nWarga_RT03");
    f.close();
  }
  if (!LittleFS.exists("/items.txt")) {
    File f = LittleFS.open("/items.txt", FILE_WRITE);
    f.println("Plastik_Botol,3000\nKardus_Kertas,2000\nTembaga_Besi,15000");
    f.close();
  }

  // [ARCH-02] Pastikan file HTML statis ada di LittleFS.
  // File-file ini di-upload sekali via LittleFS Uploader (lihat panduan),
  // BUKAN dibuat runtime. Ini hanya pengecekan keberadaan file.
  if (!LittleFS.exists("/index.html") || !LittleFS.exists("/edit.html")) {
    Serial.println("PERINGATAN: index.html / edit.html tidak ditemukan di LittleFS!");
    Serial.println("Upload folder data/ terlebih dahulu via LittleFS Data Upload Tool.");
  }

  scale.begin(LOADCELL_DOUT_PIN, LOADCELL_SCK_PIN);
  scale.set_scale(faktor_kalibrasi);
  Serial.println("Menunggu HX711 siap...");

  // [DEBUG] Loop manual dengan log tiap 250ms (pengganti wait_ready_timeout()
  // yang sempat macet tanpa log). Kalau ini pun macet, log terakhir yang
  // tercetak menunjukkan persis di titik mana masalahnya.
  bool hx711_siap = false;
  unsigned long mulai_tunggu = millis();
  while (millis() - mulai_tunggu < 3000) {
    Serial.print("  ...cek is_ready(): ");
    bool r = scale.is_ready();
    Serial.println(r ? "TRUE" : "FALSE");
    if (r) { hx711_siap = true; break; }
    delay(250);
  }

  if (hx711_siap) {
    scale.tare();
    Serial.println("HX711 OK, tare selesai");
  } else {
    Serial.println("PERINGATAN: HX711 tidak terdeteksi (cek kabel DOUT/SCK) - tare dilewati");
  }

  // ── [ARCH-01] Routing ala ESPAsyncWebServer ────────────────────────────────

  // Halaman statis langsung di-stream dari LittleFS — TIDAK masuk heap RAM.
  server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html");

  // Endpoint dinamis: kirim data JSON kecil untuk mengisi dropdown via JS,
  // supaya index.html tetap statis dan tidak perlu template rendering.
  server.on("/get_options", HTTP_GET, [](AsyncWebServerRequest *request) {
    String json = "{\"nama\":[" + buatOptionsNama() + "],\"barang\":[" + buatOptionsBarang(true) + "]}";
    request->send(200, "application/json", json);
  });

  // Endpoint ringan khusus untuk menampilkan nilai kalibrasi aktif di edit.html
  server.on("/get_cal", HTTP_GET, [](AsyncWebServerRequest *request) {
    String json = "{\"faktor_kalibrasi\":" + String(faktor_kalibrasi, 2) + "}";
    request->send(200, "application/json", json);
  });

  server.on("/get_berat_live", HTTP_GET, handleGetBeratLive);
  server.on("/simpan_transaksi", HTTP_POST, handleSimpanTransaksi);
  server.on("/proses_crud", HTTP_POST, handleProsesCRUD);      // dipertahankan untuk kompatibilitas
  server.on("/download_csv", HTTP_GET, handleDownloadCSV);
  server.on("/clear_history", HTTP_GET, handleClearHistory);
  server.on("/tare", HTTP_GET, handleTare);
  server.on("/set_cal", HTTP_POST, handleSetCal);
  server.on("/reset_stabil", HTTP_GET, handleResetStabilisasi);

  // ── [EDITABLE] Endpoint REST JSON baru untuk inline-edit di edit.html ────────
  // Berbeda dari /proses_crud (form POST + redirect penuh), endpoint ini
  // menerima/mengirim JSON dan tidak melakukan redirect — supaya halaman
  // bisa memperbarui list di tempat tanpa reload.
  server.on("/api/nama", HTTP_GET, handleApiNamaGet);
  server.on("/api/barang", HTTP_GET, handleApiBarangGet);

  // POST/PUT/DELETE butuh body JSON — didaftarkan via onRequestBody
  server.on("/api/nama", HTTP_POST, [](AsyncWebServerRequest *r){}, NULL,
    [](AsyncWebServerRequest *r, uint8_t *data, size_t len, size_t, size_t){
      handleApiNamaPost(r, data, len);
    });
  server.on("/api/nama", HTTP_PUT, [](AsyncWebServerRequest *r){}, NULL,
    [](AsyncWebServerRequest *r, uint8_t *data, size_t len, size_t, size_t){
      handleApiNamaPut(r, data, len);
    });
  server.on("/api/nama", HTTP_DELETE, [](AsyncWebServerRequest *r){}, NULL,
    [](AsyncWebServerRequest *r, uint8_t *data, size_t len, size_t, size_t){
      handleApiNamaDelete(r, data, len);
    });

  server.on("/api/barang", HTTP_POST, [](AsyncWebServerRequest *r){}, NULL,
    [](AsyncWebServerRequest *r, uint8_t *data, size_t len, size_t, size_t){
      handleApiBarangPost(r, data, len);
    });
  server.on("/api/barang", HTTP_PUT, [](AsyncWebServerRequest *r){}, NULL,
    [](AsyncWebServerRequest *r, uint8_t *data, size_t len, size_t, size_t){
      handleApiBarangPut(r, data, len);
    });
  server.on("/api/barang", HTTP_DELETE, [](AsyncWebServerRequest *r){}, NULL,
    [](AsyncWebServerRequest *r, uint8_t *data, size_t len, size_t, size_t){
      handleApiBarangDelete(r, data, len);
    });

  // ── [RIWAYAT] Endpoint lihat/edit/hapus transaksi per-baris ───────────────
  server.on("/api/history", HTTP_GET, handleApiHistoryGet);
  server.on("/api/history", HTTP_PUT, [](AsyncWebServerRequest *r){}, NULL,
    [](AsyncWebServerRequest *r, uint8_t *data, size_t len, size_t, size_t){
      handleApiHistoryPut(r, data, len);
    });
  server.on("/api/history", HTTP_DELETE, [](AsyncWebServerRequest *r){}, NULL,
    [](AsyncWebServerRequest *r, uint8_t *data, size_t len, size_t, size_t){
      handleApiHistoryDelete(r, data, len);
    });

  server.begin();
  Serial.println("HTTP server (async) dimulai di port 80");

  beepAsync(300);
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("Timbangan Ready");
  lcd.setCursor(0, 1); lcd.print("192.168.4.1");
}

// ── loop() ───────────────────────────────────────────────────────────────────
void loop() {
  // AsyncWebServer TIDAK butuh server.handleClient() — request ditangani
  // di background oleh event loop LwIP. loop() jadi lebih ringan.

  // [ARCH-03] Matikan buzzer otomatis setelah durasi selesai (ganti delay())
  if (state.buzzerAktif && millis() - state.buzzerMulai >= state.buzzerDurasi) {
    digitalWrite(BUZZER_PIN, LOW);
    state.buzzerAktif = false;
  }

  // [ARCH-04] Kembalikan LCD ke tampilan normal setelah pesan sementara selesai
  if (state.lcdPesan != LCD_NONE && millis() - state.lcdMulai >= state.lcdDurasi) {
    state.lcdPesan = LCD_NONE;
    lcd.clear(); // loop pembacaan berat di bawah akan menimpa dengan status terbaru
  }

  // [FIX-RACE] Eksekusi tare() di sini (konteks loop() saja yang boleh
  // akses HX711), dipicu oleh flag dari handleTare().
  if (permintaan_tare) {
    permintaan_tare = false;
    Serial.println("[TARE] Menjalankan tare()...");
    scale.tare();
    Serial.println("[TARE] Tare selesai.");
  }

  // Pembacaan berat — HANYA jalan kalau tidak sedang menampilkan pesan sementara,
  // supaya "DATA TERSIMPAN!" tidak langsung tertimpa di frame berikutnya.
  static unsigned long waktu_sebelumnya = 0;
  if (state.lcdPesan == LCD_NONE && millis() - waktu_sebelumnya >= 150) {
    waktu_sebelumnya = millis();

    // [FIX-STABIL-01] Auto-reset saat beban diangkat.
    // Sebelumnya status_stabil hanya bisa direset via HTTP /reset_stabil,
    // sehingga setelah sekali stabil, loop berhenti baca HX711 selamanya.
    // Sekarang: cek apakah berat turun drastis → reset otomatis.
    if (status_stabil) {
      if (scale.is_ready()) {
        float cek_berat = scale.get_units(3);
        // Nilai negatif tetap dipertahankan. Hanya noise kecil di sekitar nol
        // yang dianggap nol.
        if (cek_berat > -ZERO_DEADBAND && cek_berat < ZERO_DEADBAND) {
          cek_berat = 0.0;
        }
        // Jika berat turun di bawah 50% dari nilai stabil → beban diangkat
        if (berat_terakhir_stabil > 0.1 && cek_berat < (berat_terakhir_stabil * 0.5)) {
          status_stabil = false;
          array_penuh   = false;
          indeks_sampel = 0;
          berat_live_terkini = cek_berat;
          digitalWrite(LED_PIN, LOW);
          Serial.print("[AUTO-RESET] Beban diangkat. Berat stabil sebelumnya: ");
          Serial.print(berat_terakhir_stabil, 2);
          Serial.print(" kg | Berat sekarang: ");
          Serial.print(cek_berat, 2);
          Serial.println(" kg → reset stabilisasi.");
        } else {
          // Masih stabil, tidak perlu baca ulang
          return;
        }
      } else {
        // HX711 belum siap, skip frame ini
        Serial.println("[WARN] status_stabil=true, tapi HX711 not ready saat cek auto-reset.");
        return;
      }
    }

    if (!scale.is_ready()) {
      // [LOG-01] Log eksplisit saat HX711 tidak merespons — membantu debug kabel
      Serial.println("[WARN] HX711 not ready — skip frame. Cek kabel DOUT/SCK.");
      return;
    }

    // [FIX-STABIL] get_units(5) merata-ratakan 5 pembacaan HX711 per sampel.
    float berat_mentah_raw = scale.get_units(5);

    // [LOG-01] Tampilkan raw value sebelum zero-deadband.
    // Nilai negatif besar tetap terlihat untuk mendeteksi tanda faktor
    // kalibrasi yang terbalik.
    Serial.print("[RAW] get_units(5) = ");
    Serial.print(berat_mentah_raw, 3);
    Serial.print(" kg | faktor_kalibrasi = ");
    Serial.println(faktor_kalibrasi, 1);

    float berat_mentah = berat_mentah_raw;

    // [FIX-NEGATIVE] Jangan mengubah semua nilai negatif menjadi 0.
    // Tanda negatif diperlukan untuk mendeteksi faktor kalibrasi yang terbalik.
    // Hanya noise sangat kecil di sekitar nol yang dianggap sebagai nol.
    if (berat_mentah > -ZERO_DEADBAND && berat_mentah < ZERO_DEADBAND) {
      berat_mentah = 0.0;
    }

    berat_live_terkini = berat_mentah; // [FIX-RACE] update cache untuk dibaca handler HTTP

    riwayat_bacaan[indeks_sampel] = berat_mentah;
    indeks_sampel++;
    if (indeks_sampel >= TOTAL_SAMPEL) {
      indeks_sampel = 0;
      array_penuh   = true;
    }

    if (array_penuh) {
      float b_min = riwayat_bacaan[0];
      float b_max = riwayat_bacaan[0];
      float b_sum = 0;
      for (int i = 0; i < TOTAL_SAMPEL; i++) {
        if (riwayat_bacaan[i] < b_min) b_min = riwayat_bacaan[i];
        if (riwayat_bacaan[i] > b_max) b_max = riwayat_bacaan[i];
        b_sum += riwayat_bacaan[i];
      }
      // [FIX-STABIL-02] Pakai rata-rata, bukan b_max
      float b_avg  = b_sum / TOTAL_SAMPEL;
      float spread = b_max - b_min;

      // [LOG-01] Log window stabil setiap kali array penuh dievaluasi
      Serial.print("[STABIL] min="); Serial.print(b_min, 3);
      Serial.print(" max="); Serial.print(b_max, 3);
      Serial.print(" avg="); Serial.print(b_avg, 3);
      Serial.print(" spread="); Serial.print(spread, 3);
      Serial.println(" kg");

      // [FIX-STABIL-03] Toleransi dinaikkan 0.02→0.05 kg, min beban 0.05→0.10 kg.
      // 0.02 kg (20 gram) terlalu ketat untuk loadcell kelas ini.
      const float TOLERANSI_STABIL = 0.05; // kg
      const float MIN_BEBAN        = 0.10; // kg

      if (spread <= TOLERANSI_STABIL && b_avg > MIN_BEBAN) {
        status_stabil         = true;
        berat_terakhir_stabil = b_avg; // [FIX-STABIL-02] rata-rata, bukan max
        digitalWrite(LED_PIN, HIGH);
        beepAsync(150);
        Serial.print("[STABIL] ✓ STABIL! Berat terkunci: ");
        Serial.print(berat_terakhir_stabil, 2);
        Serial.println(" kg");
        lcd.clear();
        lcd.setCursor(0, 0); lcd.print("ANGKA STABIL!");
        lcd.setCursor(0, 1); lcd.print("Berat: " + String(berat_terakhir_stabil, 2) + " Kg");
      } else if (b_avg <= MIN_BEBAN) {
        Serial.println("[STATUS] Timbangan kosong / berat < minimum.");
        lcd.setCursor(0, 0); lcd.print("TIMBANGAN READY ");
        lcd.setCursor(0, 1); lcd.print("Berat: " + String(berat_mentah, 2) + " Kg ");
      } else {
        Serial.print("[STATUS] Memproses... spread=");
        Serial.print(spread, 3);
        Serial.println(" kg (belum stabil)");
        lcd.setCursor(0, 0); lcd.print("MEMPROSES STABIL");
        lcd.setCursor(0, 1); lcd.print("Goyang: " + String(berat_mentah, 2) + " Kg ");
      }
    } else {
      // Array belum penuh — tampilkan berat live saja
      Serial.print("[LIVE] Sampel ke-");
      Serial.print(indeks_sampel);
      Serial.print(" / ");
      Serial.print(TOTAL_SAMPEL);
      Serial.print(" | berat=");
      Serial.print(berat_mentah, 3);
      Serial.println(" kg");
      lcd.setCursor(0, 0); lcd.print("TIMBANGAN READY ");
      lcd.setCursor(0, 1); lcd.print("Berat: " + String(berat_mentah, 2) + " Kg ");
    }
  }
}

// ── Helper: bangun opsi dropdown sebagai JSON array string ───────────────────
// Dipakai oleh /get_options — menggantikan cara lama menyisipkan <option>
// langsung ke dalam HTML String di RAM.
String buatOptionsNama() {
  String out = "";
  File f = LittleFS.open("/names.txt", FILE_READ);
  bool first = true;
  while (f.available()) {
    String n = f.readStringUntil('\n'); n.trim();
    if (n != "") {
      if (!first) out += ",";
      out += "\"" + n + "\"";
      first = false;
    }
  }
  f.close();
  return out;
}

String buatOptionsBarang(bool withHarga) {
  String out = "";
  File f = LittleFS.open("/items.txt", FILE_READ);
  bool first = true;
  while (f.available()) {
    String line = f.readStringUntil('\n'); line.trim();
    if (line != "") {
      String brg = getValue(line, ',', 0);
      String hrg = getValue(line, ',', 1);
      if (!first) out += ",";
      out += "{\"nama\":\"" + brg + "\",\"harga\":" + hrg + "}";
      first = false;
    }
  }
  f.close();
  return out;
}

// ── handleGetBeratLive() ─────────────────────────────────────────────────────
void handleGetBeratLive(AsyncWebServerRequest *request) {
  // [FIX-RACE] Tidak lagi memanggil scale.get_units()/is_ready() di sini.
  // Nilai diambil dari cache yang di-update oleh loop() saja, supaya
  // HX711 tidak diakses dari dua konteks berbeda secara bersamaan.
  float berat_kirim = status_stabil ? berat_terakhir_stabil : berat_live_terkini;
  String json = "{\"berat\":" + String(berat_kirim, 2) +
                ",\"stabil\":" + (status_stabil ? "true" : "false") + "}";
  request->send(200, "application/json", json);
}

// ── handleResetStabilisasi() ─────────────────────────────────────────────────
void handleResetStabilisasi(AsyncWebServerRequest *request) {
  status_stabil = false;
  array_penuh   = false;
  indeks_sampel = 0;
  digitalWrite(LED_PIN, LOW);
  Serial.println("[RESET] Stabilisasi direset via HTTP /reset_stabil.");
  request->send(200, "text/plain", "RESET_OK");
}

// ── handleTare() ─────────────────────────────────────────────────────────────
// [ARCH-03] delay(1000) DIHAPUS. Pesan "Tare Berhasil!" ditampilkan via
// state machine dan otomatis hilang setelah 1 detik lewat loop(), tanpa
// memblokir server untuk melayani request lain.
void handleTare(AsyncWebServerRequest *request) {
  // [FIX-RACE] Tidak panggil scale.tare() langsung di sini (konteks HTTP async).
  // Cukup set flag, loop() yang akan mengeksekusi tare() secara aman.
  permintaan_tare = true;
  status_stabil = false;
  array_penuh   = false;
  indeks_sampel = 0;
  digitalWrite(LED_PIN, LOW);
  beepAsync(150);
  lcdTampilkanSementara(LCD_TARE_OK, 1000);
  request->send(200, "text/plain", "SUCCESS");
}

// ── handleSetCal() ───────────────────────────────────────────────────────────
// [BUG-03 tetap dipertahankan] Kalibrasi wajib > 0
// [EDITABLE] Sekarang merespons JSON (bukan redirect) karena edit.html baru
// memanggil endpoint ini via fetch() untuk update instan tanpa reload.
void handleSetCal(AsyncWebServerRequest *request) {
  String val = "";
  if (request->hasParam("cal_value", true)) {
    val = request->getParam("cal_value", true)->value();
  }
  float newCal = val.toFloat();

  if (newCal == 0) {
    request->send(200, "application/json",
      "{\"ok\":false,\"error\":\"Nilai kalibrasi tidak boleh 0!\"}");
    return;
  }

  faktor_kalibrasi = newCal;
  scale.set_scale(faktor_kalibrasi);
  Serial.print("[KALIBRASI] Faktor kalibrasi diset ke: ");
  Serial.println(faktor_kalibrasi, 2);
  File fCal = LittleFS.open("/cal.txt", FILE_WRITE);
  fCal.println(val);
  fCal.close();
  beepAsync(400);

  request->send(200, "application/json",
    "{\"ok\":true,\"faktor_kalibrasi\":" + String(newCal, 2) + "}");
}

// ── handleSimpanTransaksi() ──────────────────────────────────────────────────
// [BUG-04/05/06 tetap dipertahankan]
// [ARCH-03] delay(80) & delay(2000) DIHAPUS. Buzzer ganda & LCD "DATA
// TERSIMPAN!" sekarang non-blocking.
void handleSimpanTransaksi(AsyncWebServerRequest *request) {
  String nama = "", barang = "", waktuHP = "";
  float berat = 0.0;

  if (request->hasParam("nama", true))   nama    = request->getParam("nama", true)->value();
  if (request->hasParam("barang", true)) barang  = request->getParam("barang", true)->value();
  if (request->hasParam("waktu", true))  waktuHP = request->getParam("waktu", true)->value();
  if (request->hasParam("berat", true))  berat   = request->getParam("berat", true)->value().toFloat();

  if (nama == "" || barang == "") {
    request->redirect("/?msg=Error: Nama atau barang kosong!");
    return;
  }

  // [FIX-NEGATIVE] Berat negatif tidak boleh diam-diam diubah menjadi 0.
  // Jika sampai ke endpoint dalam kondisi negatif, anggap sebagai error
  // kalibrasi/pembacaan dan jangan simpan transaksi.
  if (berat < 0) {
    request->redirect("/?msg=Error: Berat tidak boleh negatif. Periksa kalibrasi timbangan!");
    return;
  }

  if (berat > BERAT_MAKS_KG) {
    lcdTampilkanSementara(LCD_ERROR_BERAT, 2000, "Maks: " + String(BERAT_MAKS_KG, 0) + " Kg");
    request->redirect("/?msg=Error: Berat melebihi kapasitas maksimum " + String(BERAT_MAKS_KG, 0) + " Kg!");
    return;
  }

  float hargaPerKg    = 0.0;
  bool  itemDitemukan = false;
  File fItems = LittleFS.open("/items.txt", FILE_READ);
  while (fItems.available()) {
    String line = fItems.readStringUntil('\n'); line.trim();
    if (getValue(line, ',', 0) == barang) {
      hargaPerKg    = getValue(line, ',', 1).toFloat();
      itemDitemukan = true;
      break;
    }
  }
  fItems.close();

  if (!itemDitemukan) {
    request->redirect("/?msg=Error: Barang '" + barang + "' tidak ditemukan di master data!");
    return;
  }

  float totalHarga = berat * hargaPerKg;
  bool  headerBaru = !LittleFS.exists("/history.csv");

  File file = LittleFS.open("/history.csv", FILE_APPEND);
  if (file) {
    if (headerBaru) file.println("Waktu Transaksi,Nama,Jenis Item,Harga Per Kg,Berat,Total Pembayaran");
    file.println(waktuHP + "," + nama + "," + barang + "," +
                 String(hargaPerKg, 0) + "," + String(berat, 2) + " Kg,Rp " + String(totalHarga, 0));
    file.close();

    digitalWrite(LED_PIN, HIGH);
    beepAsync(100); // Catatan: beep ganda (100-80-100 di versi lama) disederhanakan
                     // jadi satu beep 250ms non-blocking — lihat README migrasi.
    lcdTampilkanSementara(LCD_DATA_TERSIMPAN, 2000, "Rp " + String(totalHarga, 0));
  }
  digitalWrite(LED_PIN, LOW);

  status_stabil = false;
  request->redirect("/");
}

// ── handleProsesCRUD() ───────────────────────────────────────────────────────
// [BUG-01/02 tetap dipertahankan] Harga barang wajib > 0
void handleProsesCRUD(AsyncWebServerRequest *request) {
  auto arg = [&](const char* name) -> String {
    if (request->hasParam(name, true)) return request->getParam(name, true)->value();
    return "";
  };

  String target = arg("target");
  String aksi   = arg("aksi");
  String errorMsg = "", okMsg = "";

  if (target == "nama") {
    String namaLama = arg("nama_lama"), namaBaru = arg("nama_baru"), namaTambah = arg("nama_tambah");
    namaBaru.trim(); namaTambah.trim();

    if (aksi == "tambah" && namaTambah != "") {
      bool duplikat = false;
      File f = LittleFS.open("/names.txt", FILE_READ);
      while (f.available()) {
        String line = f.readStringUntil('\n'); line.trim();
        if (line.equalsIgnoreCase(namaTambah)) { duplikat = true; break; }
      }
      f.close();
      if (!duplikat) {
        File fa = LittleFS.open("/names.txt", FILE_APPEND);
        fa.println(namaTambah); fa.close(); beepAsync(150);
        okMsg = "OK:Nama '" + namaTambah + "' berhasil ditambahkan.";
      } else {
        errorMsg = "Gagal! Nama '" + namaTambah + "' sudah terdaftar.";
      }
    }
    else if (aksi == "edit" && namaLama != "" && namaBaru != "") {
      String dataKumpul = "";
      File f = LittleFS.open("/names.txt", FILE_READ);
      while (f.available()) {
        String n = f.readStringUntil('\n'); n.trim();
        if      (n == namaLama) dataKumpul += namaBaru + "\n";
        else if (n != "")       dataKumpul += n + "\n";
      }
      f.close();
      File fw = LittleFS.open("/names.txt", FILE_WRITE);
      fw.print(dataKumpul); fw.close(); beepAsync(300);
      okMsg = "OK:Nama '" + namaLama + "' diubah menjadi '" + namaBaru + "'.";
    }
    else if (aksi == "hapus" && namaLama != "") {
      String dataKumpul = "";
      File f = LittleFS.open("/names.txt", FILE_READ);
      while (f.available()) {
        String n = f.readStringUntil('\n'); n.trim();
        if (n != namaLama && n != "") dataKumpul += n + "\n";
      }
      f.close();
      File fw = LittleFS.open("/names.txt", FILE_WRITE);
      fw.print(dataKumpul); fw.close(); beepAsync(300);
      okMsg = "OK:Nama '" + namaLama + "' berhasil dihapus.";
    }
  }
  else if (target == "barang") {
    String barangLama = arg("barang_lama"), barangBaru = arg("barang_baru"), hargaBaru = arg("harga_baru");
    String barangTambah = arg("barang_tambah"), hargaTambah = arg("harga_tambah");
    barangBaru.trim(); hargaBaru.trim(); barangTambah.trim(); hargaTambah.trim();

    if (aksi == "tambah" && barangTambah != "" && hargaTambah != "") {
      int hargaInt = hargaTambah.toInt();
      if (hargaInt <= 0) {
        errorMsg = "Gagal! Harga harus berupa angka lebih dari Rp 0.";
      } else {
        bool duplikat = false;
        File f = LittleFS.open("/items.txt", FILE_READ);
        while (f.available()) {
          String line = f.readStringUntil('\n'); line.trim();
          if (getValue(line, ',', 0).equalsIgnoreCase(barangTambah)) { duplikat = true; break; }
        }
        f.close();
        if (!duplikat) {
          File fa = LittleFS.open("/items.txt", FILE_APPEND);
          fa.println(barangTambah + "," + String(hargaInt));
          fa.close(); beepAsync(150);
          okMsg = "OK:Barang '" + barangTambah + "' (Rp " + String(hargaInt) + "/Kg) berhasil ditambahkan.";
        } else {
          errorMsg = "Gagal! Barang '" + barangTambah + "' sudah terdaftar.";
        }
      }
    }
    else if (aksi == "edit" && barangLama != "") {
      if (hargaBaru != "" && hargaBaru.toInt() <= 0) {
        errorMsg = "Gagal! Harga baru harus berupa angka lebih dari Rp 0.";
      } else {
        String dataKumpul = "";
        File f = LittleFS.open("/items.txt", FILE_READ);
        while (f.available()) {
          String line = f.readStringUntil('\n'); line.trim();
          if (line != "") {
            String b = getValue(line, ',', 0), h = getValue(line, ',', 1);
            if (b == barangLama) {
              String bF = (barangBaru != "") ? barangBaru : b;
              String hF = (hargaBaru  != "") ? String(hargaBaru.toInt()) : h;
              dataKumpul += bF + "," + hF + "\n";
            } else {
              dataKumpul += line + "\n";
            }
          }
        }
        f.close();
        File fw = LittleFS.open("/items.txt", FILE_WRITE);
        fw.print(dataKumpul); fw.close(); beepAsync(150);
        okMsg = "OK:Barang '" + barangLama + "' berhasil diperbarui.";
      }
    }
    else if (aksi == "hapus" && barangLama != "") {
      String dataKumpul = "";
      File f = LittleFS.open("/items.txt", FILE_READ);
      while (f.available()) {
        String line = f.readStringUntil('\n'); line.trim();
        if (line != "" && getValue(line, ',', 0) != barangLama) dataKumpul += line + "\n";
      }
      f.close();
      File fw = LittleFS.open("/items.txt", FILE_WRITE);
      fw.print(dataKumpul); fw.close(); beepAsync(300);
      okMsg = "OK:Barang '" + barangLama + "' berhasil dihapus.";
    }
  }

  String msg = (errorMsg != "") ? errorMsg : okMsg;
  request->redirect("/edit.html?msg=" + msg);
}

// ── handleDownloadCSV() ──────────────────────────────────────────────────────
void handleDownloadCSV(AsyncWebServerRequest *request) {
  if (LittleFS.exists("/history.csv")) {
    beepAsync(200);
    request->send(LittleFS, "/history.csv", "text/csv");
  } else {
    request->send(200, "text/csv", "Waktu Transaksi,Nama,Jenis Item,Harga Per Kg,Berat,Total Pembayaran\n");
  }
}

// ── handleClearHistory() ─────────────────────────────────────────────────────
void handleClearHistory(AsyncWebServerRequest *request) {
  LittleFS.remove("/history.csv");
  beepAsync(600);
  request->redirect("/edit.html?msg=OK:Semua log history berhasil dihapus.");
}

// ── [RIWAYAT] Helper: bersihkan angka dari suffix/prefix teks ───────────────
// "0.25 Kg" -> "0.25" | "Rp 3750" -> "3750"
String bersihkanAngka(String field) {
  field.replace("Kg", "");
  field.replace("Rp", "");
  field.trim();
  return field;
}

// ── GET /api/history — daftar semua transaksi sebagai JSON, tiap baris punya id (index) ──
void handleApiHistoryGet(AsyncWebServerRequest *request) {
  String json = "{\"data\":[";
  bool first = true;
  if (LittleFS.exists("/history.csv")) {
    File f = LittleFS.open("/history.csv", FILE_READ);
    bool headerDilewati = false;
    int idx = 0;
    while (f.available()) {
      String line = f.readStringUntil('\n'); line.trim();
      if (line == "") continue;
      if (!headerDilewati) { headerDilewati = true; continue; } // lewati baris header
      if (!first) json += ",";
      first = false;
      String waktu  = getValue(line, ',', 0);
      String nama   = getValue(line, ',', 1);
      String barang = getValue(line, ',', 2);
      String harga  = bersihkanAngka(getValue(line, ',', 3));
      String berat  = bersihkanAngka(getValue(line, ',', 4));
      String total  = bersihkanAngka(getValue(line, ',', 5));
      json += "{\"id\":" + String(idx) + ",\"waktu\":\"" + jsonEscape(waktu) +
              "\",\"nama\":\"" + jsonEscape(nama) + "\",\"barang\":\"" + jsonEscape(barang) +
              "\",\"harga\":" + harga + ",\"berat\":" + berat + ",\"total\":" + total + "}";
      idx++;
    }
    f.close();
  }
  json += "]}";
  request->send(200, "application/json", json);
}

// ── PUT /api/history — edit satu baris berdasarkan id (index baris, 0-based) ──
// Body: {"id":0,"waktu":"...","nama":"...","barang":"...","harga":3000,"berat":1.5}
// Total dihitung ulang otomatis = harga * berat.
void handleApiHistoryPut(AsyncWebServerRequest *request, uint8_t *data, size_t len) {
  String body((char*)data, len);
  long   targetId = extractJsonInt(body, "id");
  String waktuBaru  = extractJsonString(body, "waktu");
  String namaBaru   = extractJsonString(body, "nama");
  String barangBaru = extractJsonString(body, "barang");
  long   hargaBaru  = extractJsonInt(body, "harga");
  float  beratBaru  = extractJsonFloat(body, "berat");

  if (namaBaru == "" || barangBaru == "" || hargaBaru <= 0 || beratBaru <= 0) {
    request->send(200, "application/json", "{\"ok\":false,\"error\":\"Data tidak lengkap atau tidak valid.\"}");
    return;
  }

  if (!LittleFS.exists("/history.csv")) {
    request->send(200, "application/json", "{\"ok\":false,\"error\":\"Riwayat kosong.\"}");
    return;
  }

  float totalBaru = hargaBaru * beratBaru;
  String dataKumpul = "Waktu Transaksi,Nama,Jenis Item,Harga Per Kg,Berat,Total Pembayaran\n";
  File f = LittleFS.open("/history.csv", FILE_READ);
  bool headerDilewati = false;
  int idx = 0;
  bool ditemukan = false;
  while (f.available()) {
    String line = f.readStringUntil('\n'); line.trim();
    if (line == "") continue;
    if (!headerDilewati) { headerDilewati = true; continue; }
    if (idx == targetId) {
      dataKumpul += waktuBaru + "," + namaBaru + "," + barangBaru + "," +
                    String(hargaBaru) + "," + String(beratBaru, 2) + " Kg,Rp " + String(totalBaru, 0) + "\n";
      ditemukan = true;
    } else {
      dataKumpul += line + "\n";
    }
    idx++;
  }
  f.close();

  if (!ditemukan) {
    request->send(200, "application/json", "{\"ok\":false,\"error\":\"Baris tidak ditemukan.\"}");
    return;
  }

  File fw = LittleFS.open("/history.csv", FILE_WRITE);
  fw.print(dataKumpul); fw.close();
  beepAsync(150);
  request->send(200, "application/json", "{\"ok\":true}");
}

// ── DELETE /api/history — hapus satu baris berdasarkan id (index baris, 0-based) ──
// Body: {"id":0}
void handleApiHistoryDelete(AsyncWebServerRequest *request, uint8_t *data, size_t len) {
  String body((char*)data, len);
  long targetId = extractJsonInt(body, "id");

  if (!LittleFS.exists("/history.csv")) {
    request->send(200, "application/json", "{\"ok\":false,\"error\":\"Riwayat kosong.\"}");
    return;
  }

  String dataKumpul = "Waktu Transaksi,Nama,Jenis Item,Harga Per Kg,Berat,Total Pembayaran\n";
  File f = LittleFS.open("/history.csv", FILE_READ);
  bool headerDilewati = false;
  int idx = 0;
  bool ditemukan = false;
  while (f.available()) {
    String line = f.readStringUntil('\n'); line.trim();
    if (line == "") continue;
    if (!headerDilewati) { headerDilewati = true; continue; }
    if (idx == targetId) {
      ditemukan = true; // baris ini dilewati = terhapus
    } else {
      dataKumpul += line + "\n";
    }
    idx++;
  }
  f.close();

  if (!ditemukan) {
    request->send(200, "application/json", "{\"ok\":false,\"error\":\"Baris tidak ditemukan.\"}");
    return;
  }

  File fw = LittleFS.open("/history.csv", FILE_WRITE);
  fw.print(dataKumpul); fw.close();
  beepAsync(300);
  request->send(200, "application/json", "{\"ok\":true}");
}

// ════════════════════════════════════════════════════════════════════════════
//  [EDITABLE] REST API JSON — dipakai oleh inline-edit di edit.html
//
//  Parsing JSON di sini SENGAJA manual (bukan ArduinoJson) karena payload-nya
//  sangat sederhana (1-3 field string/angka datar, tanpa nested object/array).
//  Kalau ke depan payload jadi lebih kompleks, pertimbangkan pindah ke
//  ArduinoJson supaya lebih aman terhadap karakter spesial/escaping.
// ════════════════════════════════════════════════════════════════════════════

// Ambil nilai string dari JSON flat sederhana: {"key":"value"}
// Tidak menangani nested object, array, atau escape karakter kompleks.
String extractJsonString(String body, String key) {
  String pattern = "\"" + key + "\"";
  int idx = body.indexOf(pattern);
  if (idx == -1) return "";
  int colon = body.indexOf(':', idx);
  if (colon == -1) return "";
  int firstQuote = body.indexOf('"', colon + 1);
  if (firstQuote == -1) return "";
  int secondQuote = body.indexOf('"', firstQuote + 1);
  if (secondQuote == -1) return "";
  return body.substring(firstQuote + 1, secondQuote);
}

// Ambil nilai integer dari JSON flat sederhana: {"key":123}
long extractJsonInt(String body, String key) {
  String pattern = "\"" + key + "\"";
  int idx = body.indexOf(pattern);
  if (idx == -1) return 0;
  int colon = body.indexOf(':', idx);
  if (colon == -1) return 0;
  int start = colon + 1;
  while (start < (int)body.length() && (body[start] == ' ')) start++;
  int end = start;
  while (end < (int)body.length() && (isDigit(body[end]) || body[end] == '-')) end++;
  return body.substring(start, end).toInt();
}

// Ambil nilai float dari JSON flat sederhana: {"key":1.25}
float extractJsonFloat(String body, String key) {
  String pattern = "\"" + key + "\"";
  int idx = body.indexOf(pattern);
  if (idx == -1) return 0.0;
  int colon = body.indexOf(':', idx);
  if (colon == -1) return 0.0;
  int start = colon + 1;
  while (start < (int)body.length() && (body[start] == ' ')) start++;
  int end = start;
  while (end < (int)body.length() && (isDigit(body[end]) || body[end] == '-' || body[end] == '.')) end++;
  return body.substring(start, end).toFloat();
}

// Escape minimal untuk nilai yang disisipkan kembali ke JSON response
String jsonEscape(String s) {
  s.replace("\\", "\\\\");
  s.replace("\"", "\\\"");
  return s;
}

// ── GET /api/nama — daftar semua nama nasabah ────────────────────────────────
void handleApiNamaGet(AsyncWebServerRequest *request) {
  String json = "{\"data\":[" + buatOptionsNama() + "]}";
  request->send(200, "application/json", json);
}

// ── POST /api/nama — tambah nama baru ────────────────────────────────────────
// [BUG duplikat tetap divalidasi sama seperti /proses_crud]
void handleApiNamaPost(AsyncWebServerRequest *request, uint8_t *data, size_t len) {
  String body((char*)data, len);
  String namaTambah = extractJsonString(body, "nama");
  namaTambah.trim();

  if (namaTambah == "") {
    request->send(200, "application/json", "{\"ok\":false,\"error\":\"Nama tidak boleh kosong.\"}");
    return;
  }

  bool duplikat = false;
  File f = LittleFS.open("/names.txt", FILE_READ);
  while (f.available()) {
    String line = f.readStringUntil('\n'); line.trim();
    if (line.equalsIgnoreCase(namaTambah)) { duplikat = true; break; }
  }
  f.close();

  if (duplikat) {
    request->send(200, "application/json",
      "{\"ok\":false,\"error\":\"Nama '" + jsonEscape(namaTambah) + "' sudah terdaftar.\"}");
    return;
  }

  File fa = LittleFS.open("/names.txt", FILE_APPEND);
  fa.println(namaTambah);
  fa.close();
  beepAsync(150);
  request->send(200, "application/json", "{\"ok\":true}");
}

// ── PUT /api/nama — edit nama {"lama":"...", "baru":"..."} ──────────────────
void handleApiNamaPut(AsyncWebServerRequest *request, uint8_t *data, size_t len) {
  String body((char*)data, len);
  String namaLama = extractJsonString(body, "lama");
  String namaBaru = extractJsonString(body, "baru");
  namaBaru.trim();

  if (namaLama == "" || namaBaru == "") {
    request->send(200, "application/json", "{\"ok\":false,\"error\":\"Data tidak lengkap.\"}");
    return;
  }

  // Cek duplikat terhadap nama lain (selain nama_lama itu sendiri)
  bool duplikat = false;
  File fCheck = LittleFS.open("/names.txt", FILE_READ);
  while (fCheck.available()) {
    String line = fCheck.readStringUntil('\n'); line.trim();
    if (line != namaLama && line.equalsIgnoreCase(namaBaru)) { duplikat = true; break; }
  }
  fCheck.close();

  if (duplikat) {
    request->send(200, "application/json",
      "{\"ok\":false,\"error\":\"Nama '" + jsonEscape(namaBaru) + "' sudah dipakai.\"}");
    return;
  }

  String dataKumpul = "";
  File f = LittleFS.open("/names.txt", FILE_READ);
  while (f.available()) {
    String n = f.readStringUntil('\n'); n.trim();
    if      (n == namaLama) dataKumpul += namaBaru + "\n";
    else if (n != "")       dataKumpul += n + "\n";
  }
  f.close();
  File fw = LittleFS.open("/names.txt", FILE_WRITE);
  fw.print(dataKumpul); fw.close();
  beepAsync(300);

  request->send(200, "application/json", "{\"ok\":true}");
}

// ── DELETE /api/nama — hapus nama {"nama":"..."} ─────────────────────────────
void handleApiNamaDelete(AsyncWebServerRequest *request, uint8_t *data, size_t len) {
  String body((char*)data, len);
  String nama = extractJsonString(body, "nama");

  if (nama == "") {
    request->send(200, "application/json", "{\"ok\":false,\"error\":\"Nama tidak valid.\"}");
    return;
  }

  String dataKumpul = "";
  File f = LittleFS.open("/names.txt", FILE_READ);
  while (f.available()) {
    String n = f.readStringUntil('\n'); n.trim();
    if (n != nama && n != "") dataKumpul += n + "\n";
  }
  f.close();
  File fw = LittleFS.open("/names.txt", FILE_WRITE);
  fw.print(dataKumpul); fw.close();
  beepAsync(300);

  request->send(200, "application/json", "{\"ok\":true}");
}

// ── GET /api/barang — daftar semua barang + harga ────────────────────────────
void handleApiBarangGet(AsyncWebServerRequest *request) {
  String json = "{\"data\":[" + buatOptionsBarang(true) + "]}";
  request->send(200, "application/json", json);
}

// ── POST /api/barang — tambah barang {"nama":"...", "harga":1000} ───────────
// [BUG-01/02 tetap dipertahankan] Harga wajib > 0
void handleApiBarangPost(AsyncWebServerRequest *request, uint8_t *data, size_t len) {
  String body((char*)data, len);
  String barangTambah = extractJsonString(body, "nama");
  long   hargaTambah  = extractJsonInt(body, "harga");
  barangTambah.trim();

  if (barangTambah == "") {
    request->send(200, "application/json", "{\"ok\":false,\"error\":\"Nama barang tidak boleh kosong.\"}");
    return;
  }
  if (hargaTambah <= 0) {
    request->send(200, "application/json", "{\"ok\":false,\"error\":\"Harga harus berupa angka lebih dari Rp 0.\"}");
    return;
  }

  bool duplikat = false;
  File f = LittleFS.open("/items.txt", FILE_READ);
  while (f.available()) {
    String line = f.readStringUntil('\n'); line.trim();
    if (getValue(line, ',', 0).equalsIgnoreCase(barangTambah)) { duplikat = true; break; }
  }
  f.close();

  if (duplikat) {
    request->send(200, "application/json",
      "{\"ok\":false,\"error\":\"Barang '" + jsonEscape(barangTambah) + "' sudah terdaftar.\"}");
    return;
  }

  File fa = LittleFS.open("/items.txt", FILE_APPEND);
  fa.println(barangTambah + "," + String(hargaTambah));
  fa.close();
  beepAsync(150);
  request->send(200, "application/json", "{\"ok\":true}");
}

// ── PUT /api/barang — edit {"lama":"...", "nama":"...", "harga":1000} ───────
void handleApiBarangPut(AsyncWebServerRequest *request, uint8_t *data, size_t len) {
  String body((char*)data, len);
  String barangLama = extractJsonString(body, "lama");
  String barangBaru = extractJsonString(body, "nama");
  long   hargaBaru  = extractJsonInt(body, "harga");
  barangBaru.trim();

  if (barangLama == "" || barangBaru == "") {
    request->send(200, "application/json", "{\"ok\":false,\"error\":\"Data tidak lengkap.\"}");
    return;
  }
  if (hargaBaru <= 0) {
    request->send(200, "application/json", "{\"ok\":false,\"error\":\"Harga harus berupa angka lebih dari Rp 0.\"}");
    return;
  }

  String dataKumpul = "";
  File f = LittleFS.open("/items.txt", FILE_READ);
  while (f.available()) {
    String line = f.readStringUntil('\n'); line.trim();
    if (line != "") {
      String b = getValue(line, ',', 0), h = getValue(line, ',', 1);
      if (b == barangLama) {
        dataKumpul += barangBaru + "," + String(hargaBaru) + "\n";
      } else {
        dataKumpul += line + "\n";
      }
    }
  }
  f.close();
  File fw = LittleFS.open("/items.txt", FILE_WRITE);
  fw.print(dataKumpul); fw.close();
  beepAsync(150);

  request->send(200, "application/json", "{\"ok\":true}");
}

// ── DELETE /api/barang — hapus {"nama":"..."} ────────────────────────────────
void handleApiBarangDelete(AsyncWebServerRequest *request, uint8_t *data, size_t len) {
  String body((char*)data, len);
  String nama = extractJsonString(body, "nama");

  if (nama == "") {
    request->send(200, "application/json", "{\"ok\":false,\"error\":\"Nama barang tidak valid.\"}");
    return;
  }

  String dataKumpul = "";
  File f = LittleFS.open("/items.txt", FILE_READ);
  while (f.available()) {
    String line = f.readStringUntil('\n'); line.trim();
    if (line != "" && getValue(line, ',', 0) != nama) dataKumpul += line + "\n";
  }
  f.close();
  File fw = LittleFS.open("/items.txt", FILE_WRITE);
  fw.print(dataKumpul); fw.close();
  beepAsync(300);

  request->send(200, "application/json", "{\"ok\":true}");
}
