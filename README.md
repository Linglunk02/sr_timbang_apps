# ⚖️ Timbangan Bank Sampah — ESP32
**Sistem Timbangan Digital Berbasis Web untuk Bank Sampah**

![Version](https://img.shields.io/badge/versi-v1.0.1.0-green)
![Platform](https://img.shields.io/badge/platform-ESP32-blue)
![Storage](https://img.shields.io/badge/storage-LittleFS-orange)
![License](https://img.shields.io/badge/lisensi-PUBLIC-lightgrey)

---

## 📋 Deskripsi

Sistem timbangan digital berbasis **ESP32** yang menyediakan antarmuka web untuk operasional Bank Sampah. Petugas mengakses sistem melalui browser HP/PC yang terhubung ke WiFi hotspot ESP32 — tanpa memerlukan koneksi internet. Data transaksi tersimpan di memori flash (LittleFS) dan dapat diekspor sebagai file CSV.

### Alur Kerja Utama
```
Nasabah datang → Pilih Nama → Pilih Kategori Sampah → Timbang Otomatis → Konfirmasi → Tersimpan ke CSV
```

---

## 🧰 Kebutuhan Hardware

| Komponen | Spesifikasi | Pin ESP32 |
|---|---|---|
| Mikrokontroller | ESP32 (30-pin atau 38-pin) | — |
| Sensor Berat | HX711 + Loadcell maks. **20 Kg** | DOUT: GPIO 16 · SCK: GPIO 4 |
| Display | LCD I2C 16×2 (alamat `0x27`) | SDA: GPIO 21 · SCL: GPIO 22 |
| Buzzer | Active buzzer 5V | GPIO 12 |
| LED Indikator | LED + resistor 220Ω | GPIO 14 |
| Power | Adaptor 5V / 2A | — |

### Skema Wiring Singkat
```
HX711  →  DOUT: GPIO16 · SCK: GPIO4 · VCC: 3.3V · GND: GND
LCD    →  SDA:  GPIO21 · SCL: GPIO22 · VCC: 5V   · GND: GND
Buzzer →  (+):  GPIO12 · (–): GND
LED    →  (+):  GPIO14 (via 220Ω) · (–): GND
```

---

## 📦 Library yang Dibutuhkan

Install melalui **Arduino IDE → Library Manager**:

| Library | Versi Disarankan |
|---|---|
| `HX711` by bogde | ≥ 0.7.5 |
| `LiquidCrystal_I2C` by Frank de Brabander | ≥ 1.1.2 |
| `LittleFS` (built-in ESP32 Arduino Core) | — |
| `WiFi` (built-in ESP32 Arduino Core) | — |
| `WebServer` (built-in ESP32 Arduino Core) | — |

**Board:** ESP32 Arduino Core ≥ 2.0.0 (via Board Manager: `esp32 by Espressif Systems`)

---

## ⚙️ Konfigurasi Awal

Edit bagian berikut di awal file `.ino` sebelum upload:

```cpp
// WiFi Hotspot
const char* ssid     = "Timbangan-BankSampah-ESP32";  // Ganti sesuai kebutuhan
const char* password = "password123";                   // Ganti password

// Pin Hardware
const int LOADCELL_DOUT_PIN = 16;   // Sesuaikan dengan wiring
const int LOADCELL_SCK_PIN  = 4;
const int BUZZER_PIN        = 12;
const int LED_PIN           = 14;

// Batas Kapasitas Loadcell
const float BERAT_MAKS_KG = 20.0;  // Sesuaikan dengan spek loadcell

// Faktor Kalibrasi Default (jika cal.txt belum ada)
float faktor_kalibrasi = 2300.0;
```

---

## 🚀 Cara Upload & Pertama Kali Pakai

1. **Install semua library** yang dibutuhkan (lihat bagian Library)
2. **Pilih Board:** `Tools → Board → ESP32 Dev Module`
3. **Set Partition Scheme:** `Tools → Partition Scheme → Default 4MB with spiffs`
   > ⚠️ LittleFS menggunakan partisi SPIFFS — pastikan dipilih yang tepat
4. **Upload sketch** via USB
5. **Buka Serial Monitor** (115200 baud) — tunggu hingga muncul `Timbangan Ready`
6. **LCD** menampilkan: `Timbangan Ready` | `192.168.4.1`
7. **Sambungkan WiFi** HP/PC ke SSID `Timbangan-BankSampah-ESP32`
8. **Buka browser** → ketik `http://192.168.4.1`

### Data Default (Auto-Dibuat di LittleFS)
Jika `names.txt` dan `items.txt` belum ada, sistem membuat otomatis:

```
names.txt  →  Warga_RT01, Warga_RT02, Warga_RT03
items.txt  →  Plastik_Botol,3000 | Kardus_Kertas,2000 | Tembaga_Besi,15000
```

---

## 🗂️ Struktur File di LittleFS

```
/
├── names.txt       → Daftar nama nasabah (satu nama per baris)
├── items.txt       → Daftar barang & harga (format: NamaBarang,HargaPerKg)
├── history.csv     → Log transaksi (dibuat otomatis saat transaksi pertama)
└── cal.txt         → Nilai faktor kalibrasi (dibuat saat kalibrasi disimpan)
```

**Contoh isi `items.txt`:**
```
Plastik_Botol,3000
Kardus_Kertas,2000
Tembaga_Besi,15000
Kaleng_Aluminium,8000
```

**Contoh isi `history.csv`:**
```csv
Waktu Transaksi,Nama,Jenis Item,Harga Per Kg,Berat,Total Pembayaran
2026-08-04 10:32:45,Warga_RT01,Plastik_Botol,3000,2.45 Kg,Rp 7350
2026-08-04 10:45:10,Warga_RT02,Kardus_Kertas,2000,5.80 Kg,Rp 11600
```

---

## 🌐 Endpoint & Fungsi

| URL | Method | Fungsi |
|---|---|---|
| `/` | GET | Halaman utama timbang (Step 1 → 2 → 3) |
| `/get_berat_live` | GET | Polling berat real-time (JSON: `{berat, stabil}`) |
| `/simpan_transaksi` | POST | Simpan hasil timbang ke `history.csv` |
| `/edit_menu` | GET | Halaman manajemen master data |
| `/proses_crud` | POST | Insert / Edit / Delete nama & barang |
| `/tare` | GET | Eksekusi Tare — zero reset sensor |
| `/set_cal` | POST | Simpan nilai kalibrasi baru ke `cal.txt` |
| `/reset_stabil` | GET | Reset status stabilisasi (dipanggil saat pindah ke Step 3) |
| `/download_csv` | GET | Stream download `history.csv` |
| `/clear_history` | GET | Hapus `history.csv` dari LittleFS |

---

## 📱 Alur Penggunaan

### Proses Timbang (Operasi Harian)
```
1. Nyalakan ESP32 → sambung WiFi → buka http://192.168.4.1
2. Tekan TARE (pastikan timbangan kosong)
3. Step 1: Pilih nama nasabah → klik OK
4. Step 2: Pilih kategori sampah → klik OK (Mulai Menimbang)
5. Letakkan sampah → tunggu angka STABIL (hijau)
6. Tekan KONFIRMASI → data tersimpan otomatis
7. Ulangi untuk nasabah berikutnya
```

### Indikator Status Berat
| Warna di Browser | Status | Keterangan |
|---|---|---|
| 🔴 Merah | Belum stabil | Sensor masih membaca, tunggu diam |
| 🟢 Hijau + `(STABIL)` | Stabil & terkunci | Siap dikonfirmasi |

### Kriteria Stabil (Firmware)
- **10 sampel** diambil tiap 150ms
- Rentang `(max - min) ≤ 0.02 Kg` → dinyatakan stabil
- Berat minimum untuk dianggap ada beban: `> 0.05 Kg`

---

## 🔧 Kalibrasi

Kalibrasi diperlukan saat pembacaan tidak akurat.

**Rumus:**
```
Faktor_Baru = Faktor_Saat_Ini × (Berat_Referensi ÷ Berat_Terbaca)
```

**Langkah:**
1. Tare → taruh beban referensi yang diketahui bobotnya
2. Catat berat yang terbaca
3. Hitung faktor baru dengan rumus di atas
4. Buka `http://192.168.4.1/edit_menu` → isi kolom Kalibrasi → Simpan
5. Verifikasi ulang dengan beban referensi yang sama

> Nilai kalibrasi disimpan permanen di `cal.txt` dan tetap ada setelah restart.

---

## ✅ Perbaikan Bug (v1.0.1.0)

| ID | Masalah | Solusi yang Diterapkan |
|---|---|---|
| BUG-01/02 | Harga Rp 0 atau non-numerik bisa tersimpan | Validasi `harga.toInt() > 0` wajib pada tambah & edit barang |
| BUG-03 | Nilai kalibrasi negatif/nol bisa disimpan | Validasi `newCal > 0` sebelum `set_scale()` dan write ke `cal.txt` |
| BUG-04 | Berat negatif dari POST bisa tersimpan ke CSV | Clamp: `if (berat < 0) berat = 0.0` sebelum proses |
| BUG-05 | Berat melebihi kapasitas loadcell tidak ditolak | Validasi `berat > BERAT_MAKS_KG` → transaksi dibatalkan + pesan error |
| BUG-06 | Barang yang sudah dihapus masih bisa dipakai di transaksi | Cari nama barang di `items.txt` saat simpan — jika tidak ditemukan, transaksi dibatalkan |

---

## ⚠️ Batasan Sistem

- **1 user aktif** pada satu waktu (WebServer Arduino bersifat single-threaded — by design)
- **1 device per unit** — setiap ESP32 berdiri sendiri, tidak ada sinkronisasi antar unit
- **Berat maksimum:** 20 Kg (sesuai `BERAT_MAKS_KG`, ubah sesuai spek loadcell)
- **Timestamp** diambil dari waktu HP/browser pengguna, bukan dari RTC (tidak ada modul RTC)
- **Karakter koma** (`,`) dalam nama/barang sebaiknya dihindari — dapat merusak format CSV
- **LittleFS** tersedia sekitar 1.5–3 MB tergantung konfigurasi partisi ESP32

---

## 📊 Export & Manajemen Data

### Download CSV
- Tombol **"DOWNLOAD EXCEL (CSV)"** di halaman utama
- Atau akses langsung: `http://192.168.4.1/download_csv`
- File dapat dibuka di Microsoft Excel, Google Sheets, atau LibreOffice Calc

### Truncate / Hapus Log
- Menu Pengaturan → **"Kosongkan Semua Log History"**
- ⚠️ **Selalu download CSV terlebih dahulu** sebelum truncate
- Operasi ini **tidak dapat diurungkan**

### Siklus Operasional yang Disarankan
```
Pagi    → Power ON + Tare
Siang   → Proses timbang nasabah
Sore    → Download CSV → simpan arsip (beri nama tanggal)
Malam   → Truncate log (opsional, sesuai kebutuhan)
Berkala → Re-kalibrasi setiap 1–3 bulan
```

---

## 🔍 Troubleshooting

| Gejala | Kemungkinan Penyebab | Solusi |
|---|---|---|
| Angka tidak stabil / terus bergerak | Timbangan bergetar atau ada getaran | Pastikan permukaan rata dan stabil |
| Berat terbaca minus (negatif) | Tare dilakukan saat ada beban | Kosongkan timbangan → Tare ulang |
| Tombol KONFIRMASI tidak muncul | Angka belum stabil | Tunggu hingga angka berubah hijau |
| Error: Berat melebihi kapasitas | Beban > 20 Kg | Kurangi beban |
| Error: Barang tidak ditemukan | Barang dihapus saat proses timbang | Tambah kembali barang → ulangi transaksi |
| Halaman tidak bisa dibuka | WiFi belum tersambung | Sambungkan ke SSID timbangan |
| LCD mati / tidak menyala | Kabel I2C lepas atau alamat I2C salah | Cek SDA/SCL, verifikasi alamat `0x27` |
| Upload gagal / LittleFS error | Partition Scheme salah | Pastikan pilih `Default 4MB with spiffs` |

---

## 📁 Struktur Proyek

```
Timbang_apps_v1_0_1_0/
├── Timbang_apps_v1_0_1_0.ino    ← File utama Arduino
└── README.md                     ← Dokumentasi ini
└── SOP Penggunaan                ← Dokumentasi Cara Penggunanaan
└── SOP Installasi                ← Dokumentasi Cara Installasi dan Maintenance
└── SOP MTC Berkala               ← Dokumentasi Maintenance Berkala
```

---

## 📄 Lisensi

Proyek ini dibuat untuk keperluan internal Bank Sampah. Bebas digunakan dan dimodifikasi untuk kebutuhan komunitas non-komersial.

---

## 👨‍💻 Kontribusi & Versi

| Versi | Perubahan |
|---|---|
| v1.0.0 | Rilis pertama — fungsi dasar timbang & CSV |
| v1.0.1 | Fix BUG-01 s/d BUG-06: validasi harga, kalibrasi, berat, & integritas barang |

---

*Sistem Timbangan Bank Sampah — ESP32 · Dibuat dengan ❤️ untuk komunitas daur ulang*
