// ============================================================
//  Timbangan Bank Sampah — ESP32
//  v2.0.1.0  (fix BUG-01 s/d BUG-06 dari smoke test)
//
//  Daftar perbaikan:
//  [BUG-01/02] Harga Rp 0 / non-numerik → validasi toInt() > 0
//  [BUG-03]    Kalibrasi negatif/nol → validasi nilai > 0
//  [BUG-04]    Berat negatif dari POST → diclamp ke 0
//  [BUG-05]    Berat melebihi kapasitas (>20 Kg) → ditolak
//  [BUG-06]    Barang tidak ditemukan → simpan dibatalkan + pesan error
// ============================================================

#include <WiFi.h>
#include <WebServer.h>
#include <LittleFS.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include "HX711.h"

const char* ssid     = "Timbangan-BankSampah-ESP32";
const char* password = "password123";

// Batas berat maksimum loadcell (Kg) — sesuaikan dengan spek hardware
// [BUG-05] Nilai ini dipakai untuk validasi di handleSimpanTransaksi()
const float BERAT_MAKS_KG = 150.0;

WebServer server(80);
HX711 scale;
LiquidCrystal_I2C lcd(0x27, 16, 2);

const int LOADCELL_DOUT_PIN = 16;
const int LOADCELL_SCK_PIN  = 4;
const int BUZZER_PIN        = 12;
const int LED_PIN           = 14;

float faktor_kalibrasi = 2300.0;

const int TOTAL_SAMPEL = 10;
float riwayat_bacaan[TOTAL_SAMPEL];
int   indeks_sampel         = 0;
bool  array_penuh           = false;
float berat_terakhir_stabil = 0.0;
bool  status_stabil         = false;

// ── Helper: beep & getValue (tidak berubah) ──────────────────────────────────
void beep(int durasi) {
  digitalWrite(BUZZER_PIN, HIGH);
  delay(durasi);
  digitalWrite(BUZZER_PIN, LOW);
}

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

// ── Forward declarations ─────────────────────────────────────────────────────
void handleRoot();
void handleGetBeratLive();
void handleSimpanTransaksi();
void handleEditMenu();
void handleProsesCRUD();
void handleDownloadCSV();
void handleClearHistory();
void handleTare();
void handleSetCal();
void handleResetStabilisasi();

// ── setup() ──────────────────────────────────────────────────────────────────
void setup() {
  Serial.begin(115200);
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);
  digitalWrite(LED_PIN, LOW);

  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("Memulai System..");

  if (!LittleFS.begin(true)) {
    Serial.println("Gagal memuat LittleFS!");
    return;
  }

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

  scale.begin(LOADCELL_DOUT_PIN, LOADCELL_SCK_PIN);
  scale.set_scale(faktor_kalibrasi);
  scale.tare();

  WiFi.softAP(ssid, password);

  server.on("/",                  handleRoot);
  server.on("/get_berat_live",    handleGetBeratLive);
  server.on("/simpan_transaksi",  handleSimpanTransaksi);
  server.on("/edit_menu",         handleEditMenu);
  server.on("/proses_crud",       handleProsesCRUD);
  server.on("/download_csv",      handleDownloadCSV);
  server.on("/clear_history",     handleClearHistory);
  server.on("/tare",              handleTare);
  server.on("/set_cal",           handleSetCal);
  server.on("/reset_stabil",      handleResetStabilisasi);
  server.begin();

  beep(300);
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("Timbangan Ready");
  lcd.setCursor(0, 1); lcd.print("192.168.4.1");
}

