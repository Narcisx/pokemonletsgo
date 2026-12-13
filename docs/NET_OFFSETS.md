# Offsets y Direcciones Verificadas — Cooperativo Online (`letsgo-recomp`)

Todas las direcciones y offsets de este documento han sido verificados directamente en el código recompilado (`generated/main/`), en las tablas de traducción de `runtime/fnhook.c` y en el binario NSO `main`.

> **Convención de builds:** `runtime/fnhook.c` registra los hooks usando direcciones de **Eevee 1.0.0** y las traduce automáticamente a **Pikachu 1.0.0** y **Eevee 1.0.2** mediante `rt_addr()`.

---

## Fase 2 — Overworld (`map_id`, posición y rotación del jugador)

### 1. Funciones enganchadas (solo lectura en Fase 2)

| Símbolo lógico | Eevee 1.0.0 | Pikachu 1.0.0 | Eevee 1.0.2 | Firma / Parámetros verificados |
|---|---|---|---|---|
| `FIELD_UPDATE` (actualización del overworld por frame) | `0x70002f8bb0` | `0x70002f8b80` (`main_068.c:7614`) | `0x70002f8a80` | `x0 = field_ctrl`, `x1 = &field_sys` (puntero a puntero `FieldSystem`) |
| `MOVE_FN` (componente de movimiento de jugador) | `0x700021b720` | `0x700021b6f0` (`main_037.c:21564`) | `0x700021b5f0` | `x0 = move_comp`, `x1 = &player_obj` (puntero a puntero `PlayerEntity`) |
| `SLERP_FN` (interpolación de rotación del jugador) | `0x700020b810` | `0x700020b7e0` | `0x700020b6e0` | `x0 = &quat_cur`, `x1 = &quat_target`, `s0 = t` |
| `PlayerGetZoneID` (nativo AMX de referencia) | — | `0x70001a7410` (`main_029.c:11148`) | — | Llama a `f_700024a360(&out_u64, 1)` (`main_046.c:22651`) |

### 2. Cadena de punteros para `map_id` (`zone_id`)

Verificada en `PlayerGetZoneID` → `f_700024a360` (`generated/main/main_046.c:22753-22782`) y en `FIELD_UPDATE` (`generated/main/main_068.c:7659-7674`):

```text
x1 (en FIELD_UPDATE) -> field_sys = *(uint64_t *)(x1 + 0x00)
  field_mgr  = *(uint64_t *)(field_sys + 0x98)
  zone_mgr   = *(uint64_t *)(field_mgr + 0xB8)
  scene_obj  = *(uint64_t *)(zone_mgr  + 0x280)   // contenedor de escena/mundo cargado (ZoneManager::SetScene f_700021f360, main_038.c:96,226)
  area_id    = *(uint64_t *)(scene_obj + 0x58)    // hash de 64 bits del mundo cargado (compartido en todo el exterior conectado; cambia al entrar a casas/cuevas/interiores)
  area_name  = *(const char **)(scene_obj + 0x60) // nombre C del contenedor de área/terreno cargado (main_038.c:320-322)
  zone_count = *(uint32_t *)(zone_mgr  + 0x378)   // número de zonas activas (>= 1 en mapa)
  zone_obj0  = *(uint64_t *)(zone_mgr  + 0x328)   // primer objeto de zona activa
  map_id     = *(uint64_t *)(zone_obj0 + 0x3C0)   // hash/ID de 64 bits de la zona actual (cambia entre Pueblo Paleta, Ruta 1, etc.)
```

- **Alternativa global (Pikachu 1.0.0):** `field_sys = **(uint64_t ***)(0x70015fad08)` (slot GOT). Usar `x1` en `FIELD_UPDATE` evita depender del slot GOT.
- **Lista de entidades del mapa (para Fase 3):**
  - `entity_mgr   = *(uint64_t *)(field_mgr  + 0x90)`
  - `entity_array = *(uint64_t *)(entity_mgr + 0x130)` (`uint64_t *`)
  - `entity_count = *(uint64_t *)(entity_mgr + 0x138)`

### 3. Offsets de `PlayerEntity` (posición, rotación e índice de jugador)

Verificados en `MOVE_FN` (`generated/main/main_037.c:21576, 21634, 21930, 22078-22100, 22162-22163`):

```text
x1 (en MOVE_FN) -> player = *(uint64_t *)(x1 + 0x00)
```

| Offset | Tipo | Tamaño | Descripción |
|---|---|---|---|
| `+0xA0` | `float[4]` | 16 bytes | Cuaternión de rotación `(qx, qy, qz, qw)` |
| `+0xB0` | `float[4]` | 16 bytes | Posición en el mundo `(x, y, z, w)` en unidades del motor (cm) |
| `+0xC0` | `uint8_t` | 1 byte | Flag de transformada sucia (`1` al actualizar pos/rot) |
| `+0xB20` | `uint32_t` | 4 bytes | Índice de jugador (`0` = Jugador 1, `1` = Jugador 2 nativo) |

- **Cálculo de rotación `yaw` (en radianes y grados) desde el cuaternión `(qx, qy, qz, qw)`:**
  $$\text{yaw} = \text{atan2f}(2(q_w q_y + q_x q_z),\; 1 - 2(q_y^2 + q_z^2))$$

---

## Fase 3 — Spawn / Despawn y control del Entrenador de Apoyo (J2 nativo)

Verificados en `FIELD_UPDATE` (`generated/main/main_068.c:7315-7348, 7752-7765`) y en las funciones de spawn/despawn de J2:

| Función / Campo | Pikachu 1.0.0 | Descripción verificada |
|---|---|---|
| `*(uint8_t *)(x19 + 0x18)` bit 4 (`0x10`) | `FIELD_UPDATE` (`main_068.c:7752`) | Solicita el **spawn nativo de J2** (`f_70002fd4a0`), sin depender de modo Joy-Con ni sacudida SixAxis |
| `*(uint8_t *)(x19 + 0x18)` bit 5 (`0x20`) | `FIELD_UPDATE` (`main_068.c:7760`) | Solicita el **despawn nativo de J2** (`f_70002fd6a0`) |
| `f_70002fd4a0` | `main_068.c:12826` | Comprueba si ya existe una entidad con `+0xB20 == 1`; si no existe, lanza el proceso de caída de J2 (`f_7000303a40`) y devuelve `3` |
| `f_70002fd6a0` | `main_068.c:12974` | Comprueba si existe la entidad con `+0xB20 == 1`; si existe, la retira limpiamente |
| `MOVE_FN` con `*(uint32_t *)(player + 0xB20) == 1` | `main_037.c:21634` | Actualización por frame de la entidad de J2; escribir `+0xA0` (quat), `+0xB0` (pos) y `+0xC0 = 1` (dirty) mueve el modelo 3D de J2 en pantalla |
| `*(uint32_t *)(move_comp + 0x60)` | `main_037.c:22010, 22251, 22260` | Estado de movimiento del jugador (`1` = idle, `3` = caminar, `2` = correr) |
| `**(uint64_t ***)(0x70015faea0) + 0x158` | `f_700013f270` (`main_022.c:22176`) + `f_700013f600` (`+0x68`) | Vector stick virtual `float[2]` (`sx, sy`) para J2 (`player_idx == 1`: `+0x70 + 0x80 + 0x68 = +0x158`), controla la animación nativa de caminar/correr/idle de J2 |
| `f_7000288d70` (`Eevee 1.0.0: 0x7000288da0`) | `main_052.c:14116` | `OnUpdate` del evento nativo **2P Drop-Out** (`ev+0x90 = p2`, `ev+0x98 = p2_poke`, `ev+0xA8 = state`). Enganchado en `on_p2_dropout_update` para llamar inmediatamente a `vtable+0x68` (`RemoveFromScene`) y devolver `1` sin animación de haz de luz hacia arriba ni bloqueo del jugador |
| `f_7000318070` (`Eevee 1.0.0: 0x70003180a0`) | `main_071.c:2134` | `OnUpdate` del evento nativo **2P Drop-In** (`ev+0xD8 = p2`, `ev+0xEC = state`; `actor_mgr = field_mgr+0x90`, args en `+0x60/+0x78/+0x80/+0x88/+0x98/+0xA0`, `p2->vtable +0x48` `IsModelLoaded`, `+0x58` `IsInScene`, `+0x50` `AddToScene`). Enganchado en `on_p2_dropin_update` para añadir J2 directamente en las coordenadas remotas sin caída desde el cielo ni bloqueo |

---

## Fase 4 — Combate Doble Sincronizado contra Entrenadores

### 1. Funciones de combate verificadas

