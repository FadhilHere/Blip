<p align="center"><img src="icon/logo.png" width="112" alt="Logo Blip"></p>

# Blip

Perekam clip game untuk Windows yang ringan, bisa lewat suara. Blip terus mengingat 60 detik terakhir, dan baru menulis file saat kamu minta.

> Masih dalam pengembangan.

Butuh Windows 11 64-bit dan kartu grafis yang bisa merekam video (hampir semua NVIDIA, AMD, dan Intel beberapa tahun terakhir). Sejauh ini baru dites di laptop dengan NVIDIA RTX 5050.

## Mulai pakai

1. Download **[Blip-Setup.exe](https://github.com/FadhilHere/Blip/releases/latest/download/Blip-Setup.exe)**.
2. Buka file-nya. Windows mungkin menampilkan **"Windows protected your PC"** karena Blip belum punya tanda tangan digital. Klik **More info**, lalu **Run anyway**.
3. Klik **Pasang**, lalu **Buka Blip**. Perekamnya langsung jalan, dan ikonnya ada di dekat jam.
4. Main seperti biasa. Begitu ada momen bagus, tekan **F10** atau bilang **"clip that"**.
5. Tekan **Alt+B** untuk melihat clip-nya.

Supaya tidak perlu dibuka manual, centang **Nyalakan Blip bareng Windows** saat memasang, atau nyalakan nanti di Setting. Untuk mematikan Blip, klik kanan ikonnya di dekat jam, lalu pilih **Keluar**. Untuk update, jalankan installer yang baru.

### Dari clip sampai terkirim

- **Ke Discord:** buka clip, klik **Copy untuk Discord**, tunggu sampai selesai, lalu Ctrl+V di chat.
- **Ke TikTok atau Story:** buka clip, klik **Reframe**, pilih template, lalu **Simpan**.
- **Ambil bagian serunya saja:** geser ujung kiri dan kanan garis waktu, lalu klik **Potong**.

### Kalau ada masalah

| Masalah | Coba ini |
| --- | --- |
| Suara mic tidak ikut, atau "clip that" tidak merespons | Buka Settings Windows, Privacy & security, Microphone, lalu izinkan desktop apps. Cek juga halaman **Suara** di Blip. |
| F10 tidak berfungsi | Mungkin tombolnya dipakai aplikasi lain. Ganti di Setting. |
| Clip lama tidak bisa diputar | Ganti codec ke **H.264** di Setting. Ini berlaku untuk clip berikutnya. |
| Logo tidak muncul di game | Itu normal di mode Fullscreen, lihat [arti logo](#arti-logo-di-dalam-game). |
| Masalah lain | Kirim file `%APPDATA%\Blip\blip.log`. Isinya bisa memuat nama jendela atau file, jadi cek dulu sebelum dikirim. |

Untuk menghapus Blip, buka Settings Windows, **Apps**, **Installed apps**, lalu uninstall **Blip**. Clip di `Videos\Blip` dan setting di `%APPDATA%\Blip` tidak ikut dihapus.

## Cara menyimpan clip

- Tekan **F10** (boleh sambil menahan Ctrl atau Shift), atau
- bilang **"clip that"** ke mic.

Clip tersimpan di `Videos\Blip`.

## Membuka Blip

- Tekan **Alt+B** untuk membuka dan menutup jendelanya, atau
- klik ikon Blip di dekat jam untuk panel kecil. Klik kanan untuk menu, termasuk **Keluar**.

Di sana kamu bisa:

- melihat, memutar, dan mencari semua clip,
- memotong clip tanpa menurunkan kualitas (clip aslinya tetap ada),
- **Reframe**: bikin versi TikTok, Reels, Story, Shorts, dan bentuk lainnya,
- **Copy untuk Discord**: Blip membuat salinan yang muat batas Discord, tinggal Ctrl+V,
- menghapus clip ke Recycle Bin.

Menutup jendela tidak mematikan perekamnya. Kalau game kamu Fullscreen, membuka Blip akan me-minimize game.

## Setting

| Setting | Pilihan |
| --- | --- |
| Resolusi | Ikut layar, 1440p, 1080p, 720p, 480p |
| FPS | 30, 60, 90, 120, 144 |
| Bitrate | Otomatis, atau 2 sampai 100 Mbps |
| Codec | H.264, HEVC, AV1 |
| Panjang replay | 15 detik sampai 20 menit |
| Tombol | Simpan clip, buka Blip |
| Audio | Mic, peredam bising, volume mic dan game |

Mengganti kualitas atau panjang replay membuat rekaman yang sedang diingat mulai lagi dari nol. Semua setting disimpan di `%APPDATA%\Blip\settings.txt`.

## Arti logo di dalam game

Logo Blip kecil muncul di pojok kanan atas layar.

| Logo | Artinya |
| :---: | --- |
| <img src="docs/sign-ready.png" width="48" alt="Logo redup"> | **Siap.** Replay jalan, clip bisa disimpan kapan saja. |
| <img src="docs/sign-saving.png" width="48" alt="Logo dengan segitiga putih"> | **Menyimpan.** Clip sedang ditulis. |
| <img src="docs/sign-saved.png" width="48" alt="Logo dengan centang hijau"> | **Tersimpan.** Clip berhasil disimpan. |
| <img src="docs/sign-failed.png" width="48" alt="Logo dengan silang oranye"> | **Gagal.** Clip tidak tersimpan. Alasannya ada di `%APPDATA%\Blip\blip.log`. |

Main di mode Fullscreen biasa? Di sana game menguasai seluruh layar, jadi logo tidak bisa tampil. Sebagai gantinya Blip berbunyi pelan: satu nada saat siap, dua nada naik saat clip tersimpan, dua nada rendah saat gagal. Bunyinya dihapus dari clip.

Logo ini hanya terlihat di layar kamu dan **tidak ikut terekam di clip**.

Posisi, ukuran, dan kapan logo serta bunyinya muncul bisa diatur di Setting.

## Reframe untuk TikTok, Story, dan lainnya

Buka clip, lalu klik **Reframe**. Hasilnya jadi file baru di folder clip, dan clip aslinya tidak berubah.

| Template | Bentuk | Ukuran di 1080p |
| --- | --- | --- |
| TikTok, Reels, Story IG, Shorts | 9:16 | 1080 x 1920 |
| Feed IG 4:5 | 4:5 | 1080 x 1350 |
| Feed IG 3:4 | 3:4 | 1080 x 1440 |
| Kotak | 1:1 | 1080 x 1080 |
| YouTube | 16:9 | 1920 x 1080 |
| Klasik | 4:3 | 1440 x 1080 |
| Ultrawide | 21:9 | 2520 x 1080 |

Semuanya juga ada di 720p dan 1440p. Tata letaknya bisa dipilih:

- **Penuh**: gambar memenuhi layar, sisanya dipotong.
- **Latar blur**: seluruh gambar kelihatan, sisa layarnya diisi versi blur.
- **Dua bagian**: misalnya peta di atas dan gameplay di bawah.

Geser gambarnya di preview untuk memilih bagian yang kelihatan, dan scroll untuk zoom. Area gelap di preview adalah perkiraan bagian yang tertutup tombol aplikasinya, dan tidak ikut ke hasil. Kalau clip dipotong di garis waktu, hanya bagian itu yang disimpan. Videonya di-encode ulang jadi H.264, maksimal 60 FPS.

## Main di 4:3 stretched

Clip direkam seperti yang tampil di monitor, jadi hasilnya ikut stretch. Bentuknya bisa diubah kapan saja lewat **Bentuk gambar** di detail clip, tanpa encode ulang: kualitas videonya tetap dan bisa dibalikin. Untuk semua clip baru, ada **Bentuk clip baru** di Setting. Dari terminal juga bisa:

```sh
blip.exe --reshape last --shape 4:3      # clip terakhir jadi 4:3 asli
blip.exe --reshape last --shape screen   # balik seperti di layar
```

`last` bisa diganti lokasi file clip. Pilihan bentuk: `4:3`, `5:4`, `16:10`, `16:9`, `screen`. Yang diubah hanya petunjuk bentuk di file MP4, jadi aplikasi yang mengabaikannya tetap menampilkan versi stretch.

## Suara

Suara dari mic diproses di PC kamu dan tidak dikirim ke mana pun. Enam kalimat terakhir yang terdengar bisa dilihat di halaman Suara supaya kamu tahu mic-nya jalan. Itu hanya ada di memori dan tidak ditulis ke file. Kalimat pemicunya bisa diganti di sana. Kalau frasanya terdengar dari suara PC, misalnya dari teman di Discord, Blip mengabaikannya. Fitur ini bisa dimatikan.

Noise mic yang terus-menerus (dengung, desis, kipas) diredam saat clip disimpan. Ini juga bisa dimatikan di Setting.

## Build sendiri

Butuh Windows 11, [Blood](https://github.com/anomalyco/blood) 0.0.28, LLVM, dan Visual Studio Build Tools (C++ dan Windows SDK). Dari Git Bash:

```sh
./build.sh
./build/blip.exe
```

`./release.sh` membuat installernya, `build/Blip-Setup.exe`. `voice/bloodvoice.lib` sudah disertakan. Untuk membuatnya ulang, taruh sumber [TinyASR](https://github.com/dkaraush/tinyasr) di folder `tinyasr`, lalu jalankan `cargo build --release` di folder `voice`.

## Terima kasih

- [Crust](https://github.com/kleo6647/Crust), inspirasi aplikasi ini
- [TinyASR](https://github.com/dkaraush/tinyasr) dan Silero VAD untuk pengenalan suara. Lisensinya ada di [voice/LICENSES.txt](voice/LICENSES.txt).

## Lisensi

[MIT](LICENSE). Bagian dari pihak lain punya lisensinya sendiri, lihat [voice/LICENSES.txt](voice/LICENSES.txt).