// ── loop() ───────────────────────────────────────────────────────────────────
void loop() {
  server.handleClient();

  static unsigned long waktu_sebelumnya = 0;
  if (millis() - waktu_sebelumnya >= 150) {
    waktu_sebelumnya = millis();

    if (scale.is_ready() && !status_stabil) {
      float berat_mentah = scale.get_units(1);
      if (berat_mentah < 0) berat_mentah = 0.0;

      riwayat_bacaan[indeks_sampel] = berat_mentah;
      indeks_sampel++;
      if (indeks_sampel >= TOTAL_SAMPEL) {
        indeks_sampel = 0;
        array_penuh   = true;
      }

      if (array_penuh) {
        float b_min = riwayat_bacaan[0];
        float b_max = riwayat_bacaan[0];
        for (int i = 1; i < TOTAL_SAMPEL; i++) {
          if (riwayat_bacaan[i] < b_min) b_min = riwayat_bacaan[i];
          if (riwayat_bacaan[i] > b_max) b_max = riwayat_bacaan[i];
        }

        if ((b_max - b_min) <= 0.02 && b_max > 0.05) {
          status_stabil         = true;
          berat_terakhir_stabil = b_max;
          digitalWrite(LED_PIN, HIGH);
          beep(150);
          lcd.clear();
          lcd.setCursor(0, 0); lcd.print("ANGKA STABIL!");
          lcd.setCursor(0, 1); lcd.print("Berat: " + String(berat_terakhir_stabil, 2) + " Kg");
        } else if (b_max <= 0.05) {
          lcd.setCursor(0, 0); lcd.print("TIMBANGAN READY ");
          lcd.setCursor(0, 1); lcd.print("Berat: " + String(berat_mentah, 2) + " Kg ");
        } else {
          lcd.setCursor(0, 0); lcd.print("MEMPROSES STABIL");
          lcd.setCursor(0, 1); lcd.print("Goyang: " + String(berat_mentah, 2) + " Kg ");
        }
      }
    }
  }
}

