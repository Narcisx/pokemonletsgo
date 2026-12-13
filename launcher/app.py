"""
KantoLink — Modern Desktop Launcher for Pokémon: Let's Go! (letsgo-recomp)
Manages game launch, Co-op Host/Client networking (coop.ini + IPs), Mods (mods/),
and Graphics/Audio/Control settings (larecomp.ini).
"""

from __future__ import annotations

import ctypes
import hashlib
import json
import os
import re
import secrets
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.request
import zipfile
from pathlib import Path
from typing import Any

import webview

import randomizer

if getattr(sys, "frozen", False):
    BASE_DIR = Path(sys.executable).resolve().parent
    LAUNCHER_DIR = BASE_DIR / "launcher" if (BASE_DIR / "launcher").is_dir() else BASE_DIR
    UI_DIR = Path(getattr(sys, "_MEIPASS", str(LAUNCHER_DIR))) / "ui"
else:
    BASE_DIR = Path(__file__).resolve().parent.parent
    LAUNCHER_DIR = Path(__file__).resolve().parent
    UI_DIR = LAUNCHER_DIR / "ui"
STATE_FILE = LAUNCHER_DIR / "launcher_state.json"
SETTINGS_FILE = BASE_DIR / "larecomp.ini"
COOP_FILE = BASE_DIR / "coop.ini"
MODS_DIR = BASE_DIR / "mods"
SAVES_DIR = BASE_DIR / "saves"
GAME_EXE = BASE_DIR / "build" / "lasrecomp.exe"
EXTRACTED_DIR = BASE_DIR / "extracted"
ICON_PATH = UI_DIR / "assets" / "kantolink.ico"
RANDO_MOD_PREFIX = "_rando_"

DEFAULT_SLOT_DEFS: list[dict[str, Any]] = [
    {"id": "slot_1", "default_name": "Partida Principal", "save_dir": "save-pikachu", "is_main": True},
    {"id": "slot_2", "default_name": "Ranura 2", "save_dir": "saves/slot_2", "is_main": False},
    {"id": "slot_3", "default_name": "Ranura 3", "save_dir": "saves/slot_3", "is_main": False},
    {"id": "slot_4", "default_name": "Ranura 4", "save_dir": "saves/slot_4", "is_main": False},
    {"id": "slot_5", "default_name": "Ranura 5", "save_dir": "saves/slot_5", "is_main": False},
    {"id": "slot_6", "default_name": "Ranura 6", "save_dir": "saves/slot_6", "is_main": False},
]

DEFAULT_SETTINGS: dict[str, Any] = {
    "fullscreen": 0,
    "fps": 60,
    "render_height": 1080,
    "aa": "smaa",
    "taa_sharpness": 0.50,
    "fsr3_sharpness": 0.50,
    "fsr3_preset": "quality",
    "frame_gen": "0",
    "fg_method": "rerender",
    "mod": "",
    "mouse_sens": 1.000,
    "stick_deadzone": 0.15,
    "volume": 1.00,
    "brightness": 1.00,
    "contrast": 1.00,
    "saturation": 1.00,
    "ssao_level": 0,
    "gi_level": 0,
    "mv_objects": 1,
    "ui2x": 1,
    "blur_quality": 1,
    "shadow_filter": "smooth",
    "reverb": 1,
    "movie_audio": 1,
    "show_fps": 0,
    "resolution": "match",
    "render_thread": 1,
    "vertex_read": "auto",
    "dpad_move": 0,
    "wild_battle": 1,
    "classic_catch": 1,
    "skip_controller": 1,
    "game_lang": "es",
    "pad_layout": "switch",
}

KNOWN_MOD_DESCRIPTIONS: dict[str, str] = {
    "national_dex": "Pokédex Nacional completa (809 especies + 48 Megaevoluciones), rutas temáticas de Kanto + NatDex y Megapiedras en tienda tras conseguir la Piedra Activadora (7 medallas).",
    "all_moves_fx": "Animaciones de combate completas para los 629 movimientos (incluyendo todos los ataques de Gen 2-7 en modo normal y Randomizer).",
    "test_new_megas": "Mod de pruebas para nuevas Megaevoluciones y Pokémon de NatDex: todas las 47 Megapiedras gratis (0₽) en todas las tiendas desde el inicio y todos los Pokémon con nueva Mega + Pokémon nuevos (Gen 2-7) en las primeras rutas.",
}

CHANGELOG_ENTRIES = [
    {
        "version": "v0.9.7",
        "date": "12 dic 2026",
        "tag": "Nuevo",
        "title": "Rutas Kanto + NatDex, Tiendas con Progresión, 629 Ataques Animados e Idioma",
        "summary": "Equilibrio natural de rutas y Megapiedras, animaciones para todos los movimientos, sincronización de apariencia en Co-op y selector de idioma en KantoLink.",
        "bullets": [
            "Rutas limpias: cada Pokémon de Kanto vuelve a su ruta original + 154 especies temáticas de Gen 2-7 repartidas por biomas.",
            "Megapiedras en tienda desbloqueadas tras la 7ª Medalla (al conseguir la Piedra Activadora antes del Gimnasio de Ciudad Verde).",
            "Animaciones completas para los 629 movimientos en combate (normal y Randomizer).",
            "Cooperativo: cada jugador ve el aspecto y ropa real elegida por su compañero en pantalla.",
            "KantoLink ahora incluye selector de idioma inicial (Español / English) y cambio en vivo desde Ajustes.",
        ],
    },
    {
        "version": "v0.9.6",
        "date": "12 dic 2026",
        "tag": "Nuevo",
        "title": "Múltiples Partidas (6 Slots) + Randomizer Randomlocke & Co-op",
        "summary": "Gestiona hasta 6 ranuras de guardado independientes y crea partidas Randomlocke totalmente personalizables compatibles con Cooperativo.",
        "bullets": [
            "6 Slots de guardado aislados: tu Partida Principal queda siempre protegida intacta.",
            "Randomizer completo (solo en slots vacíos): salvajes, entrenadores, ataques por nivel, tipos, stats, MTs, evoluciones, regalos/estáticos, tiendas e inicial en Ruta 1.",
            "Selector de Pokédex Kanto (151 + Alola) o Pokédex Nacional completa (809 especies).",
            "Código de Semilla determinista (KL1-...) para compartir con tu amigo en Co-op + aviso automático dentro del juego si las semillas no coinciden.",
            "Fix de Combates Salvajes: el botón Capturar tras derrotar al Pokémon ya funciona correctamente sin huir.",
        ],
    },
    {
        "version": "v0.9.5",
        "date": "11 dic 2026",
        "tag": "Nuevo",
        "title": "KantoLink — Launcher & Gestor Cooperativo",
        "summary": "Cliente de escritorio con gestión de Host/Cliente, detección automática de IP (VPN, LAN y Pública), gestor de Mods y ajustes gráficos.",
        "bullets": [
            "Selector rápido de modo Offline, Host y Cliente sincronizado con coop.ini.",
            "Detección automática de IPs (Radmin VPN, ZeroTier, LAN e Internet) con copia rápida y test TCP.",
            "Instalador visual de Mods (.zip o carpeta) con activación y orden de prioridad.",
            "Panel completo de ajustes de larecomp.ini sin sobrescribir tus controles personalizados.",
        ],
    },
    {
        "version": "v0.9.4",
        "date": "11 dic 2026",
        "tag": "Co-op",
        "title": "Mundo Salvaje Compartido (Host-Authoritative)",
        "summary": "Los Pokémon salvajes del mapa se sincronizan 1:1 entre Host y Cliente en tiempo real.",
        "bullets": [
            "Spawns, posiciones en movimiento y despawns compartidos entre ambos jugadores.",
            "Cuando un jugador toca o captura un Pokémon salvaje, desaparece instantáneamente para el otro.",
            "Reconciliación 1:1 en el cliente para evitar duplicados o desincronizaciones al cambiar de mapa.",
        ],
    },
    {
        "version": "v0.9.3",
        "date": "11 dic 2026",
        "tag": "Co-op",
        "title": "Pokémon Seguidor Sincronizado",
        "summary": "Cada jugador ve en el mapa el Pokémon real que el compañero ha sacado de su Poké Ball.",
        "bullets": [
            "Paquete dedicado PKT_FOLLOW_POKE sincronizando especie, forma, género y estado shiny.",
            "Actualización automática al cambiar de compañero o entrar al mismo mapa.",
        ],
    },
    {
        "version": "v0.9.2",
        "date": "11 dic 2026",
        "tag": "Mods",
        "title": "Pokédex Nacional 809 + 48 Megas e Iconos",
        "summary": "Soporte completo de especies nacionales, megapiedras con iconos en mochila/combate y fixes de captura.",
        "bullets": [
            "Iconos dedicados para todas las megapiedras nuevas en bolsa y bolsillo de combate.",
            "Corrección de aros de captura atravesando modelos, texturas y animaciones de movimiento.",
            "Fix del crash al usar Bayas Frambu y objetos durante la captura.",
        ],
    },
    {
        "version": "v0.9.0",
        "date": "09 dic 2026",
        "tag": "Co-op",
        "title": "Overworld Compartido, Combates Dobles, PvP e Intercambios",
        "summary": "Base de red Winsock2 (TCP + UDP 20Hz) para jugar la aventura de Kanto entre 2 PCs.",
        "bullets": [
            "Posición, rotación y animación del jugador remoto a 20Hz cuando ambos comparten mapa.",
            "Combates contra entrenadores en formato Doble Cooperativo con sincronización de equipos y turnos.",
            "Soporte integrado para intercambios online y combates PvP entre ambas instancias.",
        ],
    },
]


