# KantoLink — Pokémon: Let's Go! Recomp (Co-op Online, National Dex & Randomizer)

A feature-expanded fork of **[Let's Go Recomp](https://github.com/raulzrrs/letsgo-recomp)** (native Windows static recompilation of *Pokémon: Let's Go, Pikachu!* and *Let's Go, Eevee!*, built on **[LAS Recomp](https://github.com/peiikai/LASRecomp)** by **Peiikai**).

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

**KantoLink** adds **2-player Online Co-op** (shared overworld, synchronized Double Battles against trainers, and online trading), a full **Gen 1–7 National Dex (809 Pokémon + 48 Mega Evolutions)** with all **629 moves animated**, an overhauled **Kanto + National Dex wild encounter distribution**, a **Post-Elite Four Static Legendary / Mythical / Ultra Beast rotation**, a built-in **Randomizer / Randomlocke generator**, and a modern **multi-language desktop launcher (KantoLink)**.

> [!IMPORTANT]
> **No copyrighted game files are included in this repository.**
> You MUST provide your own legally obtained copy of *Pokémon: Let's Go, Pikachu!* (1.0.0) or *Pokémon: Let's Go, Eevee!* (1.0.0), extracted into `exefs` and `romfs` folders from your own Nintendo Switch.
> This is an unofficial fan project and is not affiliated with Nintendo, The Pokémon Company, Game Freak, or Creatures.

> [!WARNING]
> **Work in Progress — Not Fully Playtested!**
> The full game has **not** been playtested from start to finish with all new features enabled. Crashes, visual glitches, softlocks, or network desyncs may still occur. Please back up your saves regularly and report any issues you encounter!

---

## Quick Start (3 Simple Steps — No Coding, Python, or MSYS2 Required)

> **[Download the latest Windows Release (`KantoLink-v0.1.0-windows.zip`) →](https://github.com/Narcisx/pokemonletsgo/releases)**

The pre-built Windows release is **100% self-contained** (includes the standalone launcher, runtime, recompiler, and bundled Zig toolchain — nothing extra to install).

1. **Download & Extract:** Download `KantoLink-v0.1.0-windows.zip` from **[GitHub Releases](https://github.com/Narcisx/pokemonletsgo/releases)** and extract it anywhere (e.g., `C:\Games\KantoLink\`).
2. **Select Your Game Folder:** Double-click **`KantoLink.exe`** → open **Game Setup** → select your extracted *Pokémon: Let's Go!* folder containing `exefs/` and `romfs/`.
   - KantoLink automatically copies the files, packs `romfs.bin`, and compiles `lasgame.dll` in one step *(first-time recompilation takes ~10–50 minutes depending on your CPU; you only do this once)*.
   - *Need `exefs` + `romfs`?* Dump them directly from your Switch using `nxdumptool`, or extract your own dump in Ryujinx (**Right-click game → Extract Data → ExeFS & RomFS**). Raw `.nsp`/`.xci` decryption is intentionally not bundled to stay completely clear of Switch decryption keys.
3. **Click Play!**
   - **Optional — National Dex (Gen 1–7) in 1 Click:** Inside the same **Game Setup** window, point to your extracted *Pokémon Shield* `romfs` folder and decrypted *Pokémon Ultra Sun* `.3ds` ROM, then click **Generate & Install National Dex** (uses KantoLink's built-in Python — no external Python required).

---

## Screenshots

### KantoLink Launcher
<table>
  <tr>
    <td><img src="docs/images/launcher-KantoLink.png" alt="KantoLink Desktop Launcher"></td>
    <td><img src="docs/images/launcher-KantoLink-Coop.png" alt="KantoLink Online Co-op Setup"></td>
  </tr>
</table>

### Online Co-op (Shared Overworld & Synchronized Double Battles)
<table>
  <tr>
    <td><img src="docs/images/coop-game.png" alt="Online Co-op Shared Overworld"></td>
    <td><img src="docs/images/coop-game-battle.png" alt="Online Co-op Double Battle"></td>
  </tr>
  <tr>
    <td><img src="docs/images/coop-game-battle2.png" alt="Online Co-op Double Battle Turn Sync"></td>
    <td><img src="docs/images/coop-game-battle-mega.png" alt="Online Co-op Mega Evolution"></td>
  </tr>
  <tr>
    <td colspan="2" align="center"><img src="docs/images/coop-game-battle3.png" alt="Online Co-op Double Battle Showcase" width="60%"></td>
  </tr>
</table>

### National Dex (Gen 1–7 Battles & Party)
<table>
  <tr>
    <td><img src="docs/images/battle-game.png" alt="National Dex Battle 1"></td>
    <td><img src="docs/images/battle-game2.png" alt="National Dex Battle 2"></td>
  </tr>
  <tr>
    <td colspan="2" align="center"><img src="docs/images/battle-team.png" alt="National Dex Party Screen" width="60%"></td>
  </tr>
</table>

---

## What's New in KantoLink

### 1. Online Co-op (Host / Client — 2 Independent PC Instances)
Each player runs their own `letsgo-recomp` instance with their own save file and team (`runtime/net/`):
- **Shared Overworld (`net_overworld.c`):** Real-time 20 Hz UDP synchronization of position `(x, y, z)`, rotation, map ID, animation state, and **actual trainer appearance/outfit**. Whenever both players are on the same map, each sees the other moving live in the world.
- **Independent Wild Battles (`net_wild.c`):** Wild encounters stay local and independent so you never freeze your partner while catching or training.
- **Synchronized Co-op Double Battles (`net_battle.c`):** When a trainer battle starts, both players enter the same battle as a **Double Battle** using their own parties! The Host sends the trainer ID, RNG seed, and serialized party over TCP; both players pick their own moves each turn and actions are synchronized seamlessly.
- **Online Trading (`net_trade.c`):** Trade Pokémon directly between Host and Client.
- **Easy Networking (`coop.ini`):** Works out of the box over LAN, `127.0.0.1` (localhost testing), or virtual LAN tools such as **ZeroTier**, **Radmin VPN**, **Tailscale**, or **Hamachi** (default TCP/UDP port `7777`).

### 2. National Dex Expansion (Gen 1–7 — 809 Species & 48 Mega Evolutions)
- **Complete National Dex (`national_dex` mod + `runtime/fnhook.c`):** Unlocks all **809 Pokémon** from Generations 1–7, Alolan/regional forms, and **48 Mega Evolutions** (including 33 non-Kanto Mega Evolutions such as Mega Lucario, Mega Garchomp, Mega Gardevoir, Mega Rayquaza, Mega Metagross, etc.).
- **All 629 Moves Animated (`all_moves_fx` mod):** Full battle animations for all 629 moves across Gen 1–7, usable in both normal gameplay and the Randomizer.
- **Overhauled Wild Routes:**
  - Every original Kanto Pokémon remains in its native Kanto route/zone.
  - All **304 non-legendary Gen 2–7 base evolution lines** (**582/582** non-legendary Gen 2–7 species obtainable via catching and evolving) are thematically distributed across 65 Kanto routes, caves, waters, and buildings.
  - Zero legendaries in regular tall grass—legendaries are reserved for their dedicated post-game shrines.
- **Story-Gated Mega Stones:** Poké Marts do **not** sell Mega Stones during the early/mid-game. All **47 Mega Stones** unlock in shops only after you obtain the **Key Stone** (7–8 Gym Badges, right before Viridian Gym).

### 3. Post-Elite Four Static Legendary, Mythical & Ultra Beast Rotation
- Implemented in `runtime/natdex_legendaries.c` (Pikachu 1.0.0):
  - First, Kanto's 4 classic static legendaries (**Articuno** in Seafoam Islands, **Zapdos** in Power Plant, **Moltres** in Victory Road, and **Mewtwo** in Cerulean Cave) appear normally.
  - Once you capture them and defeat the **Elite Four** again, each cleared shrine statically respawns with the **next uncaptured Legendary, Mythical, or Ultra Beast** from a **75-species pool** (**#151 Mew** + all **74 Gen 2–7** Legendaries, Mythicals, and Ultra Beasts).
  - Because the Elite Four can be rematched infinitely, every rematch rotates new static encounters into the 4 shrines until you have caught them all!

### 4. KantoLink Desktop Launcher (`launcher/`)
A modern Windows desktop client (`KantoLink.exe` + Python `pywebview` / Edge WebView2) that manages everything in one place:
- **Multi-Language UI:** First-run language picker (**English / Español**) plus a live language toggle in Settings.
- **6 Isolated Save Slots:** Keep your Main Save (`save-pikachu`) safely separated from up to 5 extra save slots (`saves/slot_2`..`slot_6`).
- **Built-in Randomizer / Randomlocke Generator (`launcher/randomizer.py`):**
  - Randomize wild encounters, trainer teams, level-up movesets, types, base stats, TMs, evolutions, gift/static Pokémon, shops, and the Route 1 starter.
  - Choose between **Kanto (151 + Alola)** or **Full National Dex (809 species)** pools.
  - Generates deterministic **Shareable Seed Codes (`KL1-...`)** for Co-op Randomlocke runs, with automatic in-game seed mismatch warnings!
- **Co-op Manager:** Configure Host/Client mode, target IP, and port without manually editing `coop.ini`.
- **Mod Manager:** Enable/disable and prioritize LayeredFS mods inside `mods/` (`national_dex`, `all_moves_fx`, translations, texture packs, etc.).
- **Graphics, Performance & Controls (`larecomp.ini`):** Up to 4K resolution, 30/60/120 FPS (experimental), Frame Generation (2x/3x/4x), SMAA / TAA / AMD FSR 1 & FSR 3.1, SSAO & GI, 2x UI upscaling, classic wild battles toggle, keyboard/mouse and Switch/Xbox controller layouts.

---

## Requirements

### System Requirements
| Component | Requirement |
|---|---|
| **OS** | Windows 10 or 11 (64-bit) |
| **CPU** | x86-64 with SSE4.2 (AVX2 strongly recommended) |
| **GPU** | Vulkan 1.3 capable GPU |
| **RAM** | ~4 GB while playing (~5.2 GB during initial recompilation) |
| **Disk** | ~6 GB free space |

### Required Game Files (User-Provided)
You must extract your own legally dumped copy of:
- ***Pokémon: Let's Go, Pikachu!* (v1.0.0)** *(primary target for National Dex & Post-E4 Legendary Rotation hooks)*
- or ***Pokémon: Let's Go, Eevee!* (v1.0.0 / v1.0.2)**

Place the extracted `exefs/` and `romfs/` directories inside an `extracted/` folder (or select your extracted folder during setup). `.xci` / `.nsp` files must be extracted first.

---

## Building from Source (Developers Only)

> Regular players do **not** need to follow this section — just download the ready-to-use ZIP from **[GitHub Releases](https://github.com/Narcisx/pokemonletsgo/releases)** and follow the **Quick Start** at the top.

<details>
<summary><strong>Click to expand developer build instructions (MSYS2 / Clang / Python)</strong></summary>

### 1. Prerequisites
- **[MSYS2](https://www.msys2.org/)** (UCRT64 environment) with `clang`, `make`, SDL3, Vulkan SDK / `shaderc`, FFmpeg, etc. — see [docs/COMPILAR-WINDOWS.md](docs/COMPILAR-WINDOWS.md) for the complete package list and compilation steps.
- **Python 3.10+** with `pywebview` (and `pyinstaller` if packaging a standalone `KantoLink.exe`):
  ```powershell
  pip install pywebview pyinstaller
  ```

### 2. Build the Recompiled Runtime
Follow [docs/COMPILAR-WINDOWS.md](docs/COMPILAR-WINDOWS.md) from an MSYS2 UCRT64 shell to generate and compile `build/lasrecomp.exe` (links `-lws2_32` for Winsock2 Co-op networking).

### 3. Run or Package the KantoLink Launcher
Run directly from source with Python:
```powershell
python launcher/app.py
```
Or package a standalone `KantoLink.exe` (zero Python dependency on target PCs) with PyInstaller:
```powershell
pyinstaller --onefile --windowed --name KantoLink --icon launcher/ui/assets/kantolink.ico --add-data "launcher/ui;ui" --paths launcher --collect-all webview --hidden-import runpy --hidden-import argparse --hidden-import concurrent.futures --distpath . launcher/app.py
```

### 4. Building the National Dex Mod via CLI (`mods/national_dex`)
End users can build this directly inside `KantoLink.exe` (**Game Setup**). To run the builder from the command line using your own legally dumped copies of *Let's Go, Pikachu!*, *Pokémon Shield* (extracted `romfs/`), and *Pokémon Ultra Sun* (decrypted `.3ds`):
```powershell
# 1. Generate the 689-entry National Dex manifest (optional, already included in tools/natdex_manifest.json)
python tools/generate_natdex_manifest.py

# 2. Build the complete National Dex mod into mods/national_dex/romfs/
python tools/build_national_dex.py --force --workers 12

# 3. Verify integrity across all 9 mod subsystems (models, Megas, icons, audio, tables, encounters, capture)
python tools/verify_national_dex.py
```
Partial rebuild flags are also supported (`--only-models`, `--only-capture`, `--only-item-icons`). See [docs/NATIONAL_DEX_MOD.md](docs/NATIONAL_DEX_MOD.md) for full technical details.

</details>

---

## Configuration

### Graphics & Gameplay (`larecomp.ini`)
Managed automatically by **KantoLink** (or via **F12** in-game). Key options include:
- `mod = national_dex|all_moves_fx` — active LayeredFS mods
- `fps = 60` — overworld framerate (`30`, `60`, or `120`)
- `wild_battle = 1` — classic wild battles before catching
- `ui2x = 1` — 2x upscaled UI and sharper text
- `aa = smaa` — anti-aliasing (`smaa`, `taa`, `fsr3`)

### Online Co-op (`coop.ini`)
Copy [`coop.ini.example`](coop.ini.example) to `coop.ini` (or configure it directly in KantoLink's **Co-op** tab):
```ini
# mode: off | host | client
mode=host
# ip: Host IP address (only used by client; use 127.0.0.1 for local 2-window testing)
ip=127.0.0.1
# port: TCP/UDP port (default 7777)
port=7777
```
- **Local testing:** Open two instances—one with `mode=host`, one with `mode=client` and `ip=127.0.0.1`.
- **Online with a friend:** Connect both PCs via **ZeroTier / Radmin VPN / Tailscale / Hamachi** (or forward TCP+UDP port `7777` on the Host's router) and enter the Host's IP in the Client's settings.

---

## Known Issues & Limitations

- **Not fully playtested:** The entire campaign has not yet been completed start-to-finish on this build; unexpected crashes or bugs may happen.
- **Pikachu 1.0.0 focus:** Several National Dex & Post-E4 Legendary Rotation hooks are specifically verified for *Let's Go, Pikachu!* 1.0.0.
- **60 / 120 FPS & Frame Generation:** Experimental; battles and captures remain at 30 FPS.
- **Wild battles:** Classic wild battle mode does not split experience yet.
- **Co-op edge cases:** Rapid map transitions or mismatched mod lists/Randomizer seeds can cause visual desyncs; make sure both players use the same mod load order and Randomizer seed (`KL1-...`).

---

## Credits & Acknowledgments

This project would not exist without the incredible work of the original recompiler authors and the open-source community:

- **[Let's Go Recomp](https://github.com/raulzrrs/letsgo-recomp)** by **[@raulzrrs](https://github.com/raulzrrs)** — the original *Pokémon: Let's Go!* static recompilation port, Vulkan renderer, graphics pipeline, F12 menu, and runtime that this project is built directly upon.
- **[LAS Recomp](https://github.com/peiikai/LASRecomp)** by **Peiikai** — the foundational Switch ARM64-to-C static recompiler and HLE runtime.
- **Iván Serrano ([@Vancete](https://github.com/Vancete))** — F12 in-game menu, TAA & FSR 3.1, 2x UI & sharper text, frame generation (2x/3x/4x), 120 FPS & walking fix, skip controller screen, Xbox controller layout, and SSAO Ultra.
- **Pokémon Switch Brasil** — Brazilian Portuguese fan translation used in upstream LayeredFS testing.
- **PKHeX / Project Pokémon** — open documentation of `SAV7b` / `PB7` save and FlatBuffer formats used for save tooling and research.
- **Third-Party Libraries & Tools:**
  - **SDL 3**, **Vulkan Memory Allocator**, **shaderc**, **FFmpeg** (LGPL), **Dear ImGui**, **SMAA**, **AMD FidelityFX (FSR 1 & FSR 3.1)**, **bcdec**, **stb**, **waifu2x-ncnn-vulkan**, **Baloo 2** font (OFL), **Capstone**, **Unicorn**, **PyInstaller**, **Zig**
  - **Winsock2** (Windows networking for Co-op TCP/UDP)
  - **pywebview** & **Microsoft Edge WebView2** (KantoLink desktop launcher UI)
  - **MSYS2 / MinGW-w64 / Clang** (Windows build toolchain)

---

## License

The source code in this repository is licensed under the **[MIT License](LICENSE)**, following Let's Go Recomp and LAS Recomp ([LICENSE-LASRecomp](LICENSE-LASRecomp)). Third-party libraries retain their respective licenses. This repository contains no Nintendo assets and grants no rights to *Pokémon: Let's Go, Pikachu!* or *Pokémon: Let's Go, Eevee!*. *Pokémon* and *Let's Go* are trademarks of Nintendo, Game Freak, and Creatures.