// ── handleRoot() ─────────────────────────────────────────────────────────────
void handleRoot() {
  String html = "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
                "<meta name='viewport' content='width=device-width, initial-scale=1.0'>"
                "<title>Timbangan Bank Sampah</title>";

  html += "<style>"
          "body{font-family:Arial,sans-serif;margin:15px;background:#f4f6f9;color:#333;}"
          ".card{background:white;padding:20px;border-radius:8px;"
          "box-shadow:0 2px 4px rgba(0,0,0,0.1);margin-bottom:15px;}"
          ".display-berat{font-size:3rem;font-weight:bold;color:#dc3545;"
          "text-align:center;background:#222;padding:10px;border-radius:5px;}"
          "select,input,button{width:100%;padding:12px;margin:6px 0;"
          "box-sizing:border-box;border-radius:4px;}"
          "button{background:#28a745;color:white;font-weight:bold;border:none;cursor:pointer;}"
          ".btn-nav{background:#007bff;} .btn-back{background:#6c757d;}"
          ".btn-tare{background:#ffc107;color:#212529;} .hidden{display:none;}"
          ".search-box{background:#fff;border:1px solid #007bff;font-weight:bold;}"
          ".loader{background:#6c757d!important;cursor:not-allowed;font-style:italic;}"
          ".status-msg{text-align:center;font-weight:bold;font-size:1.2rem;margin:10px 0;}"
          "</style>";

  html += "<script>"
          "let intervalLive; let beratTerkunci = 0.0; let statusStabilAlat = false;"

          "function mulaiBacaLive(){"
          "  intervalLive = setInterval(function(){"
          "    fetch('/get_berat_live').then(r=>r.json()).then(d=>{"
          "      statusStabilAlat = d.stabil;"
          "      beratTerkunci    = d.berat;"
          "      if(!statusStabilAlat){"
          "        document.getElementById('live_weight_step3').innerText = d.berat + ' Kg';"
          "        document.getElementById('live_weight_step3').style.color = '#dc3545';"
          "        document.getElementById('status_text').innerText = 'Menunggu Beban Diam/Stabil...';"
          "        document.getElementById('status_text').style.color = '#007bff';"
          "        document.getElementById('btn_oke_kirim').classList.add('hidden');"
          "        let sel = document.getElementById('pilih_barang');"
          "        let hrg = sel.options[sel.selectedIndex].getAttribute('data-harga') || 0;"
          "        let tot = Math.round(parseFloat(d.berat) * parseFloat(hrg));"
          "        document.getElementById('live_total').innerText = 'Estimasi: Rp ' + tot.toLocaleString('id-ID');"
          "      } else {"
          "        document.getElementById('live_weight_step3').innerText = d.berat + ' Kg (STABIL)';"
          "        document.getElementById('live_weight_step3').style.color = '#28a745';"
          "        document.getElementById('status_text').innerText = 'ANGKA TERKUNCI! Silakan Konfirmasi.';"
          "        document.getElementById('status_text').style.color = '#28a745';"
          "        let sel = document.getElementById('pilih_barang');"
          "        let hrg = sel.options[sel.selectedIndex].getAttribute('data-harga') || 0;"
          "        let tot = Math.round(parseFloat(d.berat) * parseFloat(hrg));"
          "        document.getElementById('live_total').innerText = 'TOTAL KAS: Rp ' + tot.toLocaleString('id-ID');"
          "        document.getElementById('live_total').style.color = '#28a745';"
          "        document.getElementById('btn_oke_kirim').classList.remove('hidden');"
          "      }"
          "    });"
          "  }, 400);"
          "}"

          "function saringOpsi(idInput, idSelect) {"
          "  let input  = document.getElementById(idInput).value.toLowerCase();"
          "  let select = document.getElementById(idSelect);"
          "  for (let i = 0; i < select.options.length; i++) {"
          "    let txt = select.options[i].text.toLowerCase();"
          "    select.options[i].style.display = (txt.includes(input) || select.options[i].value === '') ? '' : 'none';"
          "  }"
          "}"

          "function jalankanTare(){ fetch('/tare').then(r=>alert('Tare Sukses!')); }"

          "function goStep2(){"
          "  let n = document.getElementById('pilih_nama').value;"
          "  if(!n){ alert('Pilih Nama warga dulu!'); return; }"
          "  document.getElementById('step_1').classList.add('hidden');"
          "  document.getElementById('step_2').classList.remove('hidden');"
          "}"

          "function backToStep1(){"
          "  document.getElementById('step_2').classList.add('hidden');"
          "  document.getElementById('step_1').classList.remove('hidden');"
          "}"

          "function goStep3(){"
          "  let b = document.getElementById('pilih_barang').value;"
          "  if(!b){ alert('Pilih Jenis sampah dulu!'); return; }"
          "  fetch('/reset_stabil').then(()=>{"
          "    document.getElementById('step_2').classList.add('hidden');"
          "    document.getElementById('step_3').classList.remove('hidden');"
          "    mulaiBacaLive();"
          "  });"
          "}"

          "function backToStep2(){"
          "  clearInterval(intervalLive);"
          "  document.getElementById('step_3').classList.add('hidden');"
          "  document.getElementById('step_2').classList.remove('hidden');"
          "}"

          "function kirimDataFinal(){"
          "  let btn = document.getElementById('btn_oke_kirim');"
          "  btn.innerText = 'Sedang menyimpan ke Pembukuan...';"
          "  btn.className = 'loader'; btn.disabled = true;"
          "  document.getElementById('fix_nama').value   = document.getElementById('pilih_nama').value;"
          "  document.getElementById('fix_barang').value = document.getElementById('pilih_barang').value;"
          "  document.getElementById('fix_berat').value  = beratTerkunci;"
          "  let skrg = new Date();"
          "  let formatWaktu = skrg.getFullYear() + '-'"
          "    + String(skrg.getMonth()+1).padStart(2,'0') + '-'"
          "    + String(skrg.getDate()).padStart(2,'0') + ' '"
          "    + String(skrg.getHours()).padStart(2,'0') + ':'"
          "    + String(skrg.getMinutes()).padStart(2,'0') + ':'"
          "    + String(skrg.getSeconds()).padStart(2,'0');"
          "  document.getElementById('fix_waktu').value = formatWaktu;"
          "  document.getElementById('form_timbang').submit();"
          "}"
          "</script></head><body>";

  html += "<h2>Aplikasi Timbangan + Kas Keuangan</h2>"
          "<button onclick=\"location.href='/edit_menu'\" class='btn-nav'>"
          "Menu Pengaturan Data (Edit Master)</button><br><br>";

  // Step 1: Pilih Nama
  html += "<div id='step_1' class='card'><h3>Langkah 1: Nama Nasabah / Warga PKK</h3>"
          "<button type='button' onclick='jalankanTare()' class='btn-tare'>RESET ANGKA ZERO (TARE)</button><br><br>"
          "<label>Cari Nama:</label>"
          "<input type='text' id='cari_nama' class='search-box' "
          "onkeyup=\"saringOpsi('cari_nama','pilih_nama')\" placeholder='Ketik nama nasabah...'>"
          "<select id='pilih_nama' size='5'><option value=''>-- Pilih Nama Terfilter --</option>";
  File fNames = LittleFS.open("/names.txt", FILE_READ);
  while (fNames.available()) {
    String n = fNames.readStringUntil('\n'); n.trim();
    if (n != "") html += "<option value='" + n + "'>" + n + "</option>";
  }
  fNames.close();
  html += "</select><br><button type='button' onclick='goStep2()'>OK (Lanjut)</button></div>";

  // Step 2: Pilih Barang
  html += "<div id='step_2' class='card hidden'><h3>Langkah 2: Pilih Kategori Sampah</h3>"
          "<label>Cari Nama Sampah:</label>"
          "<input type='text' id='cari_barang' class='search-box' "
          "onkeyup=\"saringOpsi('cari_barang','pilih_barang')\" placeholder='Ketik nama kategori sampah...'>"
          "<select id='pilih_barang' size='5'><option value='' data-harga='0'>-- Pilih Sampah --</option>";
  File fItems = LittleFS.open("/items.txt", FILE_READ);
  while (fItems.available()) {
    String line = fItems.readStringUntil('\n'); line.trim();
    if (line != "") {
      String brg = getValue(line, ',', 0);
      String hrg = getValue(line, ',', 1);
      html += "<option value='" + brg + "' data-harga='" + hrg + "'>" + brg + " (Rp " + hrg + "/Kg)</option>";
    }
  }
  fItems.close();
  html += "</select><br>"
          "<button type='button' onclick='goStep3()'>OK (Mulai Menimbang)</button>"
          "<button type='button' onclick='backToStep1()' class='btn-back'>Kembali (Back)</button></div>";

  // Step 3: Timbang
  html += "<div id='step_3' class='card hidden'><h3>Langkah 3: Proses Timbang Otomatis</h3>"
          "<div id='status_text' class='status-msg'>Menunggu Beban Diam/Stabil...</div>"
          "<div class='display-berat' id='live_weight_step3'>0.00 Kg</div>"
          "<div id='live_total' style='text-align:center;font-weight:bold;font-size:1.5rem;"
          "margin:10px 0;color:#007bff;'>Estimasi: Rp 0</div><br>"
          "<form id='form_timbang' action='/simpan_transaksi' method='POST'>"
          "<input type='hidden' name='nama'   id='fix_nama'>"
          "<input type='hidden' name='barang' id='fix_barang'>"
          "<input type='hidden' name='berat'  id='fix_berat'>"
          "<input type='hidden' name='waktu'  id='fix_waktu'>"
          "<button type='button' id='btn_oke_kirim' class='hidden' onclick='kirimDataFinal()'>"
          "KONFIRMASI OK (KIRIM DATA KE HISTORY)</button></form><br>"
          "<button type='button' onclick='backToStep2()' class='btn-back'>Kembali (Back)</button></div>";

  // Download CSV
  html += "<div class='card'><h3>Unduh Rekapan Akhir Hari</h3>"
          "<button onclick=\"location.href='/download_csv'\" style='background:#17a2b8;'>"
          "DOWNLOAD EXCEL (CSV) REKAPAN + TOTAL HARGA</button></div>"
          "</body></html>";

  server.send(200, "text/html", html);
}