# ---------------------------------------------------------------------------
# Config & State Helpers
# ---------------------------------------------------------------------------

def load_launcher_state() -> dict[str, Any]:
    default = {
        "playtime_seconds": 0,
        "theme": "pikachu",  # pikachu | eevee | kanto
        "hide_ips": False,
        "ui_lang": None,  # None = ask on first run, "es" | "en"
        "recent_ips": [],
        "last_played": None,
        "active_slot_id": "slot_1",
        "slot_names": {},
    }
    if not STATE_FILE.exists():
        return default
    try:
        data = json.loads(STATE_FILE.read_text(encoding="utf-8"))
        for k, v in default.items():
            data.setdefault(k, v)
        if not isinstance(data.get("slot_names"), dict):
            data["slot_names"] = {}
        return data
    except Exception:
        return default


def save_launcher_state(state: dict[str, Any]) -> None:
    try:
        STATE_FILE.parent.mkdir(parents=True, exist_ok=True)
        STATE_FILE.write_text(json.dumps(state, indent=2, ensure_ascii=False), encoding="utf-8")
    except Exception:
        pass


def parse_larecomp_ini() -> tuple[list[tuple[str | None, str]], dict[str, str]]:
    """
    Returns (lines_list, key_values_dict).
    lines_list holds (key_or_None, raw_line_without_newline) so comments & unknown keys
    (like bind_pad_* / bind_key_*) are preserved verbatim when writing back.
    """
    lines: list[tuple[str | None, str]] = []
    kv: dict[str, str] = {}
    if not SETTINGS_FILE.exists():
        return lines, kv

    raw = SETTINGS_FILE.read_text(encoding="utf-8", errors="replace").splitlines()
    for line in raw:
        stripped = line.strip()
        if not stripped or stripped.startswith("#") or stripped.startswith(";"):
            lines.append((None, line))
            continue
        if "=" in line:
            k, v = line.split("=", 1)
            key = k.strip()
            val = v.strip()
            kv[key] = val
            lines.append((key, line))
        else:
            lines.append((None, line))
    return lines, kv


def read_settings_dict() -> dict[str, Any]:
    _, kv = parse_larecomp_ini()
    out = dict(DEFAULT_SETTINGS)

    def as_int(key: str, default: int) -> int:
        try:
            return int(float(kv.get(key, default)))
        except Exception:
            return default

    def as_float(key: str, default: float) -> float:
        try:
            return float(kv.get(key, default))
        except Exception:
            return default

    int_keys = [
        "fullscreen", "fps", "render_height", "ssao_level", "gi_level",
        "mv_objects", "ui2x", "blur_quality", "reverb", "movie_audio",
        "show_fps", "render_thread", "dpad_move", "wild_battle", "classic_catch", "skip_controller",
    ]
    float_keys = [
        "taa_sharpness", "fsr3_sharpness", "mouse_sens", "stick_deadzone",
        "volume", "brightness", "contrast", "saturation",
    ]
    str_keys = [
        "aa", "fsr3_preset", "frame_gen", "fg_method", "mod",
        "shadow_filter", "resolution", "vertex_read", "game_lang", "pad_layout",
    ]

    for k in int_keys:
        out[k] = as_int(k, DEFAULT_SETTINGS[k])
    for k in float_keys:
        out[k] = round(as_float(k, DEFAULT_SETTINGS[k]), 3)
    for k in str_keys:
        if k in kv:
            out[k] = kv[k]
    return out


def format_ini_value(key: str, val: Any) -> str:
    if key in ("mouse_sens",):
        return f"{float(val):.3f}"
    if key in ("taa_sharpness", "fsr3_sharpness", "stick_deadzone", "volume", "brightness", "contrast", "saturation"):
        return f"{float(val):.2f}"
    if isinstance(val, bool):
        return "1" if val else "0"
    return str(val)


def write_larecomp_ini_updates(updates: dict[str, Any]) -> None:
    lines, _ = parse_larecomp_ini()

    # Keep `smaa` synced with `aa`, matching runtime/settings.c
    normalized: dict[str, str] = {}
    for k, v in updates.items():
        normalized[k] = format_ini_value(k, v)
    if "aa" in normalized:
        normalized["smaa"] = "0" if normalized["aa"] == "off" else "1"

    if not lines:
        lines = [(None, "# Let's Go Recomp settings (managed by KantoLink)")]

    written: set[str] = set()
    new_lines: list[str] = []
    bind_lines: list[str] = []

    for key, raw_line in lines:
        if key is not None and (key.startswith("bind_pad_") or key.startswith("bind_key_")):
            bind_lines.append(raw_line)
            continue
        if key is not None and key in normalized:
            new_lines.append(f"{key} = {normalized[key]}")
            written.add(key)
        else:
            new_lines.append(raw_line)

    # Append any keys that weren't present yet (before bind_* lines)
    for key, val_str in normalized.items():
        if key not in written:
            new_lines.append(f"{key} = {val_str}")

    new_lines.extend(bind_lines)
    SETTINGS_FILE.write_text("\n".join(new_lines) + "\n", encoding="utf-8")


def read_coop_ini() -> dict[str, Any]:
    cfg = {"mode": "off", "ip": "127.0.0.1", "port": 7777}
    if not COOP_FILE.exists():
        return cfg
    try:
        for line in COOP_FILE.read_text(encoding="utf-8", errors="replace").splitlines():
            s = line.strip()
            if not s or s.startswith("#") or s.startswith(";") or "=" not in s:
                continue
            k, v = s.split("=", 1)
            k = k.strip().lower()
            v = v.strip()
            if k == "mode" and v.lower() in ("off", "host", "client"):
                cfg["mode"] = v.lower()
            elif k == "ip" and v:
                cfg["ip"] = v
            elif k == "port":
                try:
                    p = int(v)
                    if 1 <= p <= 65535:
                        cfg["port"] = p
                except ValueError:
                    pass
    except Exception:
        pass
    return cfg


def write_coop_ini(mode: str, ip: str, port: int) -> dict[str, Any]:
    mode_clean = mode.strip().lower()
    if mode_clean not in ("off", "host", "client"):
        mode_clean = "off"
    ip_clean = (ip or "127.0.0.1").strip()
    if not ip_clean:
        ip_clean = "127.0.0.1"
    try:
        port_clean = max(1, min(65535, int(port)))
    except Exception:
        port_clean = 7777

    content = (
        "# KantoLink Co-op configuration (read by letsgo-recomp)\n"
        f"mode={mode_clean}\n"
        f"ip={ip_clean}\n"
        f"port={port_clean}\n"
    )
    COOP_FILE.write_text(content, encoding="utf-8")
    return {"mode": mode_clean, "ip": ip_clean, "port": port_clean}


# ---------------------------------------------------------------------------
# Network / IP Detection
# ---------------------------------------------------------------------------

def _classify_adapter(name: str, ip: str) -> tuple[str, int]:
    """Return (category_label, sort_priority). Lower priority = shown first."""
    low = name.lower()
    if "radmin" in low or ip.startswith("26."):
        return ("VPN (Radmin)", 1)
    if "zerotier" in low:
        return ("VPN (ZeroTier)", 1)
    if "tailscale" in low or (ip.startswith("100.") and 64 <= int(ip.split(".")[1]) <= 127):
        return ("VPN (Tailscale)", 1)
    if "hamachi" in low or ip.startswith("25."):
        return ("VPN (Hamachi)", 1)
    if any(w in low for w in ("vpn", "wireguard", "openvpn", "wintun", "tun")):
        return ("VPN / Túnel", 2)
    if any(w in low for w in ("vethernet", "virtual", "vmware", "virtualbox", "wsl", "hyper-v", "docker")):
        return ("Virtual", 5)
    if any(w in low for w in ("wi-fi", "wifi", "wireless", "inalámbric")):
        return ("LAN (Wi-Fi)", 3)
    if any(w in low for w in ("ethernet", "realtek", "intel", "killer")):
        return ("LAN (Ethernet)", 3)
    return ("Red Local", 4)