| Símbolo lógico | Eevee 1.0.0 | Pikachu 1.0.0 | Eevee 1.0.2 | Firma / Parámetros verificados |
|---|---|---|---|---|
| `CallTrainerBattleCore` (nativo AMX) | `0x700017e150` | `0x700017e120` (`main_027.c:14191`) | — | Construye `TrainerBattleDesc` (`0x30` bytes) y llama a `BATTLE_START` |
| `BATTLE_START` (inicio de combate contra entrenador) | `0x700028bb60` | `0x700028bb30` (`main_052.c:18543`) | `0x700028ba30` | `x0 = &proc_mgr`, `x1 = allocator`, `x2 = const TrainerBattleDesc *` (`0x30` bytes), `x8 = &out_handle` |
| `BATTLE_EVENT_UPDATE` (máquina de estados del combate) | `0x700028be80` | `0x700028be50` | `0x700028bd50` | `x0 = BattleEvent *` (`+0x68` state `0..5`, `+0x88` `TrainerBattleDesc`, `+0x720` `BattleMain *`) |
| `BTL_POKEPARAM::Setup` (montaje de cada Pokémon de combate) | `0x70009e2490` | `0x70009e24a0` (`main_216.c:9335`) | `0x70009e23d0` | `x0 = BTL_POKEPARAM *`, `x1 = SetupArg *` (`+0x00` `PokemonParam *`, `+0x30` `uint8_t battle_poke_id`) |
| `CMD_DECIDE` (decisión de menú de combate) | `0x7000ab1e80` | `0x7000ab1e90` | `0x7000ab1dc0` | Traduce el botón elegido en el menú de combate (`1..7`) en acción de turno |
| `PokeParty::GetMemberPointer` | — | `0x7000721aa0` (`main_165.c:13195`) | — | `return *(PokemonParam **)(party + 0x58 + idx * 8)` (`idx <= 5`) |
| `PokeParty::GetMemberCount` | — | `0x7000721ac0` (`main_165.c:13208`) | — | `return *(uint8_t *)(party + 0x88)` (`0..6`) |
| `CoreParam::Serialize` | — | `0x7000729a50` (`main_165.c:23619`) | — | `x0 = CoreParam *`, `x1 = void *out_260` (serializa PB7 cifrado con checksum válido) |
| `CoreParam::Deserialize` | — | `0x7000729bb0` (`main_165.c:23727`) | — | `x0 = CoreParam *`, `x1 = const void *in_260` (deserializa, valida checksum y recifra) |
| `PokemonParam::GetSpecies` | — | `0x70007248f0` (`main_165.c:16941`) | — | `x0 = PokemonParam *` -> `uint16_t species` |
| `EventSystem::StartScript` (eventos/conversaciones/cinemáticas AMX) | `0x700017a7f0` | `0x700017a7c0` (`main_027.c:9812`) | — | `x0..x5` = 6 hashes/enteros `uint64_t` (script + parámetros), `x8 = &out_handle` |

### 2. Estructura de `PokeParty` y `PokemonParam` (`PB7`, 260 bytes)

Verificados en `PokePartyGetCount` (`main_028.c:18661-18681`), `f_7000721aa0` (`main_165.c:13195`) y `f_700072abf0` (`main_165.c:24951`):

```text
field_sys -> [+0x98] field_mgr -> [+0x60] poke_party (PokeParty *)
  poke_party + 0x88 : uint8_t  count (0..6)
  poke_party + 0x58 : uint64_t slots[6]  // PokemonParam *
    param + 0x98    : uint64_t core_ptr  // CoreParam *
      core + 0x10   : uint64_t core_data // 0xE8 (232 bytes): cabecera + bloques PB7
      core + 0x08   : uint64_t calc_data // 0x1C (28 bytes): stats calculados / HP / nivel / estado
      core + 0x18   : uint8_t  is_encrypted (1 = cifrado, 0 = descifrado)
```

### 3. Estructura de `TrainerBattleDesc` (`0x30` bytes en `BATTLE_START` `x2`)

Verificada en `CallTrainerBattleCore` (`main_027.c:14215-14249`), `BATTLE_START` (`main_052.c:18571-18587`) y `f_700028c390` (`main_052.c:19762-19833`):

| Offset | Tipo | Descripción |
|---|---|---|
| `+0x00` | `uint32_t` | `battle_type` (`0` = 1v1 individual, `1` = Doble / Multi con aliado si `+0x04 != 0`) |
| `+0x04` | `uint32_t` | `ally_trainer_id` (`0` = sin aliado; si `!= 0` con `battle_type=1`, llama a `f_70009cd7f0` para combate 2v1/2v2 Multi) |
| `+0x08` | `uint32_t` | `enemy_trainer_id_0` (entrenador rival principal) |
| `+0x0C` | `uint32_t` | `enemy_trainer_id_1` (segundo entrenador rival, `0` en 2v1) |
| `+0x10` | `uint32_t` | `flags` (`0x80`, `0x100`, etc.) |
| `+0x18` | `uint64_t` | `bg_hash` (escenario de combate) |
| `+0x20` | `uint64_t` | `bgm_hash` (música de combate) |
| `+0x28` | `uint32_t` | `param7` |
| `+0x2C` | `uint32_t` | `param8` (copiado también a `battle_proc + 0x730`) |

### 4. Estructura de `BattleSetupParam` (`0x640` bytes en `BattleEvent + 0xE0`)

Verificada en `f_70009cc520`, `f_70009ccfa0`, `f_70009cd2b0` y `f_70009cd7f0` (`generated/main/main_215.c:6751-8585`) y `PokeParty::ctor` (`f_7000720eb0`, `main_165.c:12311-12440`, que pre-asigna los 6 `PokemonParam` en `+0x58..+0x80`):

| Offset en `BattleSetupParam` | Offset en `BattleEvent` | Tipo | Descripción |
|---|---|---|---|
| `+0x00` | `+0xE0` | `uint32_t` | Competidor (`0` = salvaje, `1` = entrenador) |
| `+0x04` | `+0xE4` | `uint32_t` | Regla de combate (`0` = 1v1 `(0,1,4,4)`, `1` = 2v2 `(0,1,0,1)` / Multi `(0,1,2,3)`, `3` = **2v1 Co-op nativo `(0,1,0,4)`**, verificado en `f_70009e1c00`) |
| `+0x65` | `+0x145` | `uint8_t` | Modo Multi (`0` = normal, `3` = Aliado + J1 vs Rival(es), `4` = 1v2) |
| `+0xB0` | `+0x190` | `PokeParty *` | Equipo Cliente 0 (Jugador local) |
| `+0xB8` | `+0x198` | `PokeParty *` | Equipo Cliente 1 (Enemigo 1) |
| `+0xC0` | `+0x1A0` | `PokeParty *` | Equipo Cliente 2 (**Aliado / Jugador remoto**) |
| `+0xC8` | `+0x1A8` | `PokeParty *` | Equipo Cliente 3 (Enemigo 2) |
| `+0x438..+0x450` | `+0x518..+0x530` | `TrainerData *[4]` | Datos de entrenador para Clientes 0..3 |

### 5. Punteros de lanzamiento desde Overworld

- `proc_mgr  = *(uint64_t *)(field_sys + 0x68)` (verificado en `CallTrainerBattleCore` `main_027.c:14202`)
- `allocator = *(uint64_t *)(**(uint64_t ***)(0x70015faab8) + 0x68)` (verificado en `CallTrainerBattleCore` `main_027.c:14211-14214` y `wildbattle.c:36`)

### 6. Selección de Acciones por Turno (`BTL_CLIENT` y `BTL_ACTION_PARAM`)

Verificados en `generated/main/main_224.c:16963-17180` y `generated/main/main_225.c:2684-3855`:

| Símbolo lógico | Eevee 1.0.0 | Pikachu 1.0.0 | Descripción verificada |
|---|---|---|---|
| `BTL_CLIENT::actSelect_Root` | `0x7000a5a180` | `0x7000a5a190` (`main_225.c:2684`) | Máquina de estados principal para elegir la acción del slot `posIdx` (`x0 = BTL_CLIENT *`, `x1 = int *seq`) |
| `BTL_CLIENT::actSelect_InitPos` | `0x7000a5a610` | `0x7000a5a620` (`main_225.c:3119`) | Inicializa `+0x78` (BPP), `+0x80` (`&selected_actions[idx]`), `+0x90` (`&extra_count[posIdx]`) para el `posIdx` actual |
| `BTL_CLIENT::actSelect_NextPos` | `0x7000a5ab70` | `0x7000a5ab80` (`main_225.c:3709`) | Cierra UI (`seq=0`), incrementa `posIdx` (`seq=1`); si `posIdx >= numPos`, empaqueta acciones en `+0x230/+0x234` y envía a `BTL_SERVER` |
| `BTL_MAIN::GetClientNumPos` | — | `0x70009d9b90` | Devuelve el número de Pokémon activos del cliente (`2` para `clientID == 0` en `rule == 3`) |
| `GOT_BTL_ACTSELECT_NEXTPOS` | — | `*(uint64_t *)(0x7001608b98)` | Puntero de estado a `actSelect_NextPos` usado en `BTL_CLIENT + 0x3B8` |

**Offsets de `BTL_CLIENT`:**
- `+0x58`: `BTL_MAIN_MODULE *`
- `+0x78`: `BTL_POKEPARAM *` (Pokémon actual)
- `+0x80`: `uint32_t *` (puntero a la ranura actual en `+0x288`)
- `+0x1FA`: `uint8_t clientID` (`0` = Jugador)
- `+0x202`: `uint8_t extra_count[4]` (acciones extra como Megaevolución antes de cada `posIdx`)
- `+0x230`: `uint8_t submit_count` + `uint32_t submit_actions[10]` en `+0x234`
- `+0x270`: `uint8_t posIdx` (`0` = J1 / Host, `1` = J2 / Cliente)
- `+0x272`: `uint8_t minPosIdx` (límite inferior para el botón `ATRÁS`)
- `+0x288`: `uint32_t selected_actions[10]` (`BTL_ACTION_PARAM` de 32 bits)
- `+0x3B8`: `uint64_t state_fn` (puntero a función de estado actual)
- `+0x3C0`: `uint64_t state_ctx` (`0`)
- `+0x3C8`: `int32_t state_seq`