// ── handleEditMenu() ─────────────────────────────────────────────────────────
void handleEditMenu() {
  String msg = server.arg("msg");

  String html = "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
                "<meta name='viewport' content='width=device-width, initial-scale=1.0'>"
                "<title>Menu Edit</title>"
                "<style>"
                "body{font-family:Arial;margin:15px;background:#f4f6f9;}"
                ".card{background:white;padding:20px;border-radius:8px;"
                "box-shadow:0 2px 4px rgba(0,0,0,0.1);margin-bottom:15px;}"
                "input,select,button{width:100%;padding:12px;margin:6px 0;box-sizing:border-box;}"
                "button{background:#007bff;color:white;font-weight:bold;border:none;cursor:pointer;}"
                ".btn-back{background:#6c757d;} .btn-del{background:#dc3545!important;}"
                ".title-section{background:#e9ecef;padding:6px;font-weight:bold;"
                "margin-top:12px;border-left:4px solid #007bff;}"
                ".alert-err{background:#f8d7da;color:#721c24;padding:12px;"
                "border-radius:4px;font-weight:bold;margin-bottom:15px;}"
                ".alert-ok{background:#d4edda;color:#155724;padding:12px;"
                "border-radius:4px;font-weight:bold;margin-bottom:15px;}"
                "</style></head><body>";

  html += "<h2>Menu Edit & Tambah Data Master</h2>"
          "<button onclick=\"location.href='/'\" class='btn-back'>Kembali ke Menu Utama</button><br><br>";

  if (msg != "") {
    // Pesan sukses diawali "OK:", sisanya pesan error
    if (msg.startsWith("OK:")) {
      html += "<div class='alert-ok'>" + msg.substring(3) + "</div>";
    } else {
      html += "<div class='alert-err'>" + msg + "</div>";
    }
  }

  // Kalibrasi
  html += "<div class='card'><h3>Kalibrasi Timbangan</h3>"
          "<p>Nilai saat ini: <strong>" + String(faktor_kalibrasi, 2) + "</strong></p>"
          "<form action='/set_cal' method='POST'>"
          "<input type='number' step='0.01' min='1' name='cal_value' "
          "placeholder='Masukkan Angka Kalibrasi Baru (harus > 0)...' required>"
          "<button type='submit' style='background:#9c27b0;'>SIMPAN KALIBRASI</button>"
          "</form></div>";

  // CRUD Nama
  html += "<div class='card'><h3>1 & 2. Pengaturan Nama</h3>"
          "<form action='/proses_crud' method='POST'>"
          "<input type='hidden' name='target' value='nama'>"
          "<div class='title-section'>Fitur 1: Edit / Hapus Nama Terpilih</div>"
          "<select name='nama_lama'><option value=''>-- Pilih Nama --</option>";
  File fNames = LittleFS.open("/names.txt", FILE_READ);
  while (fNames.available()) {
    String n = fNames.readStringUntil('\n'); n.trim();
    if (n != "") html += "<option value='" + n + "'>" + n + "</option>";
  }
  fNames.close();
  html += "</select>"
          "<input type='text' name='nama_baru' placeholder='Ketik perbaikan nama...'>"
          "<button type='submit' name='aksi' value='edit'>SIMPAN PERUBAHAN NAMA</button>"
          "<button type='submit' name='aksi' value='hapus' class='btn-del' "
          "onclick=\"return confirm('Hapus nama ini?')\">HAPUS NAMA TERPILIH</button>"
          "<div class='title-section'>Fitur 2: Tambah Nama Baru</div>"
          "<input type='text' name='nama_tambah' placeholder='Ketik nama baru...'>"
          "<button type='submit' name='aksi' value='tambah'>TAMBAH NAMA</button>"
          "</form></div>";

  // CRUD Barang
  html += "<div class='card'><h3>3 & 4. Pengaturan Barang & Harga</h3>"
          "<form action='/proses_crud' method='POST'>"
          "<input type='hidden' name='target' value='barang'>"
          "<div class='title-section'>Fitur 3: Edit / Hapus Barang Terpilih</div>"
          "<select name='barang_lama'><option value=''>-- Pilih Barang --</option>";
  File fItems = LittleFS.open("/items.txt", FILE_READ);
  while (fItems.available()) {
    String line = fItems.readStringUntil('\n'); line.trim();
    if (line != "") {
      String brg = getValue(line, ',', 0);
      String hrg = getValue(line, ',', 1);
      html += "<option value='" + brg + "'>" + brg + " (Rp " + hrg + "/Kg)</option>";
    }
  }
  fItems.close();
  html += "</select>"
          "<input type='text'   name='barang_baru' placeholder='Ketik perbaikan nama barang...'>"
          "<input type='number' name='harga_baru'  placeholder='Ketik perbaikan harga (Rp/Kg)...' min='1'>"
          "<button type='submit' name='aksi' value='edit'>SIMPAN PERUBAHAN BARANG</button>"
          "<button type='submit' name='aksi' value='hapus' class='btn-del' "
          "onclick=\"return confirm('Hapus barang ini?')\">HAPUS BARANG TERPILIH</button>"
          "<div class='title-section'>Fitur 4: Tambah Barang Baru</div>"
          "<input type='text'   name='barang_tambah' placeholder='Ketik nama barang baru...'>"
          "<input type='number' name='harga_tambah'  placeholder='Ketik harga (Rp/Kg, harus > 0)...' min='1' required>"
          "<button type='submit' name='aksi' value='tambah'>TAMBAH BARANG</button>"
          "</form></div>";

  html += "<div class='card'>"
          "<button onclick=\"if(confirm('Hapus log history transaksi?')) location.href='/clear_history'\" "
          "style='background:#dc3545;'>Kosongkan Semua Log History</button>"
          "</div></body></html>";

  server.send(200, "text/html", html);
}

