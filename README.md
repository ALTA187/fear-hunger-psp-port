# Fear & Hunger: unofficial PSP port (code only)

An unofficial PSP engine for the RPG Maker MV game Fear & Hunger 1.4.1.

This repository contains the PSP engine (C), the conversion tool (Python) and a small Windows app for it (C#). **It contains no game data,
pictures, music or ready-made EBOOT.** You need your own legal copy of the game, and the converted files are
for your personal use only. Please support the developer by buying the original game.

## Requirements

- Your own PC copy of Fear & Hunger 1.4.1 (the `www` folder), encrypted or not
- Python 3.10+ with Pillow
- Linux or WSL with [pspdev](https://github.com/pspdev/pspdev) (freetype, libpng, zlib, bzip2)
- A PSP with custom firmware, or PPSSPP

## Building

```bash
# 1. convert the game's data, pictures, sound and font (the game folder is only read)
python tools/convert_fh.py "<game folder>/www" out/FEARHUNGER

# 2. build the engine
make -C engine
make -C engine/crash
cp engine/EBOOT.PBP engine/crash/crash.prx out/FEARHUNGER/
```

Copy `out/FEARHUNGER` to `PSP/GAME/` on the memory stick. The icon, background and music shown in the PSP menu
are optional: put your own in `engine/xmb/` (`ICON0.PNG`, `PIC1.PNG`, `SND0.AT3`).

### Encrypted copies

RPG Maker MV can encrypt a game's pictures (`.rpgmvp`) and sounds (`.rpgmvo`). Since v1.1.0 the converter opens
them by itself, with the key in your own copy's `data/System.json`. No key is included here. A user has confirmed that
it works with an encrypted Steam copy. If it fails for you, please open an
[issue](https://github.com/ALTA187/fear-hunger-psp-port/issues) with the text from the converter's window. Do not
attach game files.

## Windows converter app

Prefer clicking to typing? [converter](converter) is a small window around the conversion tool: choose your game
folder, press **Convert**, and it makes the complete `FEARHUNGER` folder. Download it from
[Releases](https://github.com/ALTA187/fear-hunger-psp-port/releases), or build it yourself as its
[README](converter/README.md) explains.

## Status

Exploration, battles, menus, saving and the endings work. The game rules were compared with the original game
automatically, mostly in PPSSPP. Since v1.2.0 light, fog and screen tint are drawn by the PSP's graphics chip. In a
test of v1.3.0 on a real PSP Street most maps averaged about 38-50 FPS, battles about 43 and the intro about 30, with
slower moments in between; large maps take 2-4 seconds to load. Not included: the intro video, the effects of the "Filter
Effects" option, and some of the save slots. The game has not yet been played through from start to finish.

## Credits and copyright

- Fear & Hunger © Miro Haverinen / Happy Paintings / orange. This project is not made or endorsed by them.
- RPG Maker MV was developed by KADOKAWA and Yoji Ojima, and published by Degica.
- PSP is a trademark of Sony. This project is not affiliated with Sony.
- `engine/third_party/ogg` and `engine/third_party/tremor` © Xiph.Org Foundation; see the `COPYING` file in each.
- Thanks to [pav1388](https://github.com/pav1388) for testing the v1.2.0 and v1.3.0 changes on a real PSP Street and sending the
  logs behind them.
- PSP porting reference: [universal-ps2-recompiler](https://github.com/SandstoneDev/universal-ps2-recompiler) by SandstoneDev.
