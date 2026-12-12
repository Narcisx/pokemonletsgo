/* KantoLink i18n (Español / English) */

window.KantoI18n = (function () {
  let currentLang = "es";

  // Exact static Spanish -> English map for index.html elements, options, placeholders, and tooltips
  const EN_STATIC = {
    // Sidebar & Topbar
    "LISTO": "READY",
    "Ajustes": "Settings",
    "Inicio": "Home",
    "Partidas / Random": "Saves / Random",
    "Cooperativo": "Co-op",
    "Novedades": "Updates",
    "Inicio — Pokémon: Let's Go!": "Home — Pokémon: Let's Go!",
    "Partidas Guardadas y Randomizer": "Save Slots & Randomizer",
    "Cooperativo Online (Host / Cliente)": "Online Co-op (Host / Client)",
    "Gestor de Mods": "Mod Manager",
    "Ajustes de gráficos y juego": "Graphics & game settings",
    "Cambiar tema (Kanto / Pikachu / Eevee)": "Switch theme (Kanto / Pikachu / Eevee)",
    "Ocultar IPs (Modo Streamer)": "Hide IPs (Streamer Mode)",
    "Abrir carpeta del juego": "Open game folder",
    "Arrastra para mover la ventana": "Drag to move window",
    "Minimizar": "Minimize",
    "Maximizar / Restaurar": "Maximize / Restore",
    "Cerrar": "Close",

    // Home
    "JUGAR": "PLAY",
    "SOLO": "SOLO",
    "2ª Ventana (Local)": "2nd Window (Local)",
    "Abre una 2ª ventana como Cliente apuntando a 127.0.0.1 para probar en el mismo PC": "Opens a 2nd Client window pointing to 127.0.0.1 for local PC testing",
    "Modo: Individual (Offline)": "Mode: Single Player (Offline)",
    "Modo: Crear Sala (Host)": "Mode: Host Room (Host)",
    "Modo: Unirse (Cliente)": "Mode: Join Room (Client)",
    "Gráficos: Personalizado": "Graphics: Custom",
    "Perfil: Rendimiento (720p)": "Preset: Performance (720p)",
    "Perfil: Equilibrado (1080p)": "Preset: Balanced (1080p)",
    "Perfil: Ultra (1440p FSR3)": "Preset: Ultra (1440p FSR3)",
    "Gestionar Partidas y Randomizer": "Manage Save Slots & Randomizer",
    "Ir a Cooperativo": "Go to Co-op",
    "Clic para copiar tu IP recomendada": "Click to copy your recommended IP",
    "Gestionar Mods": "Manage Mods",
    "Jugad Kanto juntos": "Play Kanto Together",
    "Overworld compartido en tiempo real, Pokémon salvajes sincronizados y combates dobles contra entrenadores en 2 PCs.": "Real-time shared overworld, synchronized wild Pokémon, and Co-op Double Battles across 2 PCs.",
    "v0.9.6 · Nuevo": "v0.9.6 · New",
    "🎲 6 Slots + Randomlocke Co-op": "🎲 6 Slots + Co-op Randomlocke",
    "Guarda hasta 6 aventuras distintas, randomiza partidas en slots vacíos y comparte el Código de Semilla con tu amigo.": "Keep up to 6 separate saves, randomize empty slots, and share your Seed Code with your friend.",
    "Pokédex Nacional + 48 Megas": "National Dex + 48 Megas",
    "809 especies completas, iconos de megapiedras en combate y correcciones de captura listas para activar.": "All 809 species, Mega Stone battle icons, and capture fixes ready to enable.",

    // Saves & Randomizer
    "Abrir carpeta saves/": "Open saves/ folder",
    "Recargar": "Reload",
    "▶ Jugar con este Slot": "▶ Play with this Slot",
    "Ranura seleccionada": "Selected Slot",
    "Selecciona un slot vacío para activar el Randomizador.": "Select an empty slot to enable the Randomizer.",
    "Copiar Código Co-op": "Copy Co-op Code",
    "Quitar Randomizer": "Remove Randomizer",
    "🎲 Randomizar esta Partida": "🎲 Randomize this Save",
    "🎲 RANDOMLOCKE CONFIGURADO EN ESTE SLOT": "🎲 RANDOMLOCKE CONFIGURED ON THIS SLOT",
    "Copiar Código para Amigo (Co-op)": "Copy Code for Friend (Co-op)",
    "▶ Empezar Partida": "▶ Start Adventure",
    "Semilla (vacío = aleatoria, o escribe cualquier texto/hex)": "Seed (empty = random, or type any text/hex)",
    "Ej: MI_KANTO_2026 o dejar vacío": "e.g. MY_KANTO_2026 or leave empty",
    "Generar semilla aleatoria": "Generate random seed",
    "🎲 Aleatoria": "🎲 Random",
    "🤝 Importar Código de Amigo (Co-op)": "🤝 Import Friend's Code (Co-op)",
    "Pega código KL1-XXXXXXXX-...": "Paste code KL1-XXXXXXXX-...",
    "Aplicar Código": "Apply Code",
    "Perfiles rápidos:": "Quick presets:",
    "⚡ Randomlocke Clásico": "⚡ Classic Randomlocke",
    "🔥 Caos Total": "🔥 Total Chaos",
    "🌿 Suave (Solo Salvajes y Entrenadores)": "🌿 Light (Wild & Trainers Only)",
    "📘 Pokédex y Equilibrio": "📘 Pokédex & Balance",
    "Elige qué generaciones pueden aparecer y el nivel de balanceo.": "Choose which generations can appear and the balancing level.",
    "Generaciones / Pokédex": "Generations / Pokédex",
    "Kanto (151) o Pokédex Nacional (809)": "Kanto (151) or National Dex (809)",
    "Kanto (151 + Alola)": "Kanto (151 + Alola)",
    "Pokédex Nacional (809)": "National Dex (809)",
    "Poder similar (BST ±20%)": "Similar Strength (BST ±20%)",
    "Evita encontrar Mewtwo al nivel 3 en Ruta 1": "Prevents encountering Lv. 3 Mewtwo on Route 1",
    "Permitir Legendarios y Singulares": "Allow Legendaries & Mythicals",
    "Incluye Aves, Mewtwo, Rayquaza, etc. en el pool": "Includes Legendary Birds, Mewtwo, Rayquaza, etc.",
    "Incluir Formas de Alola": "Include Alolan Forms",
    "Vulpix, Raichu, Ninetales, Exeggutor de Alola...": "Alolan Vulpix, Raichu, Ninetales, Exeggutor...",
    "🌿 Inicial, Salvajes y Regalos": "🌿 Starter, Wild & Gifts",
    "Modifica los encuentros en rutas, regalos y compañero inicial.": "Modifies route encounters, gifts, and partner Pokémon.",
    "Pokémon Salvajes aleatorios": "Randomize Wild Pokémon",
    "Rutas, cuevas, agua, cielo y cebos": "Routes, caves, water, sky, and lures",
    "Inicial Random garantizado en Ruta 1": "Guaranteed Random Starter on Route 1",
    "Un Pokémon inicial aleatorio aparece al 45% en Ruta 1": "A random starter Pokémon spawns at 45% on Route 1",
    "Randomizar Pikachu / Eevee compañero": "Randomize Partner Pikachu / Eevee",
    "Randomiza sus tipos, stats y ataques (mantiene modelo seguro)": "Randomizes types, stats & moves (keeps safe model)",
    "Regalos, Estáticos e Intercambios NPC": "Gifts, Statics & NPC Trades",
    "Iniciales de Kanto, Lapras, fósiles, Snorlax, Legendarios": "Kanto starters, Lapras, fossils, Snorlax, Legendaries",
    "Mejorar ratio de captura mínimo": "Boost Minimum Catch Rate",
    "Facilita capturar evoluciones/legendarios al principio": "Makes catching evolutions/legendaries easier early on",
    "⚔️ Entrenadores y Movimientos": "⚔️ Trainers & Movesets",
    "Equipos rivales, dificultad de niveles y ataques por nivel.": "Enemy teams, level scaling, and level-up movesets.",
    "Pokémon de Entrenadores aleatorios": "Randomize Trainer Pokémon",
    "Todos los entrenadores, Líderes de Gimnasio y Alto Mando": "All trainers, Gym Leaders, and Elite Four",
    "Multiplicador de nivel (Dificultad)": "Level Multiplier (Difficulty)",
    "Escala el nivel de los entrenadores enemigos": "Scales enemy trainer levels",
    "Normal (1.0x)": "Normal (1.0x)",
    "Difícil (+15%)": "Hard (+15%)",
    "Extremo (+25%)": "Extreme (+25%)",
    "Ataques por nivel aleatorios (Learnsets)": "Randomize Level-Up Moves (Learnsets)",
    "Cada especie aprende ataques nuevos (siempre con 2 ofensivos al Nv 1)": "Each species learns new moves (always 2 attacking moves at Lv 1)",
    "Preferir ataques del mismo tipo (STAB)": "Prefer Same-Type Moves (STAB)",
    "Mayor probabilidad de aprender ataques de su tipo": "Higher chance of learning STAB moves",
    "🧪 Tipos, Stats, Evoluciones y Tiendas": "🧪 Types, Stats, Evolutions & Shops",
    "Reglas avanzadas para un Randomlocke todavía más impredecible.": "Advanced rules for an even wilder Randomlocke.",
    "Tipos elementales aleatorios": "Randomize Elemental Types",
    "Cambia los tipos de cada especie": "Changes the types of every species",
    "Estadísticas base aleatorias": "Randomize Base Stats",
    "Redistribuye PS/Atq/Def/Vel manteniendo el BST total": "Shuffles HP/Atk/Def/Spd while preserving total BST",
    "Compatibilidad de MTs": "TM Compatibility",
    "Quién puede aprender las 60 MTs del juego": "Controls who can learn the 60 TMs",
    "Original": "Original",
    "Aleatoria (45%)": "Random (45%)",
    "Todas compatibles": "Full Compatibility",
    "Evoluciones aleatorias": "Randomize Evolutions",
    "Cada Pokémon evoluciona a una especie distinta": "Each Pokémon evolves into a different species",
    "Facilitar evoluciones por intercambio": "Change Impossible Trade Evolutions",
    "Machoke, Kadabra, Haunter, Graveler evolucionan al Nv 36": "Machoke, Kadabra, Haunter, Graveler evolve at Lv 36",
    "Tiendas Poké Mart aleatorias": "Randomize Poké Mart Shops",
    "Mezcla objetos, piedras, bayas y MTs (mantiene Poké Ball y Poción)": "Shuffles items, stones, berries & TMs (keeps Poké Ball & Potion)",
    "Se generará un mod aislado exclusivo para este slot sin tocar tu Partida Principal.": "An isolated mod will be generated exclusively for this slot without touching your Main Save.",
    "Cerrar opciones": "Close options",
    "🎲 Randomizar Slot Ahora": "🎲 Randomize Slot Now",

    // Co-op
    "Cooperativo Online (Link Play)": "Online Co-op (Link Play)",
    "Actualizar IPs": "Refresh IPs",
    "Guardar y Jugar": "Save & Play",
    "Individual (Offline)": "Single Player (Offline)",
    "Juega en solitario sin abrir puertos ni esperar conexión remota.": "Play solo without opening ports or waiting for a remote peer.",
    "Crear Sala (Host)": "Host Room (Host)",
    "Tu PC actúa como anfitrión del mundo salvaje. Comparte tu IP con tu amigo.": "Your PC hosts the wild world. Share your IP with your friend.",
    "Unirse a Sala (Cliente)": "Join Room (Client)",
    "Introduce la IP del Host para entrar en su mundo compartido.": "Enter the Host's IP to join their shared world.",
    "🌐 Tus Direcciones IP": "🌐 Your IP Addresses",
    "Ocultar IPs": "Hide IPs",
    "Mostrar IPs": "Show IPs",
    "Detectando interfaces de red...": "Detecting network interfaces...",
    "🔗 Configuración de Conexión": "🔗 Connection Settings",
    "Ajusta la dirección del Host y el puerto de red.": "Configure the Host address and network port.",
    "IP del Host (a la que te conectas)": "Host IP (address to connect to)",
    "Ej: 26.142.80.15 o 192.168.1.45": "e.g. 26.142.80.15 or 192.168.1.45",
    "Puerto (TCP + UDP)": "Port (TCP + UDP)",
    "Guardar en coop.ini": "Save to coop.ini",
    "Probar conexión (Ping TCP)": "Test Connection (TCP Ping)",
    "Abre un 2º cliente local conectado a 127.0.0.1": "Launches a 2nd local client connected to 127.0.0.1",
    "Overworld compartido (20Hz)": "Shared Overworld (20Hz)",
    "Pokémon salvajes 1:1": "1:1 Wild Pokémon Sync",
    "Pokémon seguidor real": "Real Partner Follower",
    "Combates Dobles Co-op": "Co-op Double Battles",
    "Intercambios Online": "Online Trades",
    "Combates PvP": "PvP Battles",

    // Mods
    "+ Agregar Mod (.zip)": "+ Add Mod (.zip)",
    "+ Agregar Carpeta": "+ Add Folder",
    "Abrir carpeta mods/": "Open mods/ folder",
    "Buscar mod por nombre...": "Search mod by name...",

    // Changelog
    "Novedades y Cambios": "Updates & Changelog",

    // Settings
    "Ajustes del Juego": "Game Settings",
    "Abrir larecomp.ini": "Open larecomp.ini",
    "🖥 Gráficos y Rendimiento": "🖥 Graphics & Performance",
    "Resolución, tasa de fotogramas y anti-aliasing.": "Resolution, framerate, and anti-aliasing.",
    "Pantalla completa": "Fullscreen",
    "Inicia el juego en modo fullscreen": "Launch the game in fullscreen mode",
    "Límite de FPS": "FPS Limit",
    "30 FPS original, 60 FPS recomendado": "30 FPS native, 60 FPS recommended",
    "Sin límite": "Unlimited",
    "Altura de render": "Render Height",
    "Resolución vertical base": "Base vertical resolution",
    "Escala de resolución": "Resolution Scale",
    "Multiplicador interno del renderizador": "Internal renderer multiplier",
    "Ajustar a ventana (match)": "Match Window (match)",
    "Dinámica": "Dynamic",
    "1x Nativo": "1x Native",
    "Anti-aliasing / Escalado": "Anti-Aliasing / Upscaling",
    "SMAA ligero o AMD FSR 3.1": "Lightweight SMAA or AMD FSR 3.1",
    "Desactivado": "Off",
    "Calidad FSR 3.1": "FSR 3.1 Quality",
    "Aplica si Anti-aliasing está en FSR 3.1": "Applies when Anti-Aliasing is set to FSR 3.1",
    "Nativo (AA)": "Native (AA)",
    "Calidad": "Quality",
    "Equilibrado": "Balanced",
    "Rendimiento": "Performance",
    "Ultra Rendimiento": "Ultra Performance",
    "Interfaz HD (UI 2x)": "HD Interface (UI 2x)",
    "Duplica nitidez de menús y textos": "Doubles sharpness of menus and text",
    "Mostrar contador de FPS": "Show FPS Counter",
    "Muestra los FPS en la esquina superior": "Displays FPS in the top corner",
    "✨ Iluminación, Sombras y Color": "✨ Lighting, Shadows & Color",
    "Efectos visuales avanzados y calibración de imagen.": "Advanced visual effects and image calibration.",
    "Oclusión ambiental (SSAO)": "Ambient Occlusion (SSAO)",
    "Sombras suaves de contacto": "Soft contact shadows",
    "Bajo": "Low",
    "Medio": "Medium",
    "Alto": "High",
    "Iluminación Global (GI)": "Global Illumination (GI)",
    "Rebote de luz ambiental en tiempo real": "Real-time ambient light bounce",
    "Filtro de sombras": "Shadow Filter",
    "Suavizado de bordes de sombra": "Softens shadow edges",
    "Bilineal": "Bilinear",
    "Suave (PCF)": "Smooth (PCF)",
    "Brillo": "Brightness",
    "Contraste": "Contrast",
    "Saturación": "Saturation",
    "Hilo de render dedicado": "Dedicated Render Thread",
    "Mejora fluidez en CPUs multinúcleo": "Improves smoothness on multi-core CPUs",
    "🔊 Audio": "🔊 Audio",
    "Volumen general y mezcla de sonido.": "Master volume and audio mixing.",
    "Volumen maestro": "Master Volume",
    "Reverberación ambiental": "Ambient Reverb",
    "Efecto de eco en cuevas e interiores": "Echo effect in caves and interiors",
    "Audio en cinemáticas": "Cutscene Audio",
    "Reproduce pista de vídeo de intros": "Plays intro video audio track",
    "🎮 Juego y Controles": "🎮 Game & Controls",
    "Idioma, mando y opciones de jugabilidad.": "Language, controller, and gameplay options.",
    "Idioma del cliente (KantoLink)": "Launcher Language (KantoLink)",
    "Cambia el idioma de la interfaz del launcher al instante": "Switches the launcher interface language immediately",
    "Idioma del juego": "In-Game Language",
    "Automático (Sistema)": "Automatic (System)",
    "Distribución de mando": "Controller Layout",
    "Orden de botones A/B/X/Y": "A/B/X/Y button mapping",
    "Mover personaje con Cruceta (D-Pad)": "Move Character with D-Pad",
    "Combates contra salvajes": "Wild Pokémon Battles",
    "Habilita el modo batalla salvaje si aplica": "Enables wild battle mode before catching",
    "Saltar selector inicial de mando": "Skip Initial Controller Prompt",
    "Entra más rápido al menú del juego": "Boots faster into the game menu",
    "Sensibilidad de ratón": "Mouse Sensitivity",
    "Zona muerta del stick": "Stick Deadzone",
    "Descartar": "Discard",
    "Guardar ajustes": "Save Settings",

    // Modals
    "Confirmar acción": "Confirm Action",
    "¿Seguro que deseas continuar?": "Are you sure you want to continue?",
    "Cancelar": "Cancel",
    "Eliminar": "Delete",
    "Renombrar partida": "Rename Save Slot",
    "Nombre de la ranura": "Slot name",
    "Guardar nombre": "Save Name",
  };

  // HTML blocks with embedded markup (subtitles/hints) mapped by element selector
  const HTML_BLOCKS = {
    "#view-saves .view-subtitle": {
      es: 'Elige tu ranura de guardado. Selecciona un <strong>slot vacío</strong> para activar el Randomizador y crear tu Randomlocke (compatible con Co-op).',
      en: 'Choose your save slot. Select an <strong>empty slot</strong> to enable the Randomizer and create your Randomlocke (Co-op compatible).',
    },
    ".rando-coop-hint": {
      es: '<strong>🤝 ¿Juegas Cooperativo?</strong> Pasa este código a tu amigo para que lo pegue en un <strong>slot vacío</strong> de su KantoLink (<em>Importar Código de Amigo</em>). Ambos tendréis exactamente los mismos salvajes, entrenadores, ataques y tiendas.',
      en: '<strong>🤝 Playing Co-op?</strong> Share this code with your friend so they can paste it into an <strong>empty slot</strong> in KantoLink (<em>Import Friend\'s Code</em>). Both of you will get the exact same wild spawns, trainers, moves, and shops.',
    },
    ".rando-info-note": {
      es: 'ℹ️ <strong>Nota sobre Habilidades:</strong> <em>Pokémon: Let\'s Go, Pikachu!/Eevee!</em> no tiene habilidades en combate en su motor original, por lo que el randomizador se enfoca en especies, tipos, estadísticas base, learnsets, MTs, evoluciones, entrenadores y tiendas.',
      en: 'ℹ️ <strong>Note on Abilities:</strong> <em>Pokémon: Let\'s Go, Pikachu!/Eevee!</em> does not have battle abilities in its engine, so the randomizer focuses on species, types, base stats, learnsets, TMs, evolutions, trainers, and shops.',
    },
    "#view-coop .view-subtitle": {
      es: 'Configura tu rol de Host o Cliente, comparte tu IP con un clic y sincroniza <code>coop.ini</code> automáticamente.',
      en: 'Set up your Host or Client role, share your IP with one click, and sync <code>coop.ini</code> automatically.',
    },
    "#view-coop .coop-grid .glass-panel:first-child .panel-desc": {
      es: 'Si creas sala como <strong>Host</strong>, copia una de estas IPs y pásasela a tu amigo para que la pegue en modo Cliente.',
      en: 'If you host a room as <strong>Host</strong>, copy one of these IPs and send it to your friend to paste in Client mode.',
    },
    ".coop-tip-box": {
      es: '<strong>💡 ¿Cómo conectar con un amigo por Internet?</strong><br/>• <strong>Más fácil (sin abrir puertos):</strong> Usad <b>Radmin VPN</b>, <b>ZeroTier</b> o <b>Tailscale</b> y copiad la IP de VPN arriba.<br/>• <strong>Misma casa (Wi-Fi / Cable):</strong> Usad la <b>IP Red Local (LAN)</b>.<br/>• <strong>Directo por Internet:</strong> Abre el puerto <b>TCP + UDP <span id="tipPortNum">7777</span></b> en tu router y comparte tu <b>IP Pública</b>.',
      en: '<strong>💡 How to connect with a friend over the Internet?</strong><br/>• <strong>Easiest (no port forwarding):</strong> Use <b>Radmin VPN</b>, <b>ZeroTier</b>, or <b>Tailscale</b> and copy the VPN IP above.<br/>• <strong>Same network (Wi-Fi / LAN):</strong> Use the <b>Local Network (LAN) IP</b>.<br/>• <strong>Direct over Internet:</strong> Forward port <b>TCP + UDP <span id="tipPortNum">7777</span></b> on your router and share your <b>Public IP</b>.',
    },
    "#view-mods .view-subtitle": {
      es: 'Activa, ordena o instala nuevos mods RomFS (<code>.zip</code> o carpeta) directamente en <code>mods/</code>.',
      en: 'Enable, reorder, or install new RomFS mods (<code>.zip</code> or folder) directly into <code>mods/</code>.',
    },
    "#view-changelog .view-subtitle": {
      es: 'Historial de funciones implementadas en tu build de <strong>Pokémon: Let\'s Go! Recomp</strong>.',
      en: 'History of features implemented in your <strong>Pokémon: Let\'s Go! Recomp</strong> build.',
    },
    "#view-settings .view-subtitle": {
      es: 'Edita <code>larecomp.ini</code> de forma segura sin perder tus controles personalizados.',
      en: 'Safely edit <code>larecomp.ini</code> without losing your custom keybindings.',
    },
    "#settingsDirtyLabel": {
      es: 'Los cambios se guardan directamente en <code>larecomp.ini</code>',
      en: 'Changes are saved directly to <code>larecomp.ini</code>',
    },
    "#renameModal .modal-body": {
      es: 'Elige un nombre fácil de recordar para esta ranura (ej. <em>Randomlocke con Juan</em>).',
      en: 'Choose a memorable name for this slot (e.g. <em>Co-op Randomlocke</em>).',
    },
  };

  // Dynamic strings used from app.js
  const DYN = {
    es: {
      theme_kanto: "Tema Kanto Esmeralda",
      theme_pikachu: "Tema Pikachu Eléctrico",
      theme_eevee: "Tema Eevee Ámbar",
      copied: "Copiado",
      copy_fail: "No se pudo copiar al portapapeles",
      show_ips: "Mostrar IPs",
      hide_ips: "Ocultar IPs",
      host_port: "Host · Puerto {port}",
      client_to: "Cliente → {ip}:{port}",
      client_tag: "CLIENTE",
      offline_mode: "Modo: Individual (Offline)",
      playtime: "Tiempo de juego: {pt}",
      playing_badge: "JUGANDO",
      playing_btn: "JUGANDO ({n})",
      open_another: "ABRIR OTRA",
      ready: "LISTO",
      no_exe: "SIN EXE",
      play: "JUGAR",
      my_ip: "Mi IP: {ip}",
      mods_count_one: "Mods: 1 activo",
      mods_count_many: "Mods: {n} activos",
      save_prefix: "Partida:",
      empty_tag: "(Vacía)",
      empty: "Vacía",
      normal: "Normal",
      lang_changed: "Idioma cambiado a Español",
      pool_natdex_ready: "Pokédex Nacional (809) detectada y lista para usar",
      pool_natdex_missing: "Instala mods/national_dex para desbloquear las 809 especies",
      settings_saved: "Ajustes guardados en larecomp.ini",
      settings_discarded: "Cambios descartados",
      settings_reloaded: "Ajustes recargados desde larecomp.ini",
      init_error: "Error al inicializar KantoLink",
      slot_active_badge: "ACTIVA",
      slot_main_badge: "PRINCIPAL",
      slot_rando_badge: "RANDOMLOCKE",
      slot_empty_badge: "VACÍA",
      slot_saved_badge: "GUARDADA",
      slot_empty_desc: "Sin partida guardada todavía — lista para Randomizer",
      slot_rename: "Renombrar",
      slot_delete: "Borrar",
      slot_select: "Seleccionar",
      slot_selected_btn: "✓ Seleccionada",
      slot_main_protected: "Tu Partida Principal está protegida. Para crear un Randomlocke sin perder tu progreso, selecciona un slot vacío (Ranura 2–6).",
      slot_has_save_hint: "Este slot ya tiene una partida guardada. Si quieres randomizarlo, bórralo primero o elige un slot vacío.",
      slot_empty_rando_ready: "Slot vacío listo. Pulsa «Randomizar esta Partida» para configurar tu Randomlocke o importar el código de un amigo.",
      slot_rando_ready_hint: "Este slot tiene un Randomlocke listo para jugar. Comparte su código para jugar Co-op con la misma semilla.",
      mods_summary: "{total} mods detectados · {active} activos",
      mods_empty: "No hay mods instalados en mods/. Usa los botones de arriba para añadir un .zip o carpeta.",
      mod_active: "ACTIVO",
      mod_inactive: "INACTIVO",
      coop_saved: "Configuración guardada en coop.ini",
      coop_mode_updated: "Modo {mode} guardado en coop.ini",
      coop_host_desc: "Tu PC actuará como Host en el puerto indicado. Pasa una de tus IPs de la izquierda a tu amigo.",
      coop_client_desc: "Introduce la IP del Host y pulsa Probar conexión o Guardar y Jugar.",
      coop_off_desc: "Modo individual activo. No se abrirán puertos ni se intentará conectar.",
    },
    en: {
      theme_kanto: "Kanto Emerald Theme",
      theme_pikachu: "Electric Pikachu Theme",
      theme_eevee: "Amber Eevee Theme",
      copied: "Copied",
      copy_fail: "Could not copy to clipboard",
      show_ips: "Show IPs",
      hide_ips: "Hide IPs",
      host_port: "Host · Port {port}",
      client_to: "Client → {ip}:{port}",
      client_tag: "CLIENT",
      offline_mode: "Mode: Single Player (Offline)",
      playtime: "Playtime: {pt}",
      playing_badge: "PLAYING",
      playing_btn: "PLAYING ({n})",
      open_another: "LAUNCH ANOTHER",
      ready: "READY",
      no_exe: "NO EXE",
      play: "PLAY",
      my_ip: "My IP: {ip}",
      mods_count_one: "Mods: 1 active",
      mods_count_many: "Mods: {n} active",
      save_prefix: "Save:",
      empty_tag: "(Empty)",
      empty: "Empty",
      normal: "Normal",
      lang_changed: "Language switched to English",
      pool_natdex_ready: "National Dex (809) detected and ready to use",
      pool_natdex_missing: "Install mods/national_dex to unlock all 809 species",
      settings_saved: "Settings saved to larecomp.ini",
      settings_discarded: "Changes discarded",
      settings_reloaded: "Settings reloaded from larecomp.ini",
      init_error: "Failed to initialize KantoLink",
      slot_active_badge: "ACTIVE",
      slot_main_badge: "MAIN",
      slot_rando_badge: "RANDOMLOCKE",
      slot_empty_badge: "EMPTY",
      slot_saved_badge: "SAVED",
      slot_empty_desc: "No save data yet — ready for Randomizer",
      slot_rename: "Rename",
      slot_delete: "Delete",
      slot_select: "Select",
      slot_selected_btn: "✓ Selected",
      slot_main_protected: "Your Main Save is protected. To create a Randomlocke without losing progress, pick an empty slot (Slot 2–6).",
      slot_has_save_hint: "This slot already has a save file. Delete it first or pick an empty slot to randomize.",
      slot_empty_rando_ready: "Empty slot ready. Click «Randomize this Save» to configure your Randomlocke or import a friend's code.",
      slot_rando_ready_hint: "This slot has a Randomlocke ready to play. Share its code to play Co-op with the exact same seed.",
      mods_summary: "{total} mods detected · {active} active",
      mods_empty: "No mods installed in mods/. Use the buttons above to add a .zip or folder.",
      mod_active: "ENABLED",
      mod_inactive: "DISABLED",
      coop_saved: "Configuration saved to coop.ini",
      coop_mode_updated: "{mode} mode saved to coop.ini",
      coop_host_desc: "Your PC will host on the port below. Share one of your IPs on the left with your friend.",
      coop_client_desc: "Enter the Host's IP and click Test Connection or Save & Play.",
      coop_off_desc: "Single-player mode active. No ports will be opened or remote connections attempted.",
    },
  };

  function t(key, vars) {
    const dict = DYN[currentLang] || DYN.es;
    let str = dict[key] ?? DYN.es[key] ?? key;
    if (vars) {
      for (const [k, v] of Object.entries(vars)) {
        str = str.replace(new RegExp(`\\{${k}\\}`, "g"), String(v));
      }
    }
    return str;
  }

  function translateTextNodes(lang) {
    const selector = [
      "button", "option", "label", "h1", "h2", "h3", "p", "span", "div.panel-title",
      "div.mode-title", "div.mode-desc", "div.modal-title", "div.modal-body",
      "div.rando-ready-tag", "div.slot-action-title", "div.slot-action-desc",
      "div.sync-feat",
    ].join(",");

    document.querySelectorAll(selector).forEach((el) => {
      if (el.closest("#langPickerModal")) return;
      // Translate pure-text leaf nodes or direct text nodes
      for (const node of el.childNodes) {
        if (node.nodeType !== Node.TEXT_NODE) continue;
        const raw = node.nodeValue;
        const trimmed = raw.trim();
        if (!trimmed) continue;

        if (!node._esOrig) {
          if (EN_STATIC[trimmed]) {
            node._esOrig = trimmed;
            node._lead = raw.slice(0, raw.indexOf(trimmed));
            node._trail = raw.slice(raw.indexOf(trimmed) + trimmed.length);
          }
        }
        if (node._esOrig) {
          const target = lang === "en" ? (EN_STATIC[node._esOrig] || node._esOrig) : node._esOrig;
          node.nodeValue = (node._lead || "") + target + (node._trail || "");
        }
      }
    });

    // Placeholders & titles
    document.querySelectorAll("[placeholder]").forEach((el) => {
      if (!el.dataset.esPh && EN_STATIC[el.placeholder]) {
        el.dataset.esPh = el.placeholder;
      }
      if (el.dataset.esPh) {
        el.placeholder = lang === "en" ? (EN_STATIC[el.dataset.esPh] || el.dataset.esPh) : el.dataset.esPh;
      }
    });

    document.querySelectorAll("[title]").forEach((el) => {
      if (!el.dataset.esTitle && EN_STATIC[el.title]) {
        el.dataset.esTitle = el.title;
      }
      if (el.dataset.esTitle) {
        el.title = lang === "en" ? (EN_STATIC[el.dataset.esTitle] || el.dataset.esTitle) : el.dataset.esTitle;
      }
    });

    // HTML blocks with inline tags
    for (const [sel, pair] of Object.entries(HTML_BLOCKS)) {
      const el = document.querySelector(sel);
      if (el) {
        el.innerHTML = lang === "en" ? pair.en : pair.es;
      }
    }
  }

  function apply(lang) {
    currentLang = lang === "en" ? "en" : "es";
    document.documentElement.lang = currentLang;
    const sel = document.getElementById("set_ui_lang");
    if (sel) sel.value = currentLang;
    translateTextNodes(currentLang);
  }

  function getLang() {
    return currentLang;
  }

  return { t, apply, getLang };
})();
