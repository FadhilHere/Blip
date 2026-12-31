<p align="center"><img src="icon/logo.png" width="112" alt="Logo Blip"></p>

# Blip

Perekam clip game untuk Windows yang ringan. Blip terus mengingat 60 detik terakhir, dan baru menulis file saat kamu minta.

> Masih dalam pengembangan. Tampilan aplikasinya belum ada, jadi sekarang jalannya masih lewat terminal.

## Cara menyimpan clip

- Tekan **F10** (boleh sambil menahan Ctrl atau Shift), atau
- bilang **"clip that"** ke mic.

Clip tersimpan di `Videos\Blip`.

## Arti logo di dalam game

Logo Blip kecil muncul di pojok kanan atas layar.

| Logo | Artinya |
| :---: | --- |
| <img src="docs/sign-ready.png" width="48" alt="Logo redup"> | **Siap.** Replay jalan, clip bisa disimpan kapan saja. |
| <img src="docs/sign-saving.png" width="48" alt="Logo dengan segitiga putih"> | **Menyimpan.** Clip sedang ditulis. |
| <img src="docs/sign-saved.png" width="48" alt="Logo dengan centang hijau"> | **Tersimpan.** Clip berhasil disimpan. |
| <img src="docs/sign-failed.png" width="48" alt="Logo dengan silang oranye"> | **Gagal.** Clip tidak tersimpan. Alasannya ada di `Videos\Blip\blip.log`. |

Main di mode Fullscreen biasa? Di sana game menguasai seluruh layar, jadi logo tidak bisa tampil. Sebagai gantinya Blip berbunyi pelan: satu nada saat siap, dua nada naik saat clip tersimpan, dua nada rendah saat gagal. Bunyinya dihapus dari clip.

Logo ini hanya terlihat di layar kamu dan **tidak ikut terekam di clip**.

| Opsi | Hasil |
| --- | --- |
| `--sign always` | Logo selalu tampil saat main (bawaan) |
| `--sign save` | Logo hanya muncul saat menyimpan |
| `--sign never` | Tanpa logo |
| `--sound auto` | Bunyi hanya kalau logo tidak bisa tampil (bawaan). Pilihan lain: `always`, `never` |
| `--corner 0` sampai `3` | Kiri atas, kanan atas (bawaan), kiri bawah, kanan bawah |

## Main di 4:3 stretched

Clip direkam seperti yang tampil di monitor, jadi hasilnya ikut stretch. Bentuknya bisa diubah kapan saja tanpa encode ulang: kualitas videonya tetap dan bisa dibalikin.

```sh
blip.exe --reshape last --shape 4:3      # clip terakhir jadi 4:3 asli
blip.exe --reshape last --shape screen   # balik seperti di layar
blip.exe --shape 4:3                     # semua clip baru langsung 4:3
```

`last` bisa diganti lokasi file clip. Pilihan bentuk: `4:3`, `5:4`, `16:10`, `16:9`, `screen`. Yang diubah hanya petunjuk bentuk di file MP4, jadi aplikasi yang mengabaikannya tetap menampilkan versi stretch.

## Suara

Suara dari mic diproses di PC kamu dan tidak dikirim ke mana pun. Obrolan selain frasa tadi tidak dicatat. Kalau frasanya terdengar dari suara PC, misalnya dari teman di Discord, Blip mengabaikannya. Matikan fitur ini dengan `--no-voice`.

Noise mic yang terus-menerus (dengung, desis, kipas) diredam saat clip disimpan. Kalau mau suara mic apa adanya, pakai `--raw-mic`.

## Build sendiri

Butuh Windows 11, [Blood](https://github.com/anomalyco/blood) 0.0.28, LLVM, dan Visual Studio Build Tools (C++ dan Windows SDK). Dari Git Bash:

```sh
./build.sh
./build/blip.exe
```

`voice/bloodvoice.lib` sudah disertakan. Untuk membuatnya ulang, taruh sumber [TinyASR](https://github.com/dkaraush/tinyasr) di folder `tinyasr`, lalu jalankan `cargo build --release` di folder `voice`.

## Terima kasih

- [Crust](https://github.com/kleo6647/Crust), inspirasi aplikasi ini
- [TinyASR](https://github.com/dkaraush/tinyasr) dan Silero VAD untuk pengenalan suara. Lisensinya ada di [voice/LICENSES.txt](voice/LICENSES.txt).