def get_local_network_interfaces() -> list[dict[str, Any]]:
    """Parse Windows ipconfig output reliably (English & Spanish locales) + socket fallback."""
    found: dict[str, dict[str, Any]] = {}

    try:
        creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        res = subprocess.run(
            ["ipconfig"],
            capture_output=True,
            timeout=4,
            creationflags=creationflags,
        )
        # Try oem/cp850 first on Windows Spanish, then utf-8/latin-1
        raw_bytes = res.stdout
        text = None
        for enc in ("cp850", "utf-8", "cp1252", "latin-1"):
            try:
                text = raw_bytes.decode(enc)
                break
            except Exception:
                continue
        if text:
            current_adapter = "Adaptador"
            for line in text.splitlines():
                if not line.strip():
                    continue
                # Adapter header lines are not indented and end with ':'
                if not line[0].isspace() and line.rstrip().endswith(":"):
                    header = line.rstrip()[:-1].strip()
                    for prefix in (
                        "Adaptador de Ethernet ",
                        "Adaptador de LAN inalámbrica ",
                        "Adaptador de túnel ",
                        "Ethernet adapter ",
                        "Wireless LAN adapter ",
                        "Unknown adapter ",
                        "Tunnel adapter ",
                    ):
                        if header.startswith(prefix):
                            header = header[len(prefix):]
                            break
                    current_adapter = header
                    continue

                # Match IPv4 line
                if "ipv4" in line.lower():
                    m = re.search(r"(\d{1,3}(?:\.\d{1,3}){3})", line)
                    if m:
                        ip = m.group(1)
                        if ip.startswith("127.") or ip.startswith("169.254."):
                            continue
                        cat, prio = _classify_adapter(current_adapter, ip)
                        found[ip] = {
                            "ip": ip,
                            "adapter": current_adapter,
                            "category": cat,
                            "priority": prio,
                            "is_vpn": prio <= 2,
                        }
    except Exception:
        pass

    # Primary routing IP fallback via UDP connect (no packets actually sent)
    primary_ip = None
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.settimeout(1.0)
        s.connect(("8.8.8.8", 80))
        primary_ip = s.getsockname()[0]
        s.close()
    except Exception:
        pass

    if primary_ip and primary_ip not in found and not primary_ip.startswith("127."):
        found[primary_ip] = {
            "ip": primary_ip,
            "adapter": "Interfaz principal",
            "category": "Red Local (LAN)",
            "priority": 3,
            "is_vpn": False,
        }

    items = list(found.values())
    # Mark primary LAN
    for item in items:
        item["is_primary"] = (item["ip"] == primary_ip)
    items.sort(key=lambda x: (x["priority"], not x["is_primary"], x["adapter"].lower()))
    return items


def fetch_public_ip_sync() -> str | None:
    urls = [
        "https://api.ipify.org",
        "https://checkip.amazonaws.com",
        "https://ifconfig.me/ip",
    ]
    for url in urls:
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "KantoLink/1.0"})
            with urllib.request.urlopen(req, timeout=3.5) as resp:
                ip = resp.read().decode("utf-8", errors="ignore").strip()
                if re.fullmatch(r"\d{1,3}(?:\.\d{1,3}){3}", ip):
                    return ip
        except Exception:
            continue
    return None


# ---------------------------------------------------------------------------
# Mod Scanning & Install Helpers
# ---------------------------------------------------------------------------

def _find_romfs_dir(mod_root: Path, max_depth: int = 4) -> Path | None:
    """Matches runtime/mods.c lookup: romfs/ up to depth 4."""
    def walk(p: Path, depth: int) -> Path | None:
        if depth > max_depth:
            return None
        try:
            for entry in p.iterdir():
                if not entry.is_dir():
                    continue
                if entry.name.lower() == "romfs":
                    return entry
            for entry in p.iterdir():
                if entry.is_dir() and not entry.name.startswith("."):
                    res = walk(entry, depth + 1)
                    if res is not None:
                        return res
        except Exception:
            return None
        return None
    return walk(mod_root, 0)


def _mod_stats(mod_root: Path) -> tuple[int, int]:
    file_count = 0
    total_bytes = 0
    for root, _, files in os.walk(mod_root):
        for fn in files:
            file_count += 1
            try:
                total_bytes += (Path(root) / fn).stat().st_size
            except OSError:
                pass
    return file_count, total_bytes


def _read_mod_meta(mod_root: Path) -> dict[str, str]:
    meta = {
        "title": mod_root.name.replace("_", " ").replace("-", " ").title(),
        "description": KNOWN_MOD_DESCRIPTIONS.get(
            mod_root.name.lower(),
            "Mod de contenido RomFS para Pokémon: Let's Go.",
        ),
        "version": "",
        "author": "",
    }
    meta_file = mod_root / "mod.json"
    if meta_file.exists():
        try:
            d = json.loads(meta_file.read_text(encoding="utf-8"))
            for k in ("title", "description", "version", "author"):
                if isinstance(d.get(k), str) and d[k].strip():
                    meta[k] = d[k].strip()
        except Exception:
            pass
    return meta


def _sanitize_mod_folder_name(name: str) -> str:
    clean = re.sub(r"[^a-zA-Z0-9_\-. ]+", "", name).strip()
    clean = re.sub(r"\s+", "_", clean)
    clean = clean.strip(".")
    return clean or "custom_mod"


# ---------------------------------------------------------------------------
# Launcher API exposed to JS (window.pywebview.api)
# ---------------------------------------------------------------------------

