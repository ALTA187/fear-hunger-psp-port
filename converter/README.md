# Fear & Hunger PSP Converter

A small Windows app that turns your own PC copy of Fear & Hunger 1.4.1 into the PSP version. Unofficial, for
personal use only. The app contains no game data.

## Requirements

- Windows 10 or 11
- Python 3.8 or newer with Pillow (`python -m pip install Pillow`)
- Your own copy of Fear & Hunger 1.4.1. Encrypted copies (`.rpgmvp` and `.rpgmvo` files) work too, since v1.1.0
- About 500 MB of free space

## How to use

1. Open `FearHungerPSPConverter.exe`.
2. Under **1**, choose your Fear & Hunger folder. It is only read, never changed.
3. Under **2**, choose where the PSP version should go. A `FEARHUNGER` folder is made there.
4. Press **Convert** and wait for **Done**.
5. Copy the `FEARHUNGER` folder to `PSP/GAME` on the memory stick, or open its `EBOOT.PBP` in PPSSPP.

Encrypted pictures and sounds are opened during the conversion with the key in your own copy's `System.json`.
The app itself contains no key.

Converting again into the same folder keeps your save files. Do not share the converted folder: it contains
the game's data.

## Building the app

The ready-made app is on the Releases page. To build it yourself, build the engine first (see the main README), without putting game
art in `engine/xmb`, then run this in the `converter` folder:

```powershell
powershell -ExecutionPolicy Bypass -File .\build_app.ps1
```

This uses the C# compiler that is part of Windows and makes `FearHungerPSPConverter.exe`.
