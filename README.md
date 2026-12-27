# Fear & Hunger: port PSP tidak resmi (hanya kode)

*Unofficial PSP engine for the RPG Maker MV game Fear & Hunger 1.4.1. Code only: no game data is included,
and you need your own legal copy of the game.*

Repositori ini berisi mesin PSP (C) dan alat konversi (Python). **Tidak ada data, gambar, musik, atau
EBOOT jadi di sini.** Kamu harus punya game aslinya sendiri, dan hasil konversinya hanya untuk dipakai sendiri.
Dukung pembuatnya dengan membeli game aslinya.

## Yang dibutuhkan

- Fear & Hunger 1.4.1 versi PC milikmu sendiri (folder `www`)
- Python 3.10+ dengan Pillow
- Linux atau WSL dengan [pspdev](https://github.com/pspdev/pspdev) (freetype, libpng, zlib, bzip2)
- PSP dengan custom firmware, atau PPSSPP

## Cara membangun

```bash
# 1. ubah data, gambar, suara, dan font game (folder game hanya dibaca)
python tools/convert_fh.py "<folder game>/www" out/FEARHUNGER

# 2. bangun mesinnya
make -C engine
make -C engine/crash
cp engine/EBOOT.PBP engine/crash/crash.prx out/FEARHUNGER/
```

Salin `out/FEARHUNGER` ke `PSP/GAME/` di memory stick. Ikon, latar, dan musik menu PSP bersifat opsional:
letakkan buatanmu sendiri di `engine/xmb/` (`ICON0.PNG`, `PIC1.PNG`, `SND0.AT3`).

## Status

Permainan, pertarungan, menu, simpan, dan ending berjalan. Aturannya dicocokkan otomatis dengan game asli,
sebagian besar di PPSSPP. Belum ada: video intro, efek opsi "Filter Effects", dan beberapa slot simpan.
Game belum pernah dimainkan utuh dari awal sampai tamat.

## Hak cipta

- Fear & Hunger © Miro Haverinen / Happy Paintings / orange. Proyek ini tidak dibuat atau didukung olehnya.
- RPG Maker MV dikembangkan oleh KADOKAWA dan Yoji Ojima, diterbitkan oleh Degica.
- PSP adalah merek Sony. Proyek ini tidak berhubungan dengan Sony.
- `engine/third_party/ogg` dan `engine/third_party/tremor` © Xiph.Org Foundation, lisensinya di `COPYING` masing-masing.
- Referensi porting PSP: [universal-ps2-recompiler](https://github.com/SandstoneDev/universal-ps2-recompiler) oleh SandstoneDev.