**Layout de `BTL_ACTION_PARAM` (`uint32_t`):**
- Bits `[3:0]`: categoría (`1` = Luchar, `2` = Bolsa/Objeto, `3` = Cambiar Pokémon, `4` = Huir, `6` = Pre-acción Mega/Extra)
- En `1` (Luchar): bits `[7:4]` = `targetPos`, bits `[23:8]` = `moveId`, bits `[28:24]` = flags Mega/Compañero
- En `3` (Cambiar): bits `[6:4]` = `posIdx`, bits `[9:7]` = `memberIdx` (`0..5`)

### 7. RNG del Combate e IA Enemiga (`BtlRandom`, `xoroshiro128+`)

Verificados en `generated/main/main_215.c:10853-10888, 15040-15075` y `generated/main/main_216.c:18311-18394`:

| Símbolo lógico | Eevee 1.0.0 | Pikachu 1.0.0 | Descripción verificada |
|---|---|---|---|
| `BtlRandom::Initialize()` | `0x70009e8a50` | `0x70009e8a60` (`main_216.c:18311`) | Inicializa `BtlRandom` con semilla aleatoria del SO (`f_70001453f0`) usada por `BattleMain`, `BTL_SERVER`, `BTL_CLIENT` y propagada a `BTL_AI` |
| `BtlRandom::Initialize(seed)` | `0x70009e8a80` | `0x70009e8a90` (`main_216.c:18327`) | Inicializa `xoroshiro128+` (`this + 0x08`) con una semilla `uint64_t` explícita (`x0 = this`, `x1 = seed`) |
| `BtlRandom::GetValue(max)` | — | `0x70009e8ab0` (`main_216.c:18343`) | Generador `xoroshiro128+` usado por `BTL_CALC::GetRandom` (`f_70009cfc50`) para daños (`85..100`), precisión, críticos, empates de velocidad e IA enemiga |
| `InputManager::GetPad` | `0x700013f2a0` | `0x700013f270` (`main_022.c:22176`) | Devuelve `Pad *` (`mgr + 0x70 + playerIdx * 0x80`); redirigido `1 -> 0` en el Cliente durante combates cooperativos |
| `BTL_CLIENT::aiDecisionToAction` | `0x7000a5c9a0` | `0x7000a5c9b0` (`main_225.c:6426`) | Convierte `AiDecision *` (`x6`: `+0x00 kind`, `+0x04 moveSlot`, `+0x06 targetPos`) en `BTL_ACTION_PARAM`; usado para redirigir determinísticamente fuego amigo de la IA enemiga en combates 2v2 (`pos 1 <-> 3` -> `pos 0 / 2`) |
| `BattleView::GetRule` | `0x7000a7e130` | `0x7000a7e140` (`main_230.c:2113`) | Getter virtual (`vtable + 0x6F8`) de `BattleView`: devuelve `3` en `0x7000a7a8cc` (invoca carga slot 2), `0x7000a9920c` (ID de entrenador apoyo `0x20`/`0x21` y tabla de animaciones `+0x1F0`), `0x7000a99350` (modelo 3D J2 `+0x1E0`), `0x7000a6eaf4` (slot 2 aliado), `0x7000a888b0` (lanzamiento doble J1+J2), `0x7000aeb944` y `0x7000aee05c`/`0x7000aee0e0`, manteniendo `rule == 1` para los 4 modelos de Pokémon y el selector de objetivo 2v2 (`0x7000ac07d4`) |
| `BattleView::IsMultiBattle` | `0x7000a6e860` | `0x7000a6e870` (`main_226.c:4308`, vtable `+0x718`) | Devuelve `1` únicamente en `LR = 0x7000a7a5b0` (`main_228.c:1132`) para que el bucle de carga de entrenadores alcance el slot 2 (`J2`) mientras `x27 = 4` mantiene los 4 modelos de Pokémon |

### 8. Reflejo Post-Combate del Equipo y Detección de Entrenadores de Ruta

Verificados en `generated/main/main_027.c:14200-14380`, `main_052.c:18543-22170`, `main_071.c:4467-4675` y `main_165.c:12883-13630`:

- **`BattleEvent + 0xD0` (`uint32_t kind`)**: `1` = Combate de entrenador (`f_700028bb30`), `2` = Combate salvaje (`f_700028bd70`). Filtrado en `on_battle_event_update_hook` para que los combates salvajes locales nunca interfieran con el estado cooperativo.
- **`BattleEvent::Update` tabla de estados (`0x7000f4d08c`, `main_052.c:18799`)**:
  - Estado `4` (`0x700028c064`): Espera a que termine `BattleMain`.
  - Estado `5` (`0x700028c0a0`): Llama a `f_700028cff0` -> encola `BattleResultReflectEvent` (`f_7000319740`, update `f_7000319b90`) y `f_700028d2f0` (copia `setup + 0x508` resultado a `game_data + 0xA80`).
  - Estado `7` (`0x700028c250`): Llama a `f_700028d6f0` (BGM pop normal o `"Pop_BGM_battle_to_field_for_gameover"` + `"Play_SE_battle_Field_SE_bus_Vol_down"`), evalúa `is_gameover = ((*(ev+0x574) & 0x40) == 0) && (result == 0 || (result == 2 && alive(party) == 0))` y comprueba `*(uint8_t *)(ev + 0x736)` (`skip_auto_zenmetsu`): si `ev + 0x736 == 0 && is_gameover`, salta al Estado `11` (`0x700028bff0`); en caso contrario avanza al Estado `8` (`0x700028bfa0`).
  - Estado `8` (`0x700028bfa0`): Si `*(ev + 0x739) != 0`, llama a `f_700028d960` -> encola `FieldResumeEvent` (`f_7000293730` / update `f_70002937a0` en `main_053.c:3765`) con modo `2` (`+0x88 = 2`, sin fade-in automático).
  - Estado `11` (`0x700028bff0`): Llama a `f_700028db00` -> crea `ZenmetsuEvent` (`f_700028b780`, `OnStart` `f_700028b7f0`, `Update` `f_700028b9c0`) y lo apila como hijo mediante `EventSystem::PushChildEvent` (`f_700013a720`, `main_022.c:16420`), curando el equipo (`f_7000845bb0`), teletransportando al Centro Pokémon / casa (`f_7000290170`), restaurando el volumen SE (`"Play_SE_battle_Field_SE_bus_Vol_return"`) y haciendo fade-in.
- **Flags de control de `BattleEvent` (constructor `f_700028e450`, `main_052.c:22149`, setters `f_700028dcf0`..`f_700028dd50`):**
  - `+0x734` (`1`), `+0x735` (`1`), `+0x736` (`0` = ejecutar Estado 11 `ZenmetsuEvent` automáticamente; `f_700017e120` lo pone a `1` en el Host porque el script AMX llama manualmente a `START_ZENMETSU_EVENT` `f_700017e850 -> f_700017f250`), `+0x737` (`1` = reflejar resultado), `+0x738` (`1` = descargar mapa), `+0x739` (`1` = recargar mapa con `FieldResumeEvent`), `+0x73A` (`1` = BGM combate), `+0x73B` (`1` = restaurar BGM). En el Cliente (`from_field == true`, sin script AMX), `ev + 0x736` debe quedar en `0` y `ev + 0x738/0x739` en `1`.
- **`BattleResultReflectEvent::Update` (`0x7000319b90`, `main_071.c:4535-4672`)**:
  - Compara niveles entre `field_mgr + 0x60` (`save_party`) y `BattleSetupParam + 0xB0` (`ev + 0x190`, `battle_party`) y lee los 6 flags de nivel/evolución en `BattleSetupParam + 0x55F` (`ev + 0x63F`).
  - Copia los 6 slots de vuelta al save con `save_party->CopyFrom(battle_party)` (`PokeParty::vtable + 0x68`, `0x7000721df0`).
- **`PokeParty::RemoveMember` (`vtable + 0x38`, `0x7000721680`, `main_165.c:12883`)**: Limpia el slot con `PokemonParam::Clear` (`f_70007248c0`), compacta y decrementa `OFF_PARTY_COUNT` (`+0x88`). Usado en `restore_local_party_after_battle` en `BattleEvent state == 5` (antes de `f_7000319b90`) para restaurar únicamente los Pokémon propios de cada jugador conservando su EXP/HP/nivel/movimientos.
- **`f_700017e120` (`main_027.c:14353-14378`, comando AMX de combate de entrenador)**: Cuando el J2 nativo está presente en el overworld (`f_7000245720(1) != NULL`), pre-asigna `desc.btype = 3` (`2v1`) antes de llamar a `BTL_START`. `on_battle_start` promueve tanto `btype == 0` como `btype == 3` a `btype = 1` (`2v2` Doble Cooperativo) y sincroniza el combate siempre que exista conexión TCP activa.