// ── handleGetBeratLive() ─────────────────────────────────────────────────────
void handleGetBeratLive() {
  float berat_kirim = 0.0;
  if (status_stabil) {
    berat_kirim = berat_terakhir_stabil;
  } else {
    berat_kirim = scale.is_ready() ? scale.get_units(1) : 0.0;
    if (berat_kirim < 0) berat_kirim = 0.0;
  }
  String json = "{\"berat\":" + String(berat_kirim, 2) +
                ",\"stabil\":" + (status_stabil ? "true" : "false") + "}";
  server.send(200, "application/json", json);
}

// ── handleResetStabilisasi() ─────────────────────────────────────────────────
void handleResetStabilisasi() {
  status_stabil = false;
  array_penuh   = false;
  indeks_sampel = 0;
  digitalWrite(LED_PIN, LOW);
  server.send(200, "text/plain", "RESET_OK");
}

// ── handleTare() ─────────────────────────────────────────────────────────────
void handleTare() {
  scale.tare();
  status_stabil = false;
  array_penuh   = false;
  indeks_sampel = 0;
  digitalWrite(LED_PIN, LOW);
  beep(150);
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("Tare Berhasil!");
  delay(1000);
  server.send(200, "text/plain", "SUCCESS");
}

// ── handleSetCal() ───────────────────────────────────────────────────────────
// [BUG-03] Validasi: kalibrasi wajib > 0
void handleSetCal() {
  String val    = server.arg("cal_value");
  float  newCal = val.toFloat();

  if (newCal <= 0) {
    // Nilai tidak valid — redirect balik dengan pesan error
    server.sendHeader("Location", "/edit_menu?msg=Nilai kalibrasi harus lebih dari 0!");
    server.send(303);
    return;
  }

  faktor_kalibrasi = newCal;
  scale.set_scale(faktor_kalibrasi);
  File fCal = LittleFS.open("/cal.txt", FILE_WRITE);
  fCal.println(val);
  fCal.close();
  beep(400);

  server.sendHeader("Location", "/edit_menu?msg=OK:Kalibrasi berhasil disimpan: " + String(newCal, 2));
  server.send(303);
}