class KantoLinkAPI:
    def __init__(self) -> None:
        self._window: webview.Window | None = None
        self._is_maximized = False
        self._state = load_launcher_state()
        self._public_ip: str | None = None
        self._public_ip_loading = False
        self._game_procs: list[dict[str, Any]] = []
        self._lock = threading.Lock()
        self._stop_event = threading.Event()
        self._natdex_job: dict[str, Any] = {
            "running": False,
            "done": False,
            "ok": False,
            "error": "",
            "log": [],
        }
        self._import_job: dict[str, Any] = {
            "running": False,
            "done": False,
            "ok": False,
            "error": "",
            "copied_mb": 0.0,
            "total_mb": 0.0,
            "pct": 0,
            "stage": "",
            "detail": "",
        }

        # Background thread to monitor running game processes and track playtime
        self._monitor_thread = threading.Thread(target=self._monitor_loop, daemon=True)
        self._monitor_thread.start()

        # Pre-fetch public IP in background so Cooperativo tab opens instantaneously
        threading.Thread(target=self._refresh_public_ip_bg, daemon=True).start()

    def attach_window(self, window: webview.Window) -> None:
        self._window = window

    def shutdown(self) -> None:
        self._stop_event.set()
        save_launcher_state(self._state)

    def _refresh_public_ip_bg(self) -> None:
        self._public_ip_loading = True
        ip = fetch_public_ip_sync()
        if ip:
            self._public_ip = ip
        self._public_ip_loading = False

    def _monitor_loop(self) -> None:
        last_tick = time.time()
        save_counter = 0
        while not self._stop_event.wait(2.0):
            now = time.time()
            dt = now - last_tick
            last_tick = now

            with self._lock:
                alive = []
                for entry in self._game_procs:
                    if entry["proc"].poll() is None:
                        alive.append(entry)
                self._game_procs = alive
                running_count = len(alive)

            if running_count > 0:
                self._state["playtime_seconds"] = int(self._state.get("playtime_seconds", 0) + round(dt))
                save_counter += 1
                if save_counter >= 5:
                    save_launcher_state(self._state)
                    save_counter = 0
            elif save_counter > 0:
                save_launcher_state(self._state)
                save_counter = 0

    # --- Window Controls ---

    def window_minimize(self) -> None:
        if self._window:
            self._window.minimize()

    def window_toggle_maximize(self) -> bool:
        if not self._window:
            return False
        if self._is_maximized:
            self._window.restore()
            self._is_maximized = False
        else:
            self._window.maximize()
            self._is_maximized = True
        return self._is_maximized

    def window_close(self) -> None:
        self.shutdown()
        if self._window:
            self._window.destroy()

    # --- Bootstrap / Dashboard ---

    def get_initial_data(self) -> dict[str, Any]:
        settings = read_settings_dict()
        coop = read_coop_ini()
        mods = self.list_mods()
        net = self.get_network_info(refresh_public=False)
        slots_data = self.list_slots()
        return {
            "app_version": "0.9.7",
            "game_ready": GAME_EXE.exists(),
            "extracted_ready": EXTRACTED_DIR.exists(),
            "game_exe_path": str(GAME_EXE),
            "workspace_path": str(BASE_DIR),
            "settings": settings,
            "coop": coop,
            "mods": mods,
            "slots_data": slots_data,
            "network": net,
            "state": {
                "playtime_seconds": int(self._state.get("playtime_seconds", 0)),
                "theme": self._state.get("theme", "pikachu"),
                "hide_ips": bool(self._state.get("hide_ips", False)),
                "ui_lang": self._state.get("ui_lang"),
                "recent_ips": list(self._state.get("recent_ips", [])),
                "last_played": self._state.get("last_played"),
            },
            "running": self.get_game_status(),
            "changelog": CHANGELOG_ENTRIES,
        }

    def set_ui_pref(self, key: str, value: Any) -> dict[str, Any]:
        if key in ("theme", "hide_ips"):
            self._state[key] = value
            save_launcher_state(self._state)
        elif key == "ui_lang" and value in ("es", "en"):
            self._state["ui_lang"] = value
            save_launcher_state(self._state)
        return {"ok": True}

    def get_game_status(self) -> dict[str, Any]:
        with self._lock:
            alive = [e for e in self._game_procs if e["proc"].poll() is None]
            self._game_procs = alive
            instances = [
                {"pid": e["proc"].pid, "role": e["role"], "started_at": e["started_at"]}
                for e in alive
            ]
        return {
            "count": len(instances),
            "instances": instances,
            "playtime_seconds": int(self._state.get("playtime_seconds", 0)),
        }

    # --- Co-op & Networking ---

    def get_network_info(self, refresh_public: bool = False) -> dict[str, Any]:
        if refresh_public:
            ip = fetch_public_ip_sync()
            if ip:
                self._public_ip = ip

        interfaces = get_local_network_interfaces()
        recommended_ip = None
        for iface in interfaces:
            if iface["is_vpn"]:
                recommended_ip = iface["ip"]
                break
        if not recommended_ip and interfaces:
            recommended_ip = interfaces[0]["ip"]
        if not recommended_ip:
            recommended_ip = "127.0.0.1"

        return {
            "interfaces": interfaces,
            "public_ip": self._public_ip,
            "public_ip_loading": self._public_ip_loading,
            "recommended_ip": recommended_ip,
            "hostname": socket.gethostname(),
        }

    def save_coop_config(self, mode: str, ip: str, port: int) -> dict[str, Any]:
        saved = write_coop_ini(mode, ip, port)
        # Remember non-localhost client IPs in recent history
        if saved["mode"] == "client" and saved["ip"] not in ("127.0.0.1", "localhost", ""):
            rec = [x for x in self._state.get("recent_ips", []) if x != saved["ip"]]
            rec.insert(0, saved["ip"])
            self._state["recent_ips"] = rec[:6]
            save_launcher_state(self._state)
        return {
            "ok": True,
            "coop": saved,
            "recent_ips": list(self._state.get("recent_ips", [])),
        }

    def test_tcp_connection(self, ip: str, port: int) -> dict[str, Any]:
        target_ip = (ip or "127.0.0.1").strip()
        try:
            target_port = int(port)
        except Exception:
            target_port = 7777

        t0 = time.perf_counter()
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.settimeout(2.2)
        try:
            s.connect((target_ip, target_port))
            ms = round((time.perf_counter() - t0) * 1000.0, 1)
            s.close()
            return {
                "ok": True,
                "reachable": True,
                "latency_ms": ms,
                "message": f"¡Sala encontrada en {target_ip}:{target_port}! Latencia: {ms} ms",
            }
        except socket.timeout:
            return {
                "ok": True,
                "reachable": False,
                "message": f"Tiempo agotado conectando a {target_ip}:{target_port}. Comprueba que el Host tenga el juego abierto y el puerto/VPN activos.",
            }
        except ConnectionRefusedError:
            return {
                "ok": True,
                "reachable": False,
                "message": f"Conexión rechazada en {target_ip}:{target_port}. El equipo responde, pero el Host aún no ha abierto el juego en modo Host.",
            }
        except Exception as e:
            return {
                "ok": False,
                "reachable": False,
                "message": f"No se pudo conectar a {target_ip}:{target_port}: {e}",
            }
        finally:
            try:
                s.close()
            except Exception:
                pass

    def check_local_port_listening(self, port: int = 7777) -> dict[str, Any]:
        try:
            p = int(port)
        except Exception:
            p = 7777
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.settimeout(0.4)
        try:
            s.connect(("127.0.0.1", p))
            s.close()
            return {"listening": True, "port": p}
        except Exception:
            return {"listening": False, "port": p}

    # --- Settings (larecomp.ini) ---

    def get_settings(self) -> dict[str, Any]:
        return read_settings_dict()

    def save_settings(self, payload: dict[str, Any]) -> dict[str, Any]:
        allowed = set(DEFAULT_SETTINGS.keys()) - {"mod"}
        updates = {k: v for k, v in payload.items() if k in allowed}
        write_larecomp_ini_updates(updates)
        return {"ok": True, "settings": read_settings_dict()}

    def apply_graphics_preset(self, preset: str) -> dict[str, Any]:
        presets = {
            "performance": {
                "fps": 60, "render_height": 720, "resolution": "match",
                "aa": "smaa", "ssao_level": 0, "gi_level": 0,
                "shadow_filter": "bilinear", "ui2x": 0,
            },
            "balanced": {
                "fps": 60, "render_height": 1080, "resolution": "match",
                "aa": "smaa", "ssao_level": 2, "gi_level": 1,
                "shadow_filter": "smooth", "ui2x": 1,
            },
            "ultra": {
                "fps": 60, "render_height": 1440, "resolution": "2x",
                "aa": "fsr3", "fsr3_preset": "quality", "ssao_level": 3, "gi_level": 2,
                "shadow_filter": "smooth", "ui2x": 1,
            },
        }
        chosen = presets.get(preset)
        if not chosen:
            return {"ok": False, "error": "Preset no reconocido"}
        write_larecomp_ini_updates(chosen)
        return {"ok": True, "settings": read_settings_dict()}

    # --- Mods Manager ---

    def _get_active_mod_list(self) -> list[str]:
        s = read_settings_dict()
        raw = str(s.get("mod", "") or "").strip()
        if not raw:
            return []
        return [m.strip() for m in raw.split("|") if m.strip() and not m.strip().startswith(RANDO_MOD_PREFIX)]

    def _save_active_mod_list(self, mod_names: list[str]) -> None:
        # Preserve order, drop duplicates and internal _rando_ mods
        dedup: list[str] = []
        for m in mod_names:
            if m and not m.startswith(RANDO_MOD_PREFIX) and m not in dedup:
                dedup.append(m)
        write_larecomp_ini_updates({"mod": "|".join(dedup)})

    def list_mods(self) -> list[dict[str, Any]]:
        MODS_DIR.mkdir(parents=True, exist_ok=True)
        active_order = self._get_active_mod_list()
        active_index = {name: i for i, name in enumerate(active_order)}

        mods: list[dict[str, Any]] = []
        for entry in sorted(MODS_DIR.iterdir(), key=lambda p: p.name.lower()):
            if not entry.is_dir() or entry.name.startswith(".") or entry.name.startswith(RANDO_MOD_PREFIX):
                continue
            romfs = _find_romfs_dir(entry)
            file_count, total_bytes = _mod_stats(entry)
            meta = _read_mod_meta(entry)
            enabled = entry.name in active_index
            mods.append({
                "id": entry.name,
                "title": meta["title"],
                "description": meta["description"],
                "version": meta["version"],
                "author": meta["author"],
                "enabled": enabled,
                "priority": active_index.get(entry.name, 9999),
                "has_romfs": romfs is not None,
                "romfs_rel": str(romfs.relative_to(entry)) if romfs else "",
                "file_count": file_count,
                "size_mb": round(total_bytes / (1024 * 1024), 2),
                "path": str(entry),
            })

        # Enabled mods first by priority, then disabled alphabetically
        mods.sort(key=lambda m: (not m["enabled"], m["priority"], m["id"].lower()))
        return mods

    def toggle_mod(self, mod_id: str, enabled: bool) -> dict[str, Any]:
        active = self._get_active_mod_list()
        if enabled:
            if mod_id == "test_new_megas":
                # Overlay mod: always place ahead of national_dex so its 0₽ Mega Stones & test spawns win
                active = [m for m in active if m != mod_id]
                active.insert(0, mod_id)
                if "national_dex" not in active and (MODS_DIR / "national_dex").is_dir():
                    active.append("national_dex")
            elif mod_id not in active:
                active.append(mod_id)
        else:
            active = [m for m in active if m != mod_id]
        self._save_active_mod_list(active)
        return {"ok": True, "mods": self.list_mods()}

    def move_mod(self, mod_id: str, direction: int) -> dict[str, Any]:
        """direction: -1 (up / higher priority), +1 (down / lower priority)"""
        active = self._get_active_mod_list()
        if mod_id not in active:
            return {"ok": False, "mods": self.list_mods()}
        idx = active.index(mod_id)
        new_idx = idx + (-1 if direction < 0 else 1)
        if 0 <= new_idx < len(active):
            active[idx], active[new_idx] = active[new_idx], active[idx]
            self._save_active_mod_list(active)
        return {"ok": True, "mods": self.list_mods()}

    def add_mod_zip(self) -> dict[str, Any]:
        if not self._window:
            return {"ok": False, "error": "Ventana no inicializada"}
        dlg_type = getattr(getattr(webview, "FileDialog", None), "OPEN", None) or webview.OPEN_DIALOG
        result = self._window.create_file_dialog(
            dlg_type,
            allow_multiple=False,
            file_types=("Archivos ZIP de Mods (*.zip)", "Todos los archivos (*.*)"),
        )
        if not result:
            return {"ok": False, "cancelled": True}

        zip_path = Path(result[0])
        if not zip_path.exists() or not zipfile.is_zipfile(zip_path):
            return {"ok": False, "error": "El archivo seleccionado no es un .zip válido."}

        MODS_DIR.mkdir(parents=True, exist_ok=True)
        mod_name = _sanitize_mod_folder_name(zip_path.stem)
        target_dir = MODS_DIR / mod_name
        suffix = 2
        while target_dir.exists():
            target_dir = MODS_DIR / f"{mod_name}_{suffix}"
            suffix += 1

        tmp_dir = MODS_DIR / f".tmp_extract_{int(time.time() * 1000)}"
        try:
            tmp_dir.mkdir(parents=True, exist_ok=True)
            with zipfile.ZipFile(zip_path, "r") as zf:
                for member in zf.infolist():
                    dest = (tmp_dir / member.filename).resolve()
                    if not str(dest).startswith(str(tmp_dir.resolve())):
                        raise ValueError("Ruta insegura detectada dentro del archivo ZIP.")
                zf.extractall(tmp_dir)

            # Flatten single top-level directory if it doesn't itself equal 'romfs' or 'atmosphere'
            top_entries = [p for p in tmp_dir.iterdir() if p.name != "__MACOSX"]
            if (
                len(top_entries) == 1
                and top_entries[0].is_dir()
                and top_entries[0].name.lower() not in ("romfs", "atmosphere", "contents")
            ):
                src_move = top_entries[0]
            else:
                src_move = tmp_dir

            shutil.move(str(src_move), str(target_dir))
            if tmp_dir.exists():
                shutil.rmtree(tmp_dir, ignore_errors=True)

            # Auto-enable newly installed mod if it has a valid romfs
            has_romfs = _find_romfs_dir(target_dir) is not None
            if has_romfs:
                active = self._get_active_mod_list()
                if target_dir.name not in active:
                    active.append(target_dir.name)
                    self._save_active_mod_list(active)

            return {
                "ok": True,
                "mod_id": target_dir.name,
                "has_romfs": has_romfs,
                "mods": self.list_mods(),
            }
        except Exception as e:
            if tmp_dir.exists():
                shutil.rmtree(tmp_dir, ignore_errors=True)
            if target_dir.exists():
                shutil.rmtree(target_dir, ignore_errors=True)
            return {"ok": False, "error": f"Error al instalar el mod: {e}"}

    def add_mod_folder(self) -> dict[str, Any]:
        if not self._window:
            return {"ok": False, "error": "Ventana no inicializada"}
        dlg_type = getattr(getattr(webview, "FileDialog", None), "FOLDER", None) or webview.FOLDER_DIALOG
        result = self._window.create_file_dialog(dlg_type)
        if not result:
            return {"ok": False, "cancelled": True}

        src_dir = Path(result[0])
        if not src_dir.is_dir():
            return {"ok": False, "error": "La carpeta seleccionada no existe."}

        MODS_DIR.mkdir(parents=True, exist_ok=True)
        # Guard against copying mods/ into itself
        try:
            if src_dir.resolve() == MODS_DIR.resolve() or str(MODS_DIR.resolve()).startswith(str(src_dir.resolve())):
                return {"ok": False, "error": "Selecciona la carpeta individual de un mod, no la carpeta raíz."}
        except Exception:
            pass

        mod_name = _sanitize_mod_folder_name(src_dir.name)
        target_dir = MODS_DIR / mod_name
        suffix = 2
        while target_dir.exists():
            target_dir = MODS_DIR / f"{mod_name}_{suffix}"
            suffix += 1

        try:
            shutil.copytree(src_dir, target_dir)
            has_romfs = _find_romfs_dir(target_dir) is not None
            if has_romfs:
                active = self._get_active_mod_list()
                if target_dir.name not in active:
                    active.append(target_dir.name)
                    self._save_active_mod_list(active)
            return {
                "ok": True,
                "mod_id": target_dir.name,
                "has_romfs": has_romfs,
                "mods": self.list_mods(),
            }
        except Exception as e:
            if target_dir.exists():
                shutil.rmtree(target_dir, ignore_errors=True)
            return {"ok": False, "error": f"Error al copiar la carpeta del mod: {e}"}

    def delete_mod(self, mod_id: str) -> dict[str, Any]:
        if not mod_id or "/" in mod_id or "\\" in mod_id or ".." in mod_id:
            return {"ok": False, "error": "Nombre de mod no válido."}
        target = (MODS_DIR / mod_id).resolve()
        if not str(target).startswith(str(MODS_DIR.resolve())) or not target.exists():
            return {"ok": False, "error": "No se encontró el mod."}
        try:
            shutil.rmtree(target)
            active = [m for m in self._get_active_mod_list() if m != mod_id]
            self._save_active_mod_list(active)
            return {"ok": True, "mods": self.list_mods()}
        except Exception as e:
            return {"ok": False, "error": f"No se pudo eliminar el mod: {e}"}

    # --- Save Slots & Randomizer ---

    def _get_slot_def(self, slot_id: str) -> dict[str, Any] | None:
        for s in DEFAULT_SLOT_DEFS:
            if s["id"] == slot_id:
                return s
        return None

    def _inspect_slot(self, sdef: dict[str, Any]) -> dict[str, Any]:
        sid = sdef["id"]
        is_main = bool(sdef["is_main"])
        save_rel = sdef["save_dir"]

        # Detect save files (for main slot, check both save-pikachu and save-eevee)
        candidate_dirs = [BASE_DIR / "save-pikachu", BASE_DIR / "save-eevee"] if is_main else [BASE_DIR / save_rel]
        save_files: list[Path] = []
        for d in candidate_dirs:
            if d.is_dir():
                for p in d.rglob("*"):
                    if p.is_file() and p.stat().st_size > 0:
                        save_files.append(p)

        has_save = len(save_files) > 0
        total_bytes = sum(p.stat().st_size for p in save_files)
        last_mtime = max((p.stat().st_mtime for p in save_files), default=0.0)
        last_modified = time.strftime("%d/%m/%Y %H:%M", time.localtime(last_mtime)) if last_mtime > 0 else ""

        # Check attached randomizer mod
        rando_dir = MODS_DIR / f"{RANDO_MOD_PREFIX}{sid}"
        rando_meta_path = rando_dir / "rando_meta.json"
        rando_meta: dict[str, Any] | None = None
        if rando_meta_path.is_file():
            try:
                rando_meta = json.loads(rando_meta_path.read_text(encoding="utf-8"))
            except Exception:
                rando_meta = None

        custom_names = self._state.get("slot_names", {})
        display_name = str(custom_names.get(sid) or sdef["default_name"]).strip() or sdef["default_name"]

        return {
            "id": sid,
            "name": display_name,
            "default_name": sdef["default_name"],
            "is_main": is_main,
            "save_dir": save_rel,
            "has_save": has_save,
            "save_size_kb": round(total_bytes / 1024, 1) if total_bytes else 0,
            "last_modified": last_modified,
            "is_randomized": rando_meta is not None,
            "rando": rando_meta,
            "can_randomize": not has_save,
        }

    def list_slots(self) -> dict[str, Any]:
        slots = [self._inspect_slot(s) for s in DEFAULT_SLOT_DEFS]
        active_id = str(self._state.get("active_slot_id") or "slot_1")
        if not any(s["id"] == active_id for s in slots):
            active_id = "slot_1"
            self._state["active_slot_id"] = active_id
        natdex_avail = (MODS_DIR / "national_dex" / "romfs").is_dir()
        return {
            "active_slot_id": active_id,
            "slots": slots,
            "natdex_available": natdex_avail,
            "default_options": dict(randomizer.DEFAULT_RANDO_OPTIONS),
        }

    def select_slot(self, slot_id: str) -> dict[str, Any]:
        if not self._get_slot_def(slot_id):
            return {"ok": False, "error": "Slot no válido."}
        self._state["active_slot_id"] = slot_id
        save_launcher_state(self._state)
        return {"ok": True, "slots_data": self.list_slots()}

    def rename_slot(self, slot_id: str, new_name: str) -> dict[str, Any]:
        sdef = self._get_slot_def(slot_id)
        if not sdef:
            return {"ok": False, "error": "Slot no válido."}
        clean = (new_name or "").strip()[:36]
        names = dict(self._state.get("slot_names", {}))
        if clean:
            names[slot_id] = clean
        else:
            names.pop(slot_id, None)
        self._state["slot_names"] = names
        save_launcher_state(self._state)
        return {"ok": True, "slots_data": self.list_slots()}

    def reset_slot(self, slot_id: str) -> dict[str, Any]:
        sdef = self._get_slot_def(slot_id)
        if not sdef:
            return {"ok": False, "error": "Slot no válido."}
        if sdef["is_main"]:
            return {
                "ok": False,
                "error": "La Partida Principal está protegida contra borrado accidental. Usa las Ranuras 2 a 6 para nuevas partidas o Randomlockes.",
            }
        save_path = (BASE_DIR / sdef["save_dir"]).resolve()
        rando_dir = (MODS_DIR / f"{RANDO_MOD_PREFIX}{slot_id}").resolve()
        try:
            if save_path.exists() and str(save_path).startswith(str(SAVES_DIR.resolve())):
                shutil.rmtree(save_path)
            if rando_dir.exists() and str(rando_dir).startswith(str(MODS_DIR.resolve())):
                shutil.rmtree(rando_dir)
            names = dict(self._state.get("slot_names", {}))
            names.pop(slot_id, None)
            self._state["slot_names"] = names
            save_launcher_state(self._state)
            return {"ok": True, "slots_data": self.list_slots()}
        except Exception as e:
            return {"ok": False, "error": f"No se pudo vaciar el slot: {e}"}

    def clear_slot_randomizer(self, slot_id: str) -> dict[str, Any]:
        sdef = self._get_slot_def(slot_id)
        if not sdef:
            return {"ok": False, "error": "Slot no válido."}
        info = self._inspect_slot(sdef)
        if info["has_save"]:
            return {"ok": False, "error": "No se puede quitar el randomizer de un slot que ya tiene progreso guardado."}
        rando_dir = (MODS_DIR / f"{RANDO_MOD_PREFIX}{slot_id}").resolve()
        try:
            if rando_dir.exists() and str(rando_dir).startswith(str(MODS_DIR.resolve())):
                shutil.rmtree(rando_dir)
            return {"ok": True, "slots_data": self.list_slots()}
        except Exception as e:
            return {"ok": False, "error": f"No se pudo limpiar el randomizer: {e}"}

    def import_seed_code(self, code: str) -> dict[str, Any]:
        try:
            seed_u32, opts = randomizer.decode_seed_code(code)
            norm_code = randomizer.encode_seed_code(seed_u32, opts)
            return {
                "ok": True,
                "seed": seed_u32,
                "seed_hex": f"{seed_u32:08X}",
                "seed_code": norm_code,
                "options": opts,
            }
        except ValueError as e:
            return {"ok": False, "error": str(e)}

    def generate_slot_randomizer(self, slot_id: str, seed_input: str | None, options: dict[str, Any]) -> dict[str, Any]:
        sdef = self._get_slot_def(slot_id)
        if not sdef:
            return {"ok": False, "error": "Slot no válido."}
        info = self._inspect_slot(sdef)
        if info["has_save"]:
            return {
                "ok": False,
                "error": "Este slot ya tiene una partida guardada. Selecciona un slot vacío para no dañar tu progreso.",
            }

        raw_seed = str(seed_input or "").strip()
        if not raw_seed:
            seed_u32 = secrets.randbits(32)
        elif raw_seed.upper().startswith("KL1-"):
            try:
                seed_u32, dec_opts = randomizer.decode_seed_code(raw_seed)
                options = dec_opts
            except ValueError as e:
                return {"ok": False, "error": str(e)}
        elif re.fullmatch(r"[0-9a-fA-F]{1,8}", raw_seed):
            seed_u32 = int(raw_seed, 16) & 0xFFFFFFFF
        else:
            digest = hashlib.sha256(raw_seed.encode("utf-8")).digest()
            seed_u32 = int.from_bytes(digest[:4], "big")

        out_dir = MODS_DIR / f"{RANDO_MOD_PREFIX}{slot_id}"
        try:
            meta = randomizer.generate_randomized_mod(BASE_DIR, out_dir, seed_u32, options)
            self._state["active_slot_id"] = slot_id
            # Give a friendly default name if user hasn't renamed it yet
            names = dict(self._state.get("slot_names", {}))
            if not names.get(slot_id) and not sdef["is_main"]:
                pool_lbl = "NatDex" if meta["options"]["pool"] == "natdex" else "Kanto"
                names[slot_id] = f"Randomlocke {pool_lbl}"
                self._state["slot_names"] = names
            save_launcher_state(self._state)
            return {
                "ok": True,
                "meta": meta,
                "slots_data": self.list_slots(),
            }
        except Exception as e:
            if out_dir.exists():
                shutil.rmtree(out_dir, ignore_errors=True)
            return {"ok": False, "error": f"Error al generar Randomizer: {e}"}

    # --- File System Shortcuts ---

    def open_folder(self, target: str = "root") -> dict[str, Any]:
        mapping = {
            "root": BASE_DIR,
            "mods": MODS_DIR,
            "saves": SAVES_DIR,
            "settings": SETTINGS_FILE,
            "coop": COOP_FILE,
        }
        p = mapping.get(target, BASE_DIR)
        if target in ("mods", "saves"):
            p.mkdir(parents=True, exist_ok=True)
        if not p.exists():
            p = BASE_DIR
        try:
            os.startfile(str(p))
            return {"ok": True}
        except Exception as e:
            return {"ok": False, "error": str(e)}

    # --- Launch Game ---

    def _build_game_env(
        self,
        mode: str,
        ip: str,
        port: int,
        slot_info: dict[str, Any],
        is_local_client: bool = False,
    ) -> dict[str, str]:
        env = os.environ.copy()
        extra_bins = [
            r"C:\msys64\ucrt64\bin",
            r"C:\msys64\usr\bin",
            str(BASE_DIR / "build"),
        ]
        existing_bins = [b for b in extra_bins if os.path.isdir(b)]
        if existing_bins:
            env["PATH"] = ";".join(existing_bins) + ";" + env.get("PATH", "")

        env["LARECOMP_COOP_MODE"] = mode
        env["LARECOMP_COOP_IP"] = ip
        env["LARECOMP_COOP_PORT"] = str(port)

        # Save slot isolation
        if is_local_client:
            client_dir = SAVES_DIR / "local_test_client"
            client_dir.mkdir(parents=True, exist_ok=True)
            env["LARECOMP_SAVE_DIR"] = "saves/local_test_client"
        elif not slot_info["is_main"]:
            slot_path = BASE_DIR / slot_info["save_dir"]
            slot_path.mkdir(parents=True, exist_ok=True)
            env["LARECOMP_SAVE_DIR"] = slot_info["save_dir"]
        else:
            env.pop("LARECOMP_SAVE_DIR", None)

        # Per-slot randomizer mod + Co-op seed check
        if slot_info["is_randomized"] and slot_info.get("rando"):
            rando_mod_id = f"{RANDO_MOD_PREFIX}{slot_info['id']}"
            mods_stack = [rando_mod_id]
            for m in self._get_active_mod_list():
                if m not in mods_stack:
                    mods_stack.append(m)
            if (
                slot_info["rando"].get("options", {}).get("pool") == "natdex"
                and "national_dex" not in mods_stack
                and (MODS_DIR / "national_dex").is_dir()
            ):
                mods_stack.append("national_dex")
            if "all_moves_fx" not in mods_stack and (MODS_DIR / "all_moves_fx").is_dir():
                mods_stack.append("all_moves_fx")
            env["LARECOMP_MODS"] = "|".join(mods_stack)
            env["LARECOMP_RANDO_SEED"] = str(slot_info["rando"].get("seed_code", ""))
        else:
            env.pop("LARECOMP_MODS", None)
            env["LARECOMP_RANDO_SEED"] = ""

        return env

    def launch_game(
        self,
        override_mode: str | None = None,
        override_ip: str | None = None,
        override_port: int | None = None,
        slot_id: str | None = None,
        is_local_client: bool = False,
    ) -> dict[str, Any]:
        if not GAME_EXE.exists():
            return {
                "ok": False,
                "needs_setup": True,
                "error": f"No se encontró el ejecutable del juego en {GAME_EXE}.",
            }
        has_game_dll = (EXTRACTED_DIR / "lasgame.dll").exists() or (BASE_DIR / "build" / "lasgame.dll").exists()
        has_romfs_bin = (EXTRACTED_DIR / "romfs.bin").is_file()
        if not EXTRACTED_DIR.exists() or not has_game_dll or not has_romfs_bin:
            if has_game_dll and not has_romfs_bin:
                msg = "Falta empaquetar extracted/romfs.bin (~1 min). Abre Configurar Juegos y pulsa «Solo recompilar» para generarlo sin volver a compilar lasgame.dll."
            else:
                msg = f"Falta configurar tu copia extraída de Pokémon: Let's Go! ({EXTRACTED_DIR})."
            return {
                "ok": False,
                "needs_setup": True,
                "error": msg,
            }

        target_slot_id = slot_id or str(self._state.get("active_slot_id") or "slot_1")
        sdef = self._get_slot_def(target_slot_id) or DEFAULT_SLOT_DEFS[0]
        slot_info = self._inspect_slot(sdef)

        coop = read_coop_ini()
        mode = (override_mode or coop["mode"]).strip().lower()
        ip = (override_ip or coop["ip"]).strip() or "127.0.0.1"
        port = int(override_port or coop["port"] or 7777)

        # Sync coop.ini when launching normally (not overridden as local test client)
        if override_mode is None:
            write_coop_ini(mode, ip, port)

        env = self._build_game_env(mode, ip, port, slot_info, is_local_client=is_local_client)
        try:
            proc = subprocess.Popen(
                [str(GAME_EXE), "extracted", "--play"],
                cwd=str(BASE_DIR),
                env=env,
            )
            with self._lock:
                self._game_procs.append({
                    "proc": proc,
                    "role": mode,
                    "slot_id": slot_info["id"],
                    "started_at": time.time(),
                })
            self._state["last_played"] = time.strftime("%Y-%m-%d %H:%M")
            save_launcher_state(self._state)
            return {
                "ok": True,
                "pid": proc.pid,
                "role": mode,
                "ip": ip,
                "port": port,
                "slot_id": slot_info["id"],
                "slot_name": slot_info["name"],
                "seed_code": (slot_info["rando"].get("seed_code") if slot_info["is_randomized"] and slot_info.get("rando") else ""),
                "running": self.get_game_status(),
            }
        except Exception as e:
            return {"ok": False, "error": f"Error al iniciar lasrecomp.exe: {e}"}

    def launch_local_client(self) -> dict[str, Any]:
        """Launches a 2nd local instance as Client connecting to 127.0.0.1:<port> with isolated test save & active slot randomizer."""
        coop = read_coop_ini()
        port = int(coop.get("port", 7777) or 7777)
        return self.launch_game(
            override_mode="client",
            override_ip="127.0.0.1",
            override_port=port,
            is_local_client=True,
        )

    # --- Game Setup & National Dex Builder ---

    def get_setup_status(self) -> dict[str, Any]:
        default_shield = BASE_DIR / "CopiasJuegos" / "Shield_Extracted"
        default_usum = BASE_DIR / "CopiasJuegos" / "Pokemon UltraSol" / "Pokemon UltraSol.3ds"
        shield_path = str(self._state.get("setup_shield_path") or (str(default_shield) if default_shield.is_dir() else ""))
        usum_path = str(self._state.get("setup_usum_path") or (str(default_usum) if default_usum.is_file() else ""))
        with self._lock:
            job_copy = {
                "running": bool(self._natdex_job["running"]),
                "done": bool(self._natdex_job["done"]),
                "ok": bool(self._natdex_job["ok"]),
                "error": str(self._natdex_job["error"]),
                "log": list(self._natdex_job["log"][-30:]),
            }
            imp_copy = dict(self._import_job)
        has_dll = (EXTRACTED_DIR / "lasgame.dll").exists() or (BASE_DIR / "build" / "lasgame.dll").exists()
        has_romfs_bin = (EXTRACTED_DIR / "romfs.bin").is_file()
        return {
            "has_runtime": GAME_EXE.exists(),
            "has_extracted": (EXTRACTED_DIR / "exefs" / "main").exists(),
            "has_game_dll": has_dll and has_romfs_bin,
            "has_romfs_bin": has_romfs_bin,
            "has_natdex": (MODS_DIR / "national_dex" / "romfs").is_dir(),
            "shield_path": shield_path,
            "usum_path": usum_path,
            "natdex_job": job_copy,
            "import_job": imp_copy,
        }

    def pick_setup_folder(self, title: str = "Select folder") -> dict[str, Any]:
        if not self._window:
            return {"ok": False, "path": ""}
        try:
            dlg_type = getattr(webview, "FOLDER_DIALOG", None)
            if dlg_type is None and hasattr(webview, "FileDialog"):
                dlg_type = webview.FileDialog.FOLDER
            res = self._window.create_file_dialog(dlg_type)
            if res and len(res) > 0:
                return {"ok": True, "path": str(res[0])}
            return {"ok": False, "path": ""}
        except Exception as e:
            return {"ok": False, "path": "", "error": str(e)}

    def pick_setup_file(self, title: str = "Select file") -> dict[str, Any]:
        if not self._window:
            return {"ok": False, "path": ""}
        try:
            dlg_type = getattr(webview, "OPEN_DIALOG", None)
            if dlg_type is None and hasattr(webview, "FileDialog"):
                dlg_type = webview.FileDialog.OPEN
            res = self._window.create_file_dialog(
                dlg_type,
                allow_multiple=False,
                file_types=("Nintendo 3DS ROM (*.3ds;*.cci)", "All files (*.*)"),
            )
            if res and len(res) > 0:
                return {"ok": True, "path": str(res[0])}
            return {"ok": False, "path": ""}
        except Exception as e:
            return {"ok": False, "path": "", "error": str(e)}

    def _run_headless_compile(self, base_pct: int, span_pct: int, pack_only: bool = False) -> None:
        if not GAME_EXE.exists():
            with self._lock:
                self._import_job.update({"running": False, "done": True, "ok": False, "error": f"Missing {GAME_EXE}", "stage": "error"})
            return
        flag = "--pack-romfs-only" if pack_only else "--build-only"
        start_detail = "Packing romfs.bin..." if pack_only else "Starting compiler..."
        with self._lock:
            self._import_job.update({"stage": "compiling", "detail": start_detail, "pct": base_pct})
        env = os.environ.copy()
        extra_bins = [r"C:\msys64\ucrt64\bin", r"C:\msys64\usr\bin", str(BASE_DIR / "build")]
        existing_bins = [b for b in extra_bins if os.path.isdir(b)]
        if existing_bins:
            env["PATH"] = ";".join(existing_bins) + ";" + env.get("PATH", "")
        err_msg = ""
        try:
            proc = subprocess.Popen(
                [str(GAME_EXE), "extracted", flag],
                cwd=str(BASE_DIR),
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                encoding="utf-8",
                errors="replace",
                creationflags=subprocess.CREATE_NO_WINDOW if sys.platform == "win32" else 0,
            )
            assert proc.stdout is not None
            for raw_line in proc.stdout:
                line = raw_line.strip()
                if line.startswith("KL_BUILD_PROGRESS "):
                    parts = line.split(" ", 2)
                    try:
                        p = int(parts[1])
                    except Exception:
                        p = 0
                    step = parts[2].strip() if len(parts) > 2 else ""
                    mapped = min(100, base_pct + int((p * span_pct) / 100))
                    with self._lock:
                        self._import_job["pct"] = mapped
                        self._import_job["stage"] = "compiling"
                        self._import_job["detail"] = step
                elif line.startswith("KL_BUILD_ERROR "):
                    err_msg = line[len("KL_BUILD_ERROR "):].strip()
            rc = proc.wait()
            if rc == 0:
                with self._lock:
                    self._import_job.update({"running": False, "done": True, "ok": True, "pct": 100, "stage": "done", "detail": ""})
            else:
                with self._lock:
                    self._import_job.update({
                        "running": False,
                        "done": True,
                        "ok": False,
                        "error": err_msg or f"Compiler exited with code {rc}",
                        "stage": "error",
                    })
        except Exception as e:
            with self._lock:
                self._import_job.update({"running": False, "done": True, "ok": False, "error": str(e), "stage": "error"})

    def import_letsgo_folder(self, src_path: str) -> dict[str, Any]:
        with self._lock:
            if self._import_job["running"]:
                return {"ok": False, "error": "Setup is already in progress."}
        src = Path(src_path).resolve()
        if not src.is_dir():
            return {"ok": False, "error": "Selected folder does not exist."}
        if not (src / "exefs" / "main").exists():
            return {"ok": False, "error": "Invalid folder: missing exefs/main inside the selected directory."}
        has_romfs_dir = (src / "romfs").is_dir()
        has_romfs_bin = (src / "romfs.bin").is_file()
        if not has_romfs_dir and not has_romfs_bin:
            return {"ok": False, "error": "Invalid folder: missing romfs/ or romfs.bin inside the selected directory."}

        with self._lock:
            self._import_job = {
                "running": True,
                "done": False,
                "ok": False,
                "error": "",
                "copied_mb": 0.0,
                "total_mb": 0.0,
                "pct": 0,
                "stage": "scanning",
                "detail": "",
            }

        def _copy_and_compile_worker() -> None:
            try:
                EXTRACTED_DIR.mkdir(parents=True, exist_ok=True)
                if src != EXTRACTED_DIR.resolve():
                    pairs: list[tuple[Path, Path, int]] = []
                    total_bytes = 0
                    for sub in ("exefs", "romfs"):
                        sp = src / sub
                        if sp.is_dir():
                            for root, _, files in os.walk(sp):
                                for fn in files:
                                    fp = Path(root) / fn
                                    sz = fp.stat().st_size
                                    rel = fp.relative_to(src)
                                    pairs.append((fp, EXTRACTED_DIR / rel, sz))
                                    total_bytes += sz
                    if has_romfs_bin:
                        fp = src / "romfs.bin"
                        sz = fp.stat().st_size
                        pairs.append((fp, EXTRACTED_DIR / "romfs.bin", sz))
                        total_bytes += sz

                    total_mb = round(total_bytes / (1024 * 1024), 1)
                    with self._lock:
                        self._import_job["total_mb"] = total_mb
                        self._import_job["stage"] = "copying"

                    copied_bytes = 0
                    buf_size = 4 * 1024 * 1024
                    for src_f, dst_f, _ in pairs:
                        dst_f.parent.mkdir(parents=True, exist_ok=True)
                        with open(src_f, "rb") as fin, open(dst_f, "wb") as fout:
                            while True:
                                chunk = fin.read(buf_size)
                                if not chunk:
                                    break
                                fout.write(chunk)
                                copied_bytes += len(chunk)
                                copy_pct = int((copied_bytes * 20) / total_bytes) if total_bytes > 0 else 20
                                with self._lock:
                                    self._import_job["copied_mb"] = round(copied_bytes / (1024 * 1024), 1)
                                    self._import_job["pct"] = min(20, copy_pct)

                # Phase 2: automatically compile lasgame.dll headlessly (20% -> 100%)
                self._run_headless_compile(20, 80)
            except Exception as e:
                with self._lock:
                    self._import_job.update({"running": False, "done": True, "ok": False, "error": str(e), "stage": "error"})

        threading.Thread(target=_copy_and_compile_worker, daemon=True).start()
        return {"ok": True, "started": True}

    def launch_recompiler_setup(self) -> dict[str, Any]:
        """Recompiles extracted/lasgame.dll (and/or packs romfs.bin) headlessly inside KantoLink."""
        with self._lock:
            if self._import_job["running"]:
                return {"ok": False, "error": "Setup is already in progress."}
        if not (EXTRACTED_DIR / "exefs" / "main").exists():
            return {"ok": False, "error": "First select your extracted Let's Go folder (exefs + romfs)."}
        has_dll = (EXTRACTED_DIR / "lasgame.dll").exists() or (BASE_DIR / "build" / "lasgame.dll").exists()
        has_romfs_bin = (EXTRACTED_DIR / "romfs.bin").is_file()
        pack_only = has_dll and (not has_romfs_bin) and (EXTRACTED_DIR / "romfs").is_dir()
        with self._lock:
            self._import_job = {
                "running": True,
                "done": False,
                "ok": False,
                "error": "",
                "copied_mb": 0.0,
                "total_mb": 0.0,
                "pct": 0,
                "stage": "compiling",
                "detail": "Packing romfs.bin..." if pack_only else "Starting compiler...",
            }
        threading.Thread(target=self._run_headless_compile, args=(0, 100, pack_only), daemon=True).start()
        return {"ok": True, "started": True}

    def start_natdex_build(self, shield_dir: str, usum_rom: str) -> dict[str, Any]:
        with self._lock:
            if self._natdex_job["running"]:
                return {"ok": False, "error": "National Dex build is already running."}

        sh = Path(shield_dir.strip())
        us = Path(usum_rom.strip())
        if not sh.is_dir() or not (sh / "bin" / "archive" / "pokemon").is_dir():
            return {
                "ok": False,
                "error": "Invalid Pokémon Shield folder: expected bin/archive/pokemon inside the extracted Shield romfs.",
            }
        if not us.is_file():
            return {"ok": False, "error": "Invalid Pokémon Ultra Sun file: select your decrypted .3ds ROM."}
        if not (EXTRACTED_DIR / "romfs").is_dir():
            return {"ok": False, "error": "Missing extracted/romfs from Pokémon: Let's Go! first."}

        script = BASE_DIR / "tools" / "build_national_dex.py"
        if not script.is_file():
            return {"ok": False, "error": f"Missing {script}"}

        if getattr(sys, "frozen", False):
            cmd = [sys.executable, "--run-natdex-builder"]
            label = "KantoLink built-in Python"
        else:
            py_exe = BASE_DIR / ".venv" / "Scripts" / "python.exe"
            py_cmd = str(py_exe) if py_exe.is_file() else sys.executable
            cmd = [py_cmd, str(script), "--force", "--workers", "8"]
            label = py_cmd

        self._state["setup_shield_path"] = str(sh)
        self._state["setup_usum_path"] = str(us)
        save_launcher_state(self._state)

        with self._lock:
            self._natdex_job = {
                "running": True,
                "done": False,
                "ok": False,
                "error": "",
                "log": [f"[Setup] Building National Dex mod with {label}..."],
            }

        def _worker() -> None:
            env = os.environ.copy()
            env["SHIELD_EXTRACTED_DIR"] = str(sh)
            env["USUM_ROM_PATH"] = str(us)
            env["PYTHONUNBUFFERED"] = "1"
            env["PYTHONIOENCODING"] = "utf-8"
            env["PYTHONUTF8"] = "1"
            try:
                proc = subprocess.Popen(
                    cmd,
                    cwd=str(BASE_DIR),
                    env=env,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                    creationflags=subprocess.CREATE_NO_WINDOW if sys.platform == "win32" else 0,
                )
                assert proc.stdout is not None
                for line in proc.stdout:
                    ln = line.rstrip()
                    if ln:
                        with self._lock:
                            self._natdex_job["log"].append(ln)
                            if len(self._natdex_job["log"]) > 200:
                                self._natdex_job["log"] = self._natdex_job["log"][-120:]
                rc = proc.wait()
                if rc == 0:
                    # Auto-enable national_dex in larecomp.ini
                    try:
                        mods_now = self._get_active_mod_list()
                        if "national_dex" not in mods_now:
                            mods_now.insert(0, "national_dex")
                            self.set_active_mods(mods_now)
                    except Exception:
                        pass
                    with self._lock:
                        self._natdex_job["running"] = False
                        self._natdex_job["done"] = True
                        self._natdex_job["ok"] = True
                        self._natdex_job["log"].append("[OK] National Dex mod built and enabled!")
                else:
                    with self._lock:
                        self._natdex_job["running"] = False
                        self._natdex_job["done"] = True
                        self._natdex_job["ok"] = False
                        self._natdex_job["error"] = f"Builder exited with code {rc}"
            except Exception as e:
                with self._lock:
                    self._natdex_job["running"] = False
                    self._natdex_job["done"] = True
                    self._natdex_job["ok"] = False
                    self._natdex_job["error"] = str(e)

        threading.Thread(target=_worker, daemon=True).start()
        return {"ok": True}