### Generación determinista de compañero rival aleatorio con BST similar (Pikachu 1.0.0)
Todas las direcciones verificadas directamente en `generated/main/main_165.c`, `main_166.c` y `main_226.c`:
- **`Personal::Load` (`0x700071fbb0`, `main_165.c:10821`)**: `(uint32_t species, uint32_t form)` carga la entrada Personal de la ROMFS.
- **`Personal::GetParam` (`0x700071fbd0`, `main_165.c:10833`, jump table `0x7000f83720`)**: `param_id = 0..5` devuelven `Base HP, Atk, Def, Spe, SpA, SpD` (`LD8(personal_data + 0..5)`); usado para calcular el BST real de Kanto (`1..151`) directamente desde la ROMFS.
- **`PokemonParam::GetForm` (`0x70007269f0`, `main_165.c:19873`)**: Wrapper sobre `CoreParam::GetForm` (`f_700072d610`).
- **`PokemonParam::GetLevel` (`0x70007266b0`, `main_165.c:19635`)**: Devuelve el nivel actual (`calc_data->level` o calculado desde EXP).
- **`PokemonParam::SetHeldItem` (`0x7000724920`, `main_165.c:16961` -> `CoreParam::SetHeldItem` `f_7000731a20`)**: Establece el objeto equipado (`0` para limpiar Mega Piedras/objetos heredados del líder).
- **`PokemonParam::ChangeSpecies` (`0x70007284f0`, `main_165.c:21919`)**: `(param, new_species, new_form)` cambia especie (`f_70007318e0`), forma (`f_70007348d0`), habilidad válida (`f_7000739270` + `f_7000731fa0`), género válido (`f_7000739210` + `f_7000734790`), altura/peso y recalcula stats.
- **`PokemonParam::SetLevel` (`0x7000a77370`, `main_226.c:16526`)**: Calcula la EXP mínima de la curva de crecimiento de `(species, form)` para `level` (`f_700071fc10` + `f_700071fca0`) y llama a `PokemonParam::SetExp` (`f_7000726840`).
- **`PokemonParam::SetDefaultMoves` (`0x7000724180`, `main_165.c:16389`)**: Borra los 4 movimientos y enseña los últimos hasta 4 movimientos por nivel (`<= level`) del learnset de `(species, form)`.
- **`PokemonParam::ResetNicknameToSpeciesName` (`0x7000724310`, `main_165.c:16495`)**: Restaura el apodo al nombre localizado de la nueva especie.
- **`PokemonParam::RecalcStats` (`0x7000725bd0`, `main_165.c:18769`)**: `(param, full_heal)` recalcula HP máximo, stats y CP.
- **`PokemonParam::RecalcBattleStatsAndHeal` (`0x7000724370`, `main_165.c:16523`)**: Iguala HP actual = HP máximo, limpia estado alterado y restaura los PP al máximo (`f_7000726be0`).

### 9. Combate Múltiple Nativo (`rule == 1, multi_mode == 3`) — Equipos Independientes de 6 Pokémon

Verificados en `generated/main/main_215.c`, `main_216.c`, `main_224.c`, `main_225.c` y `main_231.c`:

| Símbolo lógico | Eevee 1.0.0 | Pikachu 1.0.0 | Descripción verificada |
|---|---|---|---|
| `BattleSetupParam::InitParties` | — | `0x70009cd7f0` (`main_215.c:8075`) | Asigna los 4 `PokeParty *` (`+0xB0` local, `+0xB8` enemigo1, `+0xC0` aliado, `+0xC8` enemigo2) y carga `TrainerData` (`+0x440/+0x448/+0x450`) cuando `desc.ally != 0` y `desc.enemy1 != 0` (`multi_mode = 3`) |
| `BTL_MAIN::InitPokeCon` | — | `0x70009d6c90` (`main_215.c:20125`) | Mapea `setup + 0xB0` y `setup + 0xC0` hacia `BTL_POKECON[0..3]` de forma relativa a `setup + 0x66` (`myClientID`): en Host (`0`) `[0]=local, [2]=aliado`; en Cliente (`2`) `[0]=aliado, [2]=local`. Ambos PCs obtienen `BTL_POKECON[0]=Host(1..6)` y `BTL_POKECON[2]=Cliente(1..6)` manteniendo `ev + 0x190` intacto |
| `BTL_MAIN::SaveBackParty` | — | `0x7000a52cc0` | Copia `BTL_POKECON[myClientID]` de vuelta a `setup + 0xB0` (`ev + 0x190`), de modo que `f_7000319b90` guarda nativamente SOLO los 1..6 Pokémon propios de cada jugador |
| `BTL_MAIN::InitPokeCons` | `0x70009d66c0` | `0x70009d66d0` (`main_215.c:19680`) | En combates offline (`f_70009d4980`/`f_70009d4a20`/`f_70009d4ad0`), `f_70009d6490` rellena `BTL_TRAINER_INFO[0..3]` (`0x40` bytes cada uno en `btl_main + 0x208..+0x2C8`) y justo después se ejecuta `f_70009d66d0` una sola vez antes de `f_70009d6710` (`f_70009d5d60`) y `f_70009d67d0` (`f_70009d5ea0`). En Host (`myClientID == 0`), ajusta `slot2.tr_type = 0x20`/`0x21` y `BattleView::GetRule` devuelve `3` en `TrainerModel::Load` para renderizar J2 (`f_7000afcb80`). En Cliente (`myClientID == 2`), intercambia slot `0 <-> 2` y llama a `f_70009d5130` para clonar un `MyStatus *` válido y con refcount propio en `slot0`, evitando el fallback al cargador NPC (`L_7000a995e8 -> NULL -> crash en f_70005ece90+26`) cuando `TrainerModel::Load` carga `view_slot == 0` |
| `BTL_MAIN::InitTrainerInfoFromMyStatus` | — | `0x70009d5130` (`main_215.c:17985`) | `(btl_main, slot_ptr, allocator, &myStatus_ptr)` asigna una copia fresca de `MyStatus` (`0x1C8` bytes, refcount=1), libera el puntero previo de `slot->myStatus` y tail-llama a `f_70009db910` (`main_216.c:923`) para rellenar nombre, sexo y `tr_type` (`0x20`/`0x21`). Llamado desde `on_btl_init_pokecon` en Cliente para dotar a `BTL_TRAINER_INFO[0]` de modelo de jugador válido (`L_7000a9944c -> f_70000b9430`) |
| `BtlUtil::IsAIClient` | `0x7000a54ce0` | `0x7000a54cf0` (`main_224.c:22267`) | Firma `(x0=rule, x1=is_comm, x2=multi_mode, x3=clientID)`, llamado en `LR = 0x70009ef9a0` (`main_216.c:27465`) al crear `BTL_CLIENT[0..3]`. En Cliente devuelve `1` para `x3 == 0` (`clientID == 0`) para crear `clients[0]` como proxy IA alimentado por TCP mientras `clients[2]` es el jugador humano local |
| `BTL_CLIENT::SendReply` | `0x7000a566c0` | `0x7000a566d0` (`main_224.c:24400`) | Envía toda respuesta de `BTL_CLIENT` a `BTL_SERVER` (`bit 0` de `x0` == `1` si fue aceptada). Captura `req 2` (turno), `req 4` (cambio por KO) y `req 5` (cambio en mitad de turno) del cliente humano local (`0` en Host, `2` en Cliente) y transmite el buffer `send_buf` (`0x2C` bytes) por TCP |
| `BTL_CLIENT::AI_ActSelect` | `0x7000a577f0` | `0x7000a57800` (`main_224.c:26173`) | Selección de acción IA (`req 2`). Para el proxy del jugador remoto (`cid=2` en Host, `cid=0` en Cliente), devuelve `0` hasta recibir el paquete TCP, copia el payload en `client + 0x230`, escribe `send_ptr`/`send_size` (`+0x220`/`+0x228`) y devuelve `1` |
| `BTL_CLIENT::AI_PokeIn` | `0x7000a58000` | `0x7000a58010` (`main_224.c:26986`) | Selección de reemplazo IA (`req 4` y `req 5`, emparejado 1:1 con el humano `f_7000a5d480` incluso si `faint_count == 0` o `bench_count == 0`). Inyecta el payload remoto recibido por TCP en `client + 0x230` |

**Offsets adicionales verificados en `BattleEvent` / `BattleSetupParam` / `BTL_CLIENT`:**
- `BattleEvent + 0x146` (`BattleSetupParam + 0x66`): `uint8_t myClientID` (`0` en Host, `2` en Cliente)
- `BattleEvent + 0x1A8` (`BattleSetupParam + 0xC8`): `PokeParty *enemy2_party` (Enemy 2 en Combate Múltiple)
- `BTL_MAIN + 0x208 + i * 0x40` (`i = 0..3`): `BTL_TRAINER_INFO[i]` (`+0x00 MyStatus *`, `+0x28 uint16_t trainer_id`, `+0x2A uint16_t tr_type`)
- `BTL_CLIENT + 0x1FA`: `uint8_t clientID` (`0`=Host, `1`=Enemy1, `2`=Client, `3`=Enemy2)
- `BTL_CLIENT + 0x21C`: `uint32_t req_type` (`2`=TurnAction, `4`=FaintSwitch, `5`=MidSwitch)
- `BTL_CLIENT + 0x220`: `void *send_ptr` (normalmente apunta a `client + 0x230`)
- `BTL_CLIENT + 0x228`: `uint32_t send_size` (`0x2C` = 44 bytes)
- `BTL_CLIENT + 0x230`: `uint8_t send_buf[0x2C]`
- `BTL_CLIENT` constructor (`0x7000a55558`, `main_224.c:22912`): invoca `BtlRandom::Initialize()` incondicionalmente para los 4 clientes (`0..3`) en el mismo orden en Host y Cliente, garantizando paridad total de RNG.