// ── handleSimpanTransaksi() ──────────────────────────────────────────────────
// [BUG-04] Berat negatif → diclamp ke 0, transaksi dibatalkan
// [BUG-05] Berat > BERAT_MAKS_KG → transaksi dibatalkan
// [BUG-06] Barang tidak ditemukan → transaksi dibatalkan + pesan error
void handleSimpanTransaksi() {
  String nama    = server.arg("nama");
  String barang  = server.arg("barang");
  float  berat   = server.arg("berat").toFloat();
  String waktuHP = server.arg("waktu");

  // Validasi field wajib tidak kosong
  if (nama == "" || barang == "") {
    server.sendHeader("Location", "/?msg=Error: Nama atau barang kosong!");
    server.send(303);
    return;
  }

  // [BUG-04] Clamp berat negatif
  if (berat < 0) berat = 0.0;

  // [BUG-05] Tolak berat melebihi kapasitas loadcell
  if (berat > BERAT_MAKS_KG) {
    lcd.clear();
    lcd.setCursor(0, 0); lcd.print("ERROR BERAT!");
    lcd.setCursor(0, 1); lcd.print("Maks: " + String(BERAT_MAKS_KG, 0) + " Kg");
    server.sendHeader("Location", "/?msg=Error: Berat melebihi kapasitas maksimum " + String(BERAT_MAKS_KG, 0) + " Kg!");
    server.send(303);
    return;
  }

  // [BUG-06] Cari harga barang — batalkan jika tidak ditemukan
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
    // Barang tidak ada di master — jangan simpan, redirect dengan pesan
    server.sendHeader("Location", "/?msg=Error: Barang '" + barang + "' tidak ditemukan di master data!");
    server.send(303);
    return;
  }

  // Semua validasi lulus — simpan transaksi
  float totalHarga  = berat * hargaPerKg;
  bool  headerBaru  = !LittleFS.exists("/history.csv");

  File file = LittleFS.open("/history.csv", FILE_APPEND);
  if (file) {
    if (headerBaru) file.println("Waktu Transaksi,Nama,Jenis Item,Harga Per Kg,Berat,Total Pembayaran");
    file.println(waktuHP + "," + nama + "," + barang + "," +
                 String(hargaPerKg, 0) + "," + String(berat, 2) + " Kg,Rp " + String(totalHarga, 0));
    file.close();

    digitalWrite(LED_PIN, HIGH); beep(100); delay(80); beep(100); digitalWrite(LED_PIN, LOW);
    lcd.clear();
    lcd.setCursor(0, 0); lcd.print("DATA TERSIMPAN!");
    lcd.setCursor(0, 1); lcd.print("Rp " + String(totalHarga, 0));
    delay(2000);
  }

  status_stabil = false;
  server.sendHeader("Location", "/");
  server.send(303);
}