# ---------------------------------------------------------------------------
# Entry Point
# ---------------------------------------------------------------------------

def _apply_win32_icon_async(window_title: str) -> None:
    """Apply custom .ico to the pywebview Win32 window & class so taskbar & Alt-Tab show our KL icon."""
    if not ICON_PATH.exists() or sys.platform != "win32":
        return
    try:
        user32 = ctypes.windll.user32
        IMAGE_ICON = 1
        LR_LOADFROMFILE = 0x0010
        WM_SETICON = 0x0080
        ICON_SMALL = 0
        ICON_BIG = 1
        GCLP_HICON = -14
        GCLP_HICONSM = -34

        user32.LoadImageW.restype = ctypes.c_void_p
        user32.LoadImageW.argtypes = [ctypes.c_void_p, ctypes.c_wchar_p, ctypes.c_uint, ctypes.c_int, ctypes.c_int, ctypes.c_uint]
        user32.FindWindowW.restype = ctypes.c_void_p
        user32.FindWindowW.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p]
        user32.SendMessageW.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t, ctypes.c_void_p]
        set_class_long = getattr(user32, "SetClassLongPtrW", user32.SetClassLongW)
        set_class_long.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p]
        set_class_long.restype = ctypes.c_void_p

        hicon_big = user32.LoadImageW(None, str(ICON_PATH), IMAGE_ICON, 256, 256, LR_LOADFROMFILE)
        hicon_small = user32.LoadImageW(None, str(ICON_PATH), IMAGE_ICON, 32, 32, LR_LOADFROMFILE)
        if not hicon_big and not hicon_small:
            return

        for _ in range(40):
            hwnd = user32.FindWindowW(None, window_title)
            if hwnd:
                if hicon_big:
                    user32.SendMessageW(hwnd, WM_SETICON, ICON_BIG, hicon_big)
                    set_class_long(hwnd, GCLP_HICON, hicon_big)
                if hicon_small:
                    user32.SendMessageW(hwnd, WM_SETICON, ICON_SMALL, hicon_small)
                    set_class_long(hwnd, GCLP_HICONSM, hicon_small)
                break
            time.sleep(0.12)
    except Exception:
        pass