### 10. Teletransporte Nativo (`MapChange`) y Clasificación de Eventos (`Case A` y `Case B`)

Verificados en `generated/main/main_052.c`, `main_053.c`, `main_037.c`, `main_038.c`, `main_068.c`, `main_070.c`, `main_073.c` y `main_027.c`:

| Símbolo lógico | Eevee 1.0.0 | Pikachu 1.0.0 | Eevee 1.0.2 | Descripción verificada |
|---|---|---|---|---|
| `OW_MAP_CHANGE` (`Field::RequestMapChange`) | `0x70002901a0` | `0x7000290170` (`main_052.c:24409`) | `0x7000290070` | Crea y encola un `MapChangeEvent` en `EventManager`. Maneja tanto **Caso A** (mismo `area_id` exterior, streaming de `zone_hash` + recolocación de J1/compañero/cámara) como **Caso B** (distinto `area_id`, carga de escena interior/exterior por `area_name`) |
| `GOT_HEAP_MGR` | `0x70015faab8` | `0x70015faab8` (`main_068.c:10878`) | `0x70015faab8` | GOT slot fijo entre builds: `FieldEventHeap = *(*(*(0x70015faab8)) + 0x68)` (`gfl::heap::HeapBase *`), primer argumento (`x0`) de `OW_MAP_CHANGE` |

**Firma verificada de `OW_MAP_CHANGE` (`f_7000290170`):**
- `x0`: `FieldEventHeap` (`gfl::heap::HeapBase *`, verificado en `f_7000292770` `main_053.c:2595-2601` y en `main_068.c:10878-10888`, `main_073.c:5423-5443`).
- `x1`: `const WarpData *` (`0x80` bytes alineados a 16).
- `x2`: `2` (transición fade/warp limpia, igual que `ZenmetsuEvent` `main_052.c:18470`).
- `x3`: `0xcbf29ce484222645` (FNV1a-64 cadena vacía, sin script post-warp interno).
- `x4`: `0xffffffff` (BGM/transición por defecto).
- `x5`: `0` (`is_door = false`).
- `x8`: `&out_handle` (smart pointer con refcount; liberar vía `vtbl + 0x18` si es no nulo, igual que `main_068.c:10889-10894`).

**Layout verificado de `WarpData` (`0x80` bytes, `f_7000210f10` / `f_7000210f50` en `main_037.c:9073-9124`):**
- `+0x00`: `uint64_t area_hash` (`area_id` de `scene_obj + 0x58`).
- `+0x08`: `uint64_t zone_hash` (`map_id` de `zone_obj0 + 0x3C0`).
- `+0x10`: `uint32_t 0` (padding `+0x14..+0x1F = 0`).
- `+0x20`: `float pos[4]` (`{ x, y, z, 0.0f }` desde `PlayerEntity + 0xB0`).
- `+0x30`: `float quat[4]` (`{ qx, qy, qz, qw }` desde `PlayerEntity + 0xA0`; identidad `{0, 0, 0, 1}` si norma nula).
- `+0x40`: `char area_name[64]` (nombre null-terminated de `scene_obj + 0x60`, usado por `MapChangeEvent::OnStart` `f_7000290340` `main_052.c:24583-24609`).

**Clasificación de callers de `EventSystem::StartScript` (`OW_AMX_EVENT_START`, `lr = c->x[30]`):**
Los offsets relativos desde `fu = rt_addr(OW_FIELD_UPDATE)` y `ev = rt_addr(OW_AMX_EVENT_START)` son constantes entre builds:
- **Auto-disparados (`EV_FLAG_AUTO_TELEPORT`, activan teletransporte automático de compañero):**
  - `x0 == 0x233d326bbb672632` o `lr == fu + 0x2048` (`f_70002fa830`, `main_068.c:9938`): línea de visión de entrenador.
  - `lr == fu + 0x1160` (`f_70002f9680`, `main_068.c:8850`): trigger posicional / POS event (emboscadas de rival, evento de Oak, Team Rocket, historia).
  - `lr == fu + 0x5334` (`f_70002fd9d0`, `main_068.c:13562`): trigger automático de zona/objeto.
  - `lr == ev - 0x1300` o `lr == ev - 0x1260` (`f_7000179470` / `f_7000179510`, `main_027.c:8377,8428`): scripts de historia encolados al entrar a zona/escena.
- **Manuales / locales (solo sincronizan si ambos están ya en la misma zona, NO arrastran al compañero):**
  - `f_70002fc1f0` (`main_068.c:12009..12813`), `f_70002f8fa0` (`main_068.c:8391`), `f_7000305294` (`main_070.c:5113`) — protegidos por pulsación de botón A (carteles, Enfermera Joy, NPCs de pueblo, objetos, compañero Pikachu/Eevee).
  - `f_700030690c` (`main_070.c:6738`, contador de pasos / repelente) y `f_700031f560` (`main_073.c:3697`, técnica secreta).

## 11. Intercambio Pokémon Online (`runtime/net/net_trade.c`)