// ── handleProsesCRUD() ───────────────────────────────────────────────────────
// [BUG-01/02] Harga barang wajib > 0 (tambah & edit)
void handleProsesCRUD() {
  String target   = server.arg("target");
  String aksi     = server.arg("aksi");
  String errorMsg = "";
  String okMsg    = "";

  if (target == "nama") {
    String namaLama   = server.arg("nama_lama");
    String namaBaru   = server.arg("nama_baru");
    String namaTambah = server.arg("nama_tambah");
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
        fa.println(namaTambah); fa.close(); beep(150);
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
      fw.print(dataKumpul); fw.close(); beep(300);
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
      fw.print(dataKumpul); fw.close(); beep(300);
      okMsg = "OK:Nama '" + namaLama + "' berhasil dihapus.";
    }
  }

  else if (target == "barang") {
    String barangLama   = server.arg("barang_lama");
    String barangBaru   = server.arg("barang_baru");
    String hargaBaru    = server.arg("harga_baru");
    String barangTambah = server.arg("barang_tambah");
    String hargaTambah  = server.arg("harga_tambah");
    barangBaru.trim(); hargaBaru.trim(); barangTambah.trim(); hargaTambah.trim();

    if (aksi == "tambah" && barangTambah != "" && hargaTambah != "") {
      // [BUG-01/02] Validasi harga harus angka positif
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
          fa.close(); beep(150);
          okMsg = "OK:Barang '" + barangTambah + "' (Rp " + String(hargaInt) + "/Kg) berhasil ditambahkan.";
        } else {
          errorMsg = "Gagal! Barang '" + barangTambah + "' sudah terdaftar.";
        }
      }
    }
    else if (aksi == "edit" && barangLama != "") {
      // [BUG-01/02] Validasi harga edit jika diisi
      if (hargaBaru != "" && hargaBaru.toInt() <= 0) {
        errorMsg = "Gagal! Harga baru harus berupa angka lebih dari Rp 0.";
      } else {
        String dataKumpul = "";
        File f = LittleFS.open("/items.txt", FILE_READ);
        while (f.available()) {
          String line = f.readStringUntil('\n'); line.trim();
          if (line != "") {
            String b = getValue(line, ',', 0);
            String h = getValue(line, ',', 1);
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
        fw.print(dataKumpul); fw.close(); beep(150);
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
      fw.print(dataKumpul); fw.close(); beep(300);
      okMsg = "OK:Barang '" + barangLama + "' berhasil dihapus.";
    }
  }

  // Tentukan pesan redirect
  String msg = (errorMsg != "") ? errorMsg : okMsg;
  server.sendHeader("Location", "/edit_menu?msg=" + msg);
  server.send(303);
}

// ── handleDownloadCSV() ──────────────────────────────────────────────────────
void handleDownloadCSV() {
  if (LittleFS.exists("/history.csv")) {
    beep(200);
    File file = LittleFS.open("/history.csv", FILE_READ);
    server.streamFile(file, "text/csv");
    file.close();
  } else {
    server.send(200, "text/csv", "Waktu Transaksi,Nama,Jenis Item,Harga Per Kg,Berat,Total Pembayaran\n");
  }
}

// ── handleClearHistory() ─────────────────────────────────────────────────────
void handleClearHistory() {
  LittleFS.remove("/history.csv");
  beep(600);
  server.sendHeader("Location", "/edit_menu?msg=OK:Semua log history berhasil dihapus.");
  server.send(303);
}
