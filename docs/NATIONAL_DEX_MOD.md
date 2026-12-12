# Mod National Dex (Gen 1–7) + Todas las Megaevoluciones

Documentación completa de todo lo implementado para el mod `national_dex` (`larecomp.ini`: `mod = national_dex`, salida en `mods/national_dex/romfs/`).

---

## 1. Contenido Añadido al Juego (`mods/national_dex/romfs/`)

### 1.1 Modelos 3D, Texturas y Animaciones (689 entradas nuevas)
- **371 modelos convertidos desde Pokémon Escudo (Switch):**
  - Versión `.gfbmdl` adaptada (`0x18100920` → `0x18020511`) y `.bnsh_*` (`micro version = 5`).
  - Máquinas de estado de animación `.gfbanmcfg` (`field01`, `battle01`, `capture01`, `app01`) adaptadas de plantillas nativas de LGPE.
  - `.gfbpokecfg` preservando las cotas reales 3D (`f11..f16`) y cumpliendo la invariante de cámara de LGPE (`f18 + f19 == -120`).
- **318 modelos convertidos desde Pokémon UltraSol (3DS) con `tools/usum_to_lgpe.py`:**
  - Conversión completa de `GFModel`, `GFTexture` (normal y shiny `_rare`) y `GFMotion` (combate, campo y pose de Megaevolución `ba02_megaappeal01` de 90 frames).
  - Iluminación cel-shading nativa de LGPE (`BodyA` de `pm0150_51`) + brillo calibrado y textura ambiental blanca pura (`white_amb.bntx`).
  - **Transparencias nativas (`BodyAlpha`):** Materiales con canal alfa real (`Iris`, alas, llamas, burbujas, cutouts) usan el shader transparente nativo de LGPE extraído de `pm0123_00 BodyB00` (`f2=1`, `f6=5`, `f8=1`, `f10=1`); se omiten mallas stencil-only de 3DS (`FireSten*`) para evitar cajas grises sobre llamas.
  - **Animaciones sin glitches:** Empaquetado de cuaterniones 48-bit (`pack_quat48`) con bit de signo (`bit 2`) y continuidad de hemisferio (`dot(q_prev, q_cur) >= 0`) en las 35.381 pistas de rotación.

### 1.2 Todas las Megaevoluciones (47 Mega Piedras + 33 especies no-Kanto)
- **Mecánica de Megaevolución (`bin/pokelib/mega_evolution/mega_XXX.bin`):** Las 33 especies no-Kanto con Mega tienen su binario parcheado a `method=3` (activación directa desde la Bolsa sin objeto equipado, igual que las Megas de Kanto).
- **47 Mega Piedras en Tiendas Pokémon a 0₽:**
  - Las 15 de Kanto + las 32 no-Kanto añadidas a los 9 niveles de medalla en `bin/app/shop/shop_data.bin`, en el bolsillo 5 (`field_pocket.dat` + `itemXXX.dat` con precio `0₽` y orden propio `0x74..0x93`).
- **Iconos oficiales de las 47 Mega Piedras (`bin/app/icon_item/itemdummy.arc`):**
  - Las 32 Mega Piedras no-Kanto convertidas desde `icon_item/item_XXXX.bntx` de Escudo (`64x64 BC1`) a formato nativo de LGPE (`32x32 A1B5G5R5` Tegra BlockLinear) e inyectadas en `timg/__Combined.bntx` (212 iconos totales).

### 1.3 Iconos Pixel-Art de Equipo y Pokédex (`dummy.arc` + `pokecaplist.bin`)
- **910 iconos totales** (`221` originales + `689` nuevos) en `bin/app/icon_pokemon/dummy.arc` y `pokecaplist.bin`.
- Iconos pixel-art fieles a la estética del juego (Escudo 2x downsample + UltraSol pixel-art escalado con orbe Mega en las Megaevoluciones).
- Corrección de la tabla de relocalización `_RLT` (`entry 2 = (0x198, N, 1, 0)`) para soportar `N > 255` sin corromper punteros en memoria.

### 1.4 Audio: Gritos de los 689 Pokémon + Sonido de Megaevolución
- **Gritos Wwise (`bin/sound/bank/`):**
  - Generados 689 archivos `.wem` (Vorbis Wwise) y registrados en `PokemonVoice_Common.bnk` (5.467 objetos HIRC con orden estricto bottom-up antes del `ActorMixer` `0x1B8B6D02`).
  - `em000_0.bseq` extendido con todos los eventos `Play_pvXXXX_YY`.
  - Sonido de Megaevolución restaurado y verificado.