Verificado en la rutina nativa de finalización de intercambio del juego (`main_184.c:20820-20975`, *Pokémon: Let's Go, Pikachu!* 1.0.0) y en los métodos de `PokemonParam` / `CoreParam` (`main_165.c`, `main_166.c`, `main_032.c`, `main_236.c`):

### Cadena de punteros desde `FieldSystem` (`field_sys`)
- `field_mgr      = *(uint64_t *)(field_sys + 0x98)` (`OFF_FIELDSYS_MGR`)
- `poke_party     = *(uint64_t *)(field_mgr + 0x60)` (`OFF_FIELDMGR_PARTY`: `slots[6]` en `+0x58`, `count` en `+0x88`)
- `save_container = *(uint64_t *)(field_mgr + 0x58)` (verificado en `main_184.c:20824, 20867` y `main_236.c:18826`)
  - `my_status  = *(uint64_t *)(save_container + 0x78)` (`MyStatus *`, verificado en `main_184.c:20825` y `main_236.c:18827`)
  - `zukan_work = *(uint64_t *)(save_container + 0x88)` (`ZukanWork *`, Pokédex, verificado en `main_184.c:20868`)
- `core_param     = *(uint64_t *)(pokemon_param + 0x98)` (`OFF_PARAM_CORE`)

### Funciones nativas verificadas (Pikachu 1.0.0)

| Función | Pikachu 1.0.0 | Fuente | Firma / Notas |
|---|---|---|---|
| `CoreParam::Serialize` | `0x7000729a50` | `main_165.c:23619` | `(CoreParam *core, void *buf_260)` — serializa PB7 completo (260 bytes: `0xE8` core + `0x1C` calc) |
| `CoreParam::Deserialize` | `0x7000729bb0` | `main_165.c:23727` | `(CoreParam *core, const void *buf_260)` — restaura PB7 completo en un `PokemonParam` existente |
| `PokemonParam::GetSpecies` | `0x70007248f0` | `main_165.c:16941` | `(PokemonParam *p) -> uint16_t` |
| `PokemonParam::GetForm` | `0x70007269f0` | `main_165.c:19873` | `(PokemonParam *p) -> uint8_t` (Partner Pikachu: `species=25, form=8`; Partner Eevee: `species=133, form=1`) |
| `PokemonParam::GetLevel` | `0x70007266b0` | `main_165.c:19635` | `(PokemonParam *p) -> uint8_t` |
| `PokemonParam::GetHp` | `0x7000726520` | `main_165.c:19512` | `(PokemonParam *p) -> uint16_t` |
| `PokemonParam::GetStat` | `0x7000725d00` | `main_165.c:18852` | `(PokemonParam *p, uint32_t stat_idx) -> uint16_t` (`0=MaxHP`) |
| `CoreParam::GetCP` | `0x700072a740` | `main_165.c:24603` | `(CoreParam *core) -> uint16_t` (lee `calc_data + 0x16` con descifrado automático) |
| `PokemonParam::IsNicknamed` | `0x7000727dd0` | `main_165.c:21337` | `(PokemonParam *p) -> bool` |
| `PokemonParam::GetNickname` | `0x7000727df0` | `main_165.c:21353` | `(PokemonParam *p, uint16_t *out_utf16, uint32_t max_chars=13)` (verificado en `main_165.c:21419-21421`) |
| `PokemonParam::IsShiny` | `0x7000728c30` | `main_165.c:22438` | `(PokemonParam *p) -> bool` |
| `CoreParam::IsFemale` | `0x700072d860` | `main_166.c:1284` | `(CoreParam *core) -> bool` |
| `CoreParam::IsGenderless` | `0x700072d990` | `main_166.c:1371` | `(CoreParam *core) -> bool` |
| `Trade::UpdateHandlingTrainer` | `0x7000b0c4c0` | `main_236.c:18778` | `(PokemonParam *p, MyStatus *my_status)` — actualiza Handling Trainer/memorias y llama a `RecalcBattleStatsAndHeal` (`main_184.c:20838`) |
| `ZukanWork::RegisterCaught` | `0x70001cffb0` | `main_032.c:23161` | `(ZukanWork *zukan, PokemonParam *p)` — registra especie/forma/shiny/género en la Pokédex (`main_184.c:20881, 20962`) |
| `PokemonParam::OnTradeReceived` | `0x7000728ed0` | `main_165.c:22660` | `(PokemonParam *p)` — recalcula stats (`f_7000725bd0(p, 1)`) y resetea flags de intercambio en `CoreParam` (`main_184.c:20883`) |
| `PokemonParam::RecalcBattleStatsAndHeal` | `0x7000724370` | `main_165.c:16523` | `(PokemonParam *p)` — actualiza bloque `calc_data` y CP (`main_184.c:20885`) |
| `PokemonParam::CheckTradeEvolution` | `0x7000728380` | `main_165.c:21816` | `(PokemonParam *p, PokemonParam *other, uint32_t *out_species, uint32_t *out_route) -> bool` (`main_184.c:20935`) |
| `PokemonParam::Evolve` | `0x70007283f0` | `main_165.c:21848` | `(PokemonParam *p, uint32_t new_species, uint32_t evo_route)` — evoluciona conservando mote personalizado y recalculando stats/CP (`main_184.c:20939`) |
| `Pml::GetSystem` | `0x700073b450` | `main_165.c:21413` | `() -> PmlSystem *` (`*(uint8_t *)(ret + 0x308)` = idioma activo del juego) |
| `Pml::GetSpeciesName` | `0x700071fab0` | `main_165.c:10747` | `(uint16_t *out_utf16_13, uint32_t species, uint32_t lang)` — obtiene el nombre localizado de especie desde los textos del juego |

## 12. Duelos PvP Online entre Jugadores (`runtime/net/net_battle.c`)

Verificado en `main_032.c`, `main_052.c`, `main_165.c`, `main_215.c`, `main_216.c`, `main_217.c`, `main_225.c` y `main_231.c` (*Pokémon: Let's Go, Pikachu!* 1.0.0):

### Mapeo simétrico de clientes (`myClientID`, `ev + 0x146` / `setup + 0x66`)
- **Formato 1v1 Individual (`btype=0, ally=0, enemy0=1, enemy1=0`)** -> `rule = 0, multi_mode = 0`.
- **Formato 2v2 Doble (`btype=1, ally=0, enemy0=1, enemy1=0`)** -> `rule = 1, multi_mode = 0` (`main_052.c:19920-19925`).
- En `BTL_MAIN::InitParties` (`f_70009d6c90`, `main_215.c:20125-20209`) y `f_70009d6440` (`main_215.c:19361-19380`):
  - **Host (`myClientID = 0`)**: `setup + 0xB0` (equipo local Host) -> `BTL_POKECON[0]`; `setup + 0xB8` (equipo remoto Cliente) -> `BTL_POKECON[1]`.
  - **Cliente (`myClientID = 1`)**: `setup + 0xB8` (equipo remoto Host) -> `BTL_POKECON[0]`; `setup + 0xB0` (equipo local Cliente) -> `BTL_POKECON[1]`.
- En `f_70009ef8f0`: el cliente `cid == myClientID` se instancia nativamente como Humano (`Type 0`), mientras que `cid != myClientID` consulta `BtlUtil::IsAIClient` (`0x7000a54cf0` / Eevee `0x7000a54ce0`, `LR = 0x70009ef9a0`). Forzando retorno `1` para `cid == 0` en el Cliente, ambos PCs sincronizan decisiones (`req 2`, `req 4`, `req 5`) mediante `BTL_CLIENT::SendReply` (`0x7000a566d0`) + `AI_ActSelect` (`0x7000a57800`) + `AI_PokeIn` (`0x7000a58010`) con el mismo flujo determinista `BtlRandom` (`xoroshiro128+`).
- Perspectiva de resultado (`f_7000a66670`, `main_225.c:21014-21063`): calcula `setup + 0x508` (`result`) comparando `winner_cid` contra `myClientID`, por lo que victoria/derrota se evalúa automáticamente desde el punto de vista de cada jugador.

### Avatares 3D y Nombres Reales (`MyStatus` + `BTL_TRAINER_INFO[0..1]`)
- `MyStatus *` del jugador local en overworld: `field_sys + 0x98 -> field_mgr + 0x58 -> save_container + 0x78` (Sección 11).
- `MyStatus::CopyFrom` (`f_70001c9c80`, `main_032.c:15480-15487`): copia exactamente `0x168` (360) bytes desde `MyStatus + 0x58` (`0x58..0x1BF`).
  - Género (`MyStatus + 0x5D`, `f_70001c9d00`): `0 = chico (tr_type 0x20)`, `1 = chica (tr_type 0x21)`.
  - Nombre UTF-16LE (`MyStatus + 0x90`, `f_70001c9c90` / `f_70001c9cb0`, `main_032.c:15488-15507`): hasta `0xD` (13) caracteres UTF-16 (offset `+0x38` dentro del bloque de `0x168` bytes).
- `BTL_MAIN::InitTrainerInfoFromMyStatus` (`f_70009d5130`, `main_215.c:17985-18060`) y `f_70009db910` (`main_216.c:923-1010`):
  - Asigna un `MyStatus` (`0x1C8` bytes) con refcount válido en `slot + 0x00`, copia `src + 0x58` (`0x168` bytes), actualiza `tr_type`/`gender`/`StrBuf` de nombre y limpia campos NPC (`+0x18`, `+0x20`, `+0x30`, `+0x3C`, `+0x3E`).
  - En `TrainerModel::Load` (`f_7000a99170`, `main_231.c:11476-11740`) y `TrainerModel::GetClientID` (`f_7000a999b0`, `main_231.c:12030-12047`), si `BattleView::GetCommMode` (`vtable+0x700` -> `f_7000a7e200` -> `f_7000a6e7b0`, Pikachu `0x7000a6e7b0` / Eevee `0x7000a6e7a0`) devuelve `1`, traduce `view_slot -> clientID` mediante `vtable+0x770` (`f_7000a6eec0` -> `f_70009da050` `ViewPosToBtlPos`), logrando que en el Cliente (`myClientID = 1`) `view_slot 0` cargue su propio avatar (`BTL_TRAINER_INFO[1]`) y `view_slot 1` el del Host (`BTL_TRAINER_INFO[0]`). Hook filtrado por `LR = 0x7000a991b0` y `LR = 0x7000a999d0`.
  - En combates normales 1v1/2v2 (`f_70009d4760`, `main_215.c:17146`), el juego llama a **`BTL_MAIN::InitTrainers`** (`f_70009d4d70`, Pikachu `0x70009d4d70` / Eevee `0x70009d4d60`) — **NO** a `f_70009d66d0` (`InitPokeCons`, exclusivo de Multi Battle `f_70009d4980`). Al envolver `BTL_MAIN::InitTrainers` justo antes de `f_70009d5ea0`: el Host puebla `slot 1` (`btl_main + 0x248`) con el `MyStatus` del Cliente; el Cliente intercambia `slot 0` (`+0x208`) `<->` `slot 1` (`+0x248`) (evitando crash `NULL + 0xC5` en `f_70001c9ea0` al leer `BTL_TRAINER_INFO[myClientID].my_status`) y puebla `slot 0` con el `MyStatus` del Host; en ambos se libera y pone a cero el `StrBuf *` residual de clase de entrenador NPC en `opp_slot + 0x10` (misma secuencia vtable `+0x18` sobre `obj + 72` que `f_70009d4130`).

### Flags de Combate sin Penalización (Sin Centro Pokémon, Sin Pérdida de Dinero, Sin EXP/Objetos, Curación Completa)
- **`TrainerBattleDesc.flags` (`desc + 0x10`) = `0x16`** (`bit 1 | bit 2 | bit 4`):
  - `bit 1 (0x02)` -> `main_052.c:19883`: fija `ev + 0x584 = 1` (`setup + 0x4A4 = 1`), fuerza premio económico = `0` (`main_215.c:15879`).
  - `bit 2 (0x04)` -> `main_052.c:19644`: fija `ev + 0x737 = 0` (`reflect_result = 0`), State 5 (`main_052.c:19076-19078`) omite `BattleResultReflectEvent` para no sobrescribir equipo guardado, EXP, HP, PP ni dinero.
  - `bit 4 (0x10)` -> `main_052.c:19889`: activa `ev + 0x574 |= 0x40` (`NO_LOSE_PENALTY` / `NO_BLACKOUT`):
    - State 7 (`main_052.c:19296`): omite por completo `ZenmetsuEvent` / teletransporte al Centro Pokémon.
    - `f_700028d6f0` (`main_052.c:21068`): restaura la música normal del mapa incluso en derrota.
    - `BTL_CLIENT` (`main_225.c:1045, 1270`): omite los diálogos de desmayo/pérdida de dinero/corrida al Centro Pokémon.
- **`BattleSetupParam.flags` (`ev + 0x574`) |= `0x40 | 0x2000 | 0x4000`**:
  - `0x2000 | 0x4000`: bloquea el uso de la Bolsa en combate (`main_225.c:5206-5218`) y desactiva la ganancia de EXP durante el combate (`main_217.c:27784-27792`).
- **Flags de ciclo de vida de `BattleEvent`**: `ev + 0x734 = 1`, `ev + 0x735 = 1`, `ev + 0x736 = 1` (`skip_auto_zenmetsu`), `ev + 0x737 = 0` (`reflect_result`), `ev + 0x738 = 1`, `ev + 0x739 = 1` (`FieldResumeEvent` en las mismas coordenadas), `ev + 0x73A = 1`, `ev + 0x73B = 1`.
- **Corrección de pantalla negra al volver al overworld (`BattleEvent::OnUpdate` State 8 -> 9 -> 10 -> 12)**:
  - Tabla de saltos verificada en `0x7000f4d08c` (`f_700028be50`, `main_052.c:18799-18809`): `State 8 = 0x700028bfa0`, `State 9 = 0x700028c2c0`, `State 10 = 0x700028bfd0`, `State 11 = 0x700028bff0`, `State 12 = 0x700028c378`.
  - `BattleEvent::PushFieldResume` (`f_700028d960`, `main_052.c:21313-21315`) crea `FieldResumeEvent` con `m_fadeMode = 2` (`+0x88 = 2`), por lo que `FieldResumeEvent::OnUpdate` (`f_7000293730`, `main_053.c:3998-4011`) omite el fade-in dejando la pantalla negra a cargo de `BattleEvent`.
  - Sin embargo, en el binario original de Switch, `BattleEvent::OnUpdate` State 8 (`L_700028bfa0`, `main_052.c:18947-18970`) tiene un fallo de *fallthrough* (falta un `break` tras `L_700028bfbc`): incrementa `ev + 0x68` de `8 -> 9`, pero cae inmediatamente en `L_700028bfc0` sobrescribiendo `ev + 0x68 = 12 (0xc)` y saltándose `State 9` (`L_700028c2c0`: `f_700011ecb0(fadeMgr, 0, 1, 2)` fade-in nativo) y `State 10` (`L_700028bfd0`: espera `f_700011ed90(fadeMgr, 0)`). En combates AMX normales no se nota porque el script AMX ejecuta su propio `FADE_IN`, pero en combates standalone (Duelos PvP y Cliente Co-op lanzado desde `FieldUpdate`) dejaba el fade negro permanente. El hook en `on_battle_event_update_hook` corrige `ev + 0x68: 12 -> 9` al salir de State 8 para dichos combates.
- **Curación completa (HP + PP + Estados)**: `PokemonParam::RecalcStats(param, 1)` (`0x7000725bd0`) + `PokemonParam::RecalcBattleStatsAndHeal(param)` (`0x7000724370`, llama internamente a `f_7000726be0` que restaura el PP de los 4 movimientos al máximo, `f_7000730d80` HP al máximo y `f_7000730a20` limpia estado). Aplicado a las copias de batalla en State 0 y al equipo guardado local al volver al overworld.

## 13. Expansión Pokédex Nacional y Megaevoluciones (Pikachu 1.0.0)

Verificados en `main_014.c`, `main_027.c`, `main_032.c`, `main_033.c`, `main_069.c`, `main_084.c`, `main_165.c`, `main_166.c`, `main_191.c`, `main_196.c` y `main_240.c`:

| Símbolo lógico | Pikachu 1.0.0 | Fuente | Descripción verificada |
|---|---|---|---|
| `PokeResourceCatalog::Find` | `0x7000173fc0` | `main_027.c` | Busca `(species, form, gender, rare, extra)` en `poke_resource_table.gfbpmcatalog`; sin límite de especie |
| `Zukan::GetKantoDexNo` | `0x7000176c50` | `main_027.c:5282` | Lee `((uint16_t*)0x7000f4a278)[species]`. Hookeado en `runtime/fnhook.c` (`natdex_display_hook`) **solo** para los 4 callers de pantalla UI verificados (`0x700087e978` `main_191.c:857`, `0x70008df4d0` `main_196.c:19855`, `0x70008e2290` `main_196.c:23392`, `0x7000b34d60` `main_240.c:10702`) para mostrar el Nº Nacional (`1..809`) cuando la tabla de Kanto devuelve `0`, sin afectar a los otros 12 callers que indexan arrays de guardado de Kanto (153 entradas) |
| `WazaOboe::Load` | `0x7000720510` | `main_165.c:11590` | Carga `bin/pokelib/waza_oboe/wot_%03d.bin` (máx. `0xDC` = 220 B, hasta 54 pares `u16 move, u16 lvl` terminados en `FFFF,FFFF`). Como el preloader (`main_032.c:28377`) solo precarga `0..151` y `808..809` y `bin/pokelib/waza_oboe/` no existe como directorio en la RomFS base, `waza_oboe_load_hook` en `runtime/fnhook.c` carga `wot_%03d.bin` directamente vía `mod_romfs_override()`. Todas las entradas usan solo los 230 movimientos con `ewXXX.bseq` |
| `IconPokemon::GetTextureName` | `0x70003764a0` | `main_084.c:3164` | Lee dinámicamente `bin/app/icon_pokemon/pokecaplist.bin` (`size >> 3` entradas ordenadas de 8B: `u16 sp, u16 form, u16 0, u16 gender_code`) y busca `poke_icon_%03d_%02d{s|m|f|n}_n^j` en `bin/app/icon_pokemon/dummy.arc` -> `timg/__Combined.bntx` (`68x56`, `A1B5G5R5_UNORM` `0x501`, Tegra `blkh=3`, `0x3000` B/icono) |
| `GflxFileRead::AllocBuf` (`file_heap.c`) | `0x700002664c`, `0x700010804c`, `0x700015000c` | `main_003.c:1720`, `main_019.c:12298`, `main_025.c:10643` | Callers adicionales de `HeapBase::Allocate` (`0x700001b910`) para buffers de lectura `nn::fs::ReadFile` (`f_7000023990`). Añadidos a `runtime/hle/file_heap.c` junto a `0x7000032260` para redirigir archivos grandes de mods (como `dummy.arc` ampliado) a la reserva de 256 MB (`0x7310000000`) cuando el heap hijo se queda sin espacio |
| `MegaEvolution::Load` | `0x700071ff10` | `main_165.c` | Carga archivos sueltos `romfs:/bin/pokelib/mega_evolution/mega_%03d.bin` (16 B; `method = 3` habilita Megaevolución sin objeto equipado) directamente desde RomFS (no empaquetados en `.gfpak`) |
| `MegaEvolution::CheckMethod3` | `0x7000723560`, `0x70007236b0` | `main_166.c` | Verifica `method == 3` en `mega_XXX.bin` sin requerir Megapiedra equipada; invocados desde `CanSpeciesMegaEvolve` (`0x70009e7c50` -> `0x7000728920`) |
| `BattleUI::GetMegaButtonType` | `0x7000acaa20` | `main_230.c` | Determina si aparece el botón de Megaevolución (`0` oculto, `1` Mega única, `2` dual X/Y). El código base solo comprueba las 15 especies de Kanto; hookeado en `runtime/fnhook.c` (`mega_ui_btn_hook`) para habilitar las 33 especies Mega no-Kanto verificando `Bag::HasItem` para su Megapiedra correspondiente (vía cadena `*(0x70015fa000 + 0xd08) -> +0x0 -> +0x98 -> +0x58 -> +0x68`), `CanSpeciesMegaEvolve` (`0x70009e7c50`), estado de aliado (`0x7000ac0a50`) y límite de 1 Mega por combate (`0x70009db010`) |
| `Battle::CanTrainerUseMegaStone` | `0x7000a69840` | `main_224.c` | Verifica `(btl, client, species, target_form)` al ejecutar la Megaevolución en turno. Hookeado en `runtime/fnhook.c` (`mega_stone_check_hook`) para las 33 especies Mega no-Kanto (`tf == 0 || tf == 1`) comprobando `Bag::HasItem` para la Megapiedra de la especie, dejando intactas las 15 especies de Kanto (`sp <= 151`) |
| `BattleView::GetMegaEvoSeq` | `0x7000a81750` | `main_226.c` | Selecciona la secuencia `.bseq` de Megaevolución; soporta de serie los 48 slots Mega y usa `em000_0.bseq` como secuencia genérica para las 33 especies Mega no-Kanto |
| `SaveData::ValidatePokeList` | `0x7000131d30` | `main_022.c:5895` | Validador anti-hack al cargar la partida (`void`): convierte en Huevo Malo debilitado (`CoreParam::SetBadEgg` @ `0x7000728250`) cualquier Pokémon fuera de Kanto (`1..151`, `808..809`) o con forma/ataques no-LGPE. Hookeado en `runtime/fnhook.c` (`save_validate_pokelist_hook`) para omitirlo y preservar Pokémon de la Pokédex Nacional al guardar/cargar |
| `Bag::HasItem` | `0x70001c95d0` | `main_032.c` | `(Bag *bag, uint16_t item_id, uint32_t count) -> bool`. Consulta `field_pocket.dat[item_id] & 7` vía `ItemData::GetFieldPocket` (`0x700071d2e0`, tabla cargada en `0x700163ea48` por `0x700071cff0`); rechaza objetos con bolsillo `> 6` (las 32 Megapiedras no-Kanto tienen `0x07` en stock y requieren `0x05` en `bin/pokelib/item/field_pocket.dat` + `+0x08 = 0x029F` en `bin/pokelib/item/itemXXX.dat`) |
| `Bag::GetItemCount` | `0x70001c9720` | `main_032.c` | `(Bag *bag, uint16_t item_id) -> uint32_t`. Hookeado en `runtime/fnhook.c` (`bag_get_count_shop_hook`) exclusivamente para los return sites de compra en tienda `lr == 0x70008a0ce4` / `0x70008a0d08` (`f_70008a04b0`, `main_192.c:16666-16724`): para Megapiedras no-Kanto devuelve `998` si no se posee (activa la ruta nativa `L_70008a0e58` de compra directa de 1 unidad sin `udiv32(money, 0)`, permitiendo precio `0₽`) o `999` si ya se posee (evita duplicados) |
| `ItemData::GetParam` | `0x700071ca60` | `main_165.c` | Lee los campos de `bin/pokelib/item/itemXXX.dat` (36 B: `u16[+0x00]` = `precio / 10`, `u16[+0x08]` = flags+bolsillo `0x029F` para bolsillo 5 de Megapiedras, `u8[+0x0F]` = índice de orden en Bolsa). Lista de Tienda Pokémon en `bin/app/shop/shop_data.bin` (FlatBuffer: `field[1][0]` = Tienda estándar con 9 niveles de medalla `tier[0..8]`, vectores `u32` de `item_id`) |

## 14. Sincronización de Pokémon Acompañante en Overworld Cooperativo (`PKT_FOLLOW_POKE`)

Verificados en `main_046.c`, `main_068.c`, `main_070.c` y `main_165.c`:

| Símbolo lógico | Eevee 1.0.0 | Pikachu 1.0.0 | Eevee 1.0.2 | Fuente | Descripción verificada |
|---|---|---|---|---|---|
| `GetFollowPokemonParam` (`OW_GET_FOLLOW_PARAM`) | `0x7000245020` | `0x7000244ff0` | `0x7000244ef0` | `main_046.c:16612` | `(uint32_t player_idx, uint64_t zone_hash) -> PokemonParam *`. Invocada cada frame desde `Field::SyncFollowPoke` (`f_7000303c20`, `main_070.c:3769`) y al cargar mapa (`f_70002448f0`, `main_046.c:16209`). En vanilla, para `player_idx == 1` (J2) escoge `(follow_slot + 1) % count` del equipo **local** vía `GetFollowPartySlot` (`0x70002462b0`, `PokeParty + 0x89`). Hookeada en `runtime/net/net_overworld.c` (`on_get_follow_param`) para enviar el `PB7` (260 B) del acompañante real de J1 (`PKT_FOLLOW_POKE = 21`) y devolver el `PokemonParam *` deserializado del par remoto para `player_idx == 1` (o `NULL` si está guardado en su Poké Ball). |
| `GetFollowPartySlot` | `0x70002462e0` | `0x70002462b0` | `0x70002461b0` | `main_046.c:17982` | Lee `PokeParty + 0x89` (`uint8_t follow_slot`, `f_7000722900`) y `PokeParty + 0x88` (`uint8_t count`, `f_7000721ac0`). |
| `PokemonParam::Create` (`PK_PARAM_CREATE`) | — | `0x7000722970` | — | `main_165.c:14335` | `(unused, heap, &heap, &species, &level, &id) -> PokemonParam *` (`0xB8` B, `CoreParam *` en `+0x98`). Usada para alojar un único `PokemonParam` persistente en el heap permanente de `PokeParty` (`*(party + 0x08)`) donde se deserializa el acompañante remoto (`CoreParam::Deserialize` @ `0x7000729bb0`). |

## 15. Sincronización de Pokémon Salvajes en Overworld (Host-Autoritativo, `runtime/net/net_wild.c`)

Verificados en `main_037.c`, `main_042.c`, `main_046.c`, `main_068.c`, `main_069.c` y `main_070.c` (Pikachu 1.0.0):

| Símbolo lógico | Pikachu 1.0.0 | Fuente | Descripción verificada |
|---|---|---|---|
| `ActorManager` (`entity_mgr`) | `field_mgr + 0x90` | `main_069.c:123` | Array de actores activos `actors = *(entity_mgr + 0x130)`, contador `count = *(entity_mgr + 0x138)`, allocator `*(entity_mgr + 0x58)`, contexto `entity_mgr + 0x68`, cola pendiente `entity_mgr + 0xF0` (commit vía `vtable[+0x50](entity_mgr, 1)`). |
| `EncountPokemon` vtable & struct | `*(0x70015fe9d8) + 0x10` (`0x10D0` B) | `main_042.c:13850`, `main_069.c:5271` | Offsets verificados: `+0xA0` quat `float[4]`, `+0xB0` pos `float[4]`, `+0xC0` dirty `u8`, `+0x40C` gender `u32`, `+0x410` is_shiny `u8`, `+0xF0C` level `u32`, `+0xF10` weight `u16`, `+0xF12` height `u16`, `+0xF14` aura_size_type `u32` (`0..4`), `+0xF18..+0xF2C` IVs `u32[6]`, `+0xF30` spawn_type `u32` (`0` tierra, `4` cielo), `+0xF38` area_hash `u64`, `+0xF44` life_timer `u32`, `+0x10B0` spawn_origin `float[4]`, `+0x10C4` idle_ctr `u32`. Despawn vía `vtable[+0x68](poke)`, check pending-remove vía `vtable[+0x78](poke)`, carga modelo/partículas vía `vtable[+0x108](poke)`. |
| `WildSpawnGround` / `WildSpawnSky` | `0x70002fe0c0` / `0x7000300f70` | `main_069.c:42`, `main_070.c:317` | Generadores aleatorios de Pokémon salvajes (tierra/agua/hierba y cielo). Suprimidos en el Cliente mientras está en el mismo mapa que el Host. |
| `EncountPokemon::ctor` + `PushPending` | `0x7000233600` / `0x7000229940` | `main_042.c:13819`, `main_069.c:5371` | Construcción exacta de `EncountPokemon` a partir de la plantilla FlatBuffer de zona (`field_mgr + 0xD8 -> +0x170`, vector `+0xE`, `species_hash` vía `f_7000245690`, forma vía `f_70000a87a0` + `f_70000d4af0`). |
| `EncountPokemon` AI helpers | `0x7000237e20`, `0x70002383c0`, `0x70002388e0` | `main_046.c:1376, 1762, 2133` | IA de alerta, aproximación/huida y deambulación aleatoria. Suprimidos en el Cliente para los Pokémon replicados desde el Host, cuya posición/rotación se interpola desde el flujo UDP a 20 Hz (`WILD_UDP_MAGIC`). |
| `WILD_BUILDER` (`f_70003058c0`) | `0x70003058c0` (Eevee `0x70003058f0`) | `main_070.c:5553` | Disparado al tocar P1 un Pokémon salvaje (`*(EncountPokemon **)x1`). Observado en ambos lados para enviar `PKT_WILD_DESPAWN` (Host->Cliente) o `PKT_WILD_CLAIM` (Cliente->Host) y eliminar inmediatamente ese Pokémon del mundo del otro jugador. |

## 13. Sincronización de Entrenadores Derrotados (`FlagWork` — Pikachu 1.0.0)

Verificado en `generated/main/main_068.c` (`f_70002fa830`, loop de línea de visión de entrenadores) y `generated/main/main_029.c` / `main_070.c`:

| Símbolo / Offset | Dirección / Valor | Evidencia | Uso en Co-op |
|---|---|---|---|
| `FieldTrainerObject::IsPlayerInSight` | `0x70002768b0` (Eevee `0x70002768e0`) | `main_068.c:9915` | Llamada cada frame para cada `FieldTrainerObject` del mapa con `x0 = actor`. Permite descubrir el `flag_hash` de todos los entrenadores del mapa sin tocar otros actores. |
| `FieldTrainerObject + 0xD48` (`+0x50 + 0xCF8`) | `uint64_t flag_hash` | `main_068.c:9917` | Hash FNV-1a de 64 bits en `FlagWork` que marca si el entrenador ya fue derrotado (`0xcbf29ce484222645` = vacío). |
| `SaveContainer + 0x80` (`OFF_SAVE_FLAGWORK`) | `FlagWork *` | `main_029.c:10221`, `main_070.c:20095` | Puntero `FlagWork` dentro de `save_container = *(field_mgr + 0x58)`. |
| `FlagWork::GetFlag` | `0x70001c3f80` | `main_068.c:9925` | Devuelve `1` si el entrenador ya fue derrotado (evita que vuelva a retar). |
| `FlagWork::SetFlag` | `0x70001c41b0` (Eevee `0x70001c41e0`) | `main_032.c:7705`, `main_029.c:10234` | Observado en `net_battle.c`: si `hash` pertenece a un `FieldTrainerObject` del mapa, envía `PKT_TRAINER_FLAG` (`28`) al compañero, que lo aplica en `FIELD_UPDATE`. |

## 14. Scripts estrictamente locales en `EventSystem::StartScript` (filtro anti-crash Co-op)

Verificados en `generated/main/main_073.c`, `main_068.c` y `main_059.c`:

| Script / Función | Hash / Dirección | Evidencia | Motivo del filtro local |
|---|---|---|---|
| Interacción con Pokémon acompañante / objeto oculto (`!`) | `0x2cb99d3d7d01b7a9` (`f_700031f560`) | `main_073.c:3697`, `main_059.c:18056` (`f_70002bbb50`) | Si se reenvía `PKT_EVENT_START` al par remoto cuando su acompañante no tiene un `!` activo, `f_70002bbb50` desreferencia `NULL + 0x50` y crashea. Filtrado en TX y RX en `runtime/net/net_overworld.c`. |
| Recogida de objeto de suelo / oculto | `0xe50eab89579be4ca` | `main_068.c:12185` | Cada jugador gestiona su propia mochila y flags de objetos del mapa; filtrado en TX y RX en `runtime/net/net_overworld.c`. |