def main() -> None:
    # Ensure crisp DPI scaling & dedicated Windows taskbar AppUserModelID (so taskbar shows KL icon, not Python's)
    if sys.platform == "win32":
        try:
            ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID("KantoLink.Launcher.App")
        except Exception:
            pass
        try:
            ctypes.windll.shcore.SetProcessDpiAwareness(1)
        except Exception:
            pass

    title = "KantoLink — Pokémon: Let's Go"
    api = KantoLinkAPI()
    index_url = (UI_DIR / "index.html").as_uri()

    window = webview.create_window(
        title=title,
        url=index_url,
        width=1260,
        height=760,
        min_size=(1060, 660),
        frameless=True,
        easy_drag=False,
        resizable=True,
        background_color="#0c121b",
        js_api=api,
    )
    api.attach_window(window)

    def on_shown() -> None:
        threading.Thread(target=_apply_win32_icon_async, args=(title,), daemon=True).start()

    window.events.shown += on_shown
    webview.start(gui="edgechromium", debug=False)


if __name__ == "__main__":
    if "--run-natdex-builder" in sys.argv:
        import runpy
        if hasattr(sys.stdout, "reconfigure"):
            sys.stdout.reconfigure(encoding="utf-8", errors="replace")
        if hasattr(sys.stderr, "reconfigure"):
            sys.stderr.reconfigure(encoding="utf-8", errors="replace")
        os.chdir(str(BASE_DIR))
        tools_dir = str(BASE_DIR / "tools")
        if tools_dir not in sys.path:
            sys.path.insert(0, tools_dir)
        script_path = str(BASE_DIR / "tools" / "build_national_dex.py")
        sys.argv = [script_path, "--workers", "1"]
        runpy.run_path(script_path, run_name="__main__")
        sys.exit(0)
    main()