### 1.5 Tablas del Juego, Movimientos y Efectos
- **Tablas núcleo:** `poke_resource_table.gfbpmcatalog` (3.488 entradas), `poke_appearance_table` (891), `poke_name_list` (891), `poke_placement_table` (+656).
- **Palma (`bin/pokelib/palma/`):** 3.936 archivos RGB/wave generados para los Pokémon nuevos.
- **Learnsets (`waza_oboe`):** 656 tablas de movimientos por nivel usando 100% movimientos con animación nativa en LGPE.

### 1.6 Captura Calibrada (`capture_game.gfpak` → `pmdb.prmb`)
- Parcheado `bin/archive/capture/capture_game.gfpak` (`bin/app/capture/game/params/pmdb.prmb`) con **862 entradas ordenadas por `(monsNo, form)`** (173 originales + 689 nuevas).
- Cada entrada calcula `distance`, `ringHeight`, `ringFront` (por delante del hocico/torso para evitar atravesar el aro), `ringSize`, `topHeight` y colisión esférica a partir del bounding box 3D real del modelo `.gfbmdl`.

### 1.7 Encuentros Salvajes en Rutas de Kanto (`encount_data_p.bin` y `encount_data_e.bin`)
- Pobladas las rutas de Kanto con Pokémon de Gen 2–7 y las **33 especies no-Kanto con Megaevolución** accesibles desde el principio (Ruta 1, Ruta 22, Ruta 2 Sur, Bosque Verde, Ruta 2 Norte, Ruta 3, Mt. Moon, etc.), con suma de probabilidades verificada al 100% por zona.

---

## 2. Cambios en el Runtime C (`build/lasrecomp.exe`)

- **`runtime/hle/mouse_ui.c` y `runtime/fnhook.c`:**
  - Mapeo de direcciones Pikachu 1.0.0 para `UIKit::ScrollList::OnChildDecided` (`0x7000357150` / `0x70003570f0`) y `UIKit::ScrollList::SetCursor` (`0x7000355e40` / `0x7000355de0`).
  - Sincronización automática del cursor del `ScrollList` al hacer hover/clic con ratón, filtrado de celdas recicladas del pool y protección defensiva en `OnChildDecided` — resuelve el crash al seleccionar la Baya Frambu (y cualquier objeto) en la Bolsa de captura.
- **`runtime/main.c` (`patch_mod_item_icons`):**
  - Al arrancar con un mod que reemplaza `bin/app/icon_item/itemdummy.arc`, parchea en memoria la tabla `.rodata` `g_item_icon_table[1057]` en `0x7000f4ec40` (idéntica en Pikachu/Eevee 1.0.0) cambiando el `-1` (`item_dummy^j`, icono `?`) de las 32 Mega Piedras no-Kanto a su propio ID de objeto (`item_%04d^j`) para que muestren su icono real en la Bolsa de combate, Bolsa de campo y Tiendas Pokémon.

---

## 3. Herramientas Creadas / Modificadas (`tools/`)

| Archivo | Función |
|---|---|
| `tools/generate_natdex_manifest.py` | Genera `tools/natdex_manifest.json` con las 689 entradas (origen Escudo/USUM, iconos, Mega Piedras, slots GARC). |
| `tools/usum_to_lgpe.py` | Conversor completo 3DS UltraSol → LGPE Switch (GFModel, GFTexture, GFMotion, `BodyAlpha`, `quat48`, `.gfbpokecfg`, iconos pixel-art). |
| `tools/build_national_dex.py` | Pipeline principal de 10 fases para construir todo el mod (`--force`, `--workers N`, `--only-models`, `--only-capture`, `--only-item-icons`). |
| `tools/verify_national_dex.py` | Suite de verificación automática de las 9 áreas del mod (GFPAKs, Megas, tablas, palma, learnsets, iconos Pokémon, audio Wwise, Mega Piedras + `itemdummy.arc`, encuentros). |
| `tools/build_pilot_lucario.py` | Utilidades compartidas de FlatBuffers, GFPAK/LZ4, BNTX, ResDic y swizzling Tegra BlockLinear. |

---

## 4. Comandos de Reconstrucción y Verificación

```powershell
# Reconstruir todo el mod desde cero
python tools/build_national_dex.py --force --workers 12

# Reconstruir solo modelos + pmdb.prmb / solo pmdb / solo iconos de Mega Piedras
python tools/build_national_dex.py --only-models --force --workers 12
python tools/build_national_dex.py --only-capture
python tools/build_national_dex.py --only-item-icons

# Verificar integridad completa del mod
python tools/verify_national_dex.py
```
