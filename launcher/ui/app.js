/* KantoLink Frontend Controller */

const THEMES = ["kanto", "pikachu", "eevee"];
const THEME_NAMES = {
  kanto: "Tema Kanto Esmeralda",
  pikachu: "Tema Pikachu Eléctrico",
  eevee: "Tema Eevee Ámbar",
};

const appState = {
  activeTab: "home",
  theme: "kanto",
  uiLang: "es",
  hideIps: false,
  coop: { mode: "off", ip: "127.0.0.1", port: 7777 },
  recentIps: [],
  network: { interfaces: [], public_ip: null, recommended_ip: "127.0.0.1" },
  mods: [],
  slotsData: { active_slot_id: "slot_1", slots: [], natdex_available: false, default_options: {} },
  randoPanelOpen: false,
  randoBusy: false,
  settings: {},
  running: { count: 0, instances: [], playtime_seconds: 0 },
  changelog: [],
  gameReady: true,
  pendingModalAction: null,
  pendingRenameSlotId: null,
};

// ---------------- Utility Helpers ----------------

function api() {
  return window.pywebview && window.pywebview.api ? window.pywebview.api : null;
}

function showToast(message, isError = false) {
  const container = document.getElementById("toastContainer");
  const el = document.createElement("div");
  el.className = "toast" + (isError ? " error" : "");
  el.textContent = message;
  container.appendChild(el);
  setTimeout(() => {
    el.style.opacity = "0";
    el.style.transform = "translateY(8px)";
    el.style.transition = "all 0.2s ease";
    setTimeout(() => el.remove(), 220);
  }, 3000);
}

async function copyText(text, label = "Copiado") {
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(text);
    } else {
      const ta = document.createElement("textarea");
      ta.value = text;
      ta.style.position = "fixed";
      ta.style.left = "-9999px";
      document.body.appendChild(ta);
      ta.select();
      document.execCommand("copy");
      ta.remove();
    }
    showToast(`${label}: ${text}`);
  } catch (e) {
    showToast("No se pudo copiar al portapapeles", true);
  }
}

function formatPlaytime(seconds) {
  const s = Math.max(0, Number(seconds) || 0);
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  if (h > 0) return `${h} h ${m} min`;
  return `${m} min`;
}

function escapeHtml(str) {
  return String(str ?? "")
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;");
}

// ---------------- Navigation & Theme ----------------

function switchTab(tabName) {
  appState.activeTab = tabName;

  document.querySelectorAll(".top-tab").forEach((b) => {
    b.classList.toggle("active", b.dataset.tab === tabName);
  });
  document.querySelectorAll(".side-nav-btn").forEach((b) => {
    b.classList.toggle("active", b.dataset.tab === tabName);
  });
  document.querySelectorAll(".view").forEach((v) => {
    v.classList.toggle("active", v.id === `view-${tabName}`);
  });

  const mainArea = document.getElementById("mainArea");
  mainArea.classList.toggle("subview-active", tabName !== "home");

  if (tabName === "coop" && !appState.network.public_ip) {
    refreshNetwork(true);
  }
}

function applyTheme(theme) {
  if (!THEMES.includes(theme)) theme = "kanto";
  appState.theme = theme;
  document.body.setAttribute("data-theme", theme);
}

function t(key, vars) {
  return window.KantoI18n ? window.KantoI18n.t(key, vars) : key;
}

function applyUiLanguage(lang) {
  const clean = lang === "en" ? "en" : "es";
  appState.uiLang = clean;
  if (window.KantoI18n) window.KantoI18n.apply(clean);
  const eyeBtn = document.getElementById("btnCoopEyeToggle");
  if (eyeBtn) eyeBtn.textContent = appState.hideIps ? t("show_ips") : t("hide_ips");
  renderHomeStatus();
  renderSavesView();
  renderCoopView();
  renderMods();
}

function openLangPickerModal() {
  const modal = document.getElementById("langPickerModal");
  if (modal) modal.classList.add("open");
}

function closeLangPickerModal() {
  const modal = document.getElementById("langPickerModal");
  if (modal) modal.classList.remove("open");
}

function applyPrivacy(hide) {
  appState.hideIps = !!hide;
  document.getElementById("btnTogglePrivacy").classList.toggle("active-toggle", appState.hideIps);
  const eyeBtn = document.getElementById("btnCoopEyeToggle");
  if (eyeBtn) eyeBtn.textContent = appState.hideIps ? t("show_ips") : t("hide_ips");
  renderNetworkIPs();
  renderHomeStatus();
}

// ---------------- Home Rendering ----------------

function renderHomeStatus() {
  const { mode, ip, port } = appState.coop;
  const dot = document.getElementById("pillCoopDot");
  const text = document.getElementById("pillCoopText");
  const playTag = document.getElementById("btnPlayModeTag");
  const quickMode = document.getElementById("homeQuickMode");

  dot.className = "pill-dot " + mode;
  quickMode.value = mode;

  if (mode === "host") {
    text.textContent = t("host_port", { port });
    playTag.textContent = "HOST";
  } else if (mode === "client") {
    const shownIp = appState.hideIps ? "•••.•••.•••" : ip;
    text.textContent = t("client_to", { ip: shownIp, port });
    playTag.textContent = t("client_tag");
  } else {
    text.textContent = t("offline_mode");
    playTag.textContent = "SOLO";
  }

  // Playtime & Running status
  const pt = formatPlaytime(appState.running.playtime_seconds);
  document.getElementById("pillPlaytimeText").textContent = t("playtime", { pt });

  const sideBadge = document.getElementById("sideGameBadge");
  const playLabel = document.getElementById("btnPlayLabel");
  if (appState.running.count > 0) {
    sideBadge.textContent = appState.running.count > 1 ? `x${appState.running.count} ON` : t("playing_badge");
    sideBadge.classList.add("playing");
    playLabel.textContent = appState.running.count > 1 ? t("playing_btn", { n: appState.running.count }) : t("open_another");
  } else {
    sideBadge.textContent = appState.gameReady ? t("ready") : t("no_exe");
    sideBadge.classList.remove("playing");
    playLabel.textContent = t("play");
  }

  // IP pill
  const recIp = appState.network.recommended_ip || "127.0.0.1";
  document.getElementById("pillMyIpText").textContent = appState.hideIps
    ? t("my_ip", { ip: "•••.•••.•••" })
    : t("my_ip", { ip: recIp });

  // Mods count
  const activeMods = appState.mods.filter((m) => m.enabled).length;
  document.getElementById("pillModsText").textContent = activeMods === 1
    ? t("mods_count_one")
    : t("mods_count_many", { n: activeMods });
  document.getElementById("sideModsCount").textContent = String(activeMods);

  // Active Save Slot selector & status pill on Home
  const slots = (appState.slotsData && appState.slotsData.slots) || [];
  const activeId = (appState.slotsData && appState.slotsData.active_slot_id) || "slot_1";
  const activeSlot = slots.find((s) => s.id === activeId) || slots[0];
  const quickSlotSel = document.getElementById("homeQuickSlot");
  if (quickSlotSel && slots.length > 0) {
    quickSlotSel.innerHTML = slots
      .map((s) => {
        const icon = s.is_randomized ? "🎲 " : "";
        const tag = s.has_save ? "" : ` ${t("empty_tag")}`;
        return `<option value="${escapeHtml(s.id)}">${t("save_prefix")} ${icon}${escapeHtml(s.name)}${tag}</option>`;
      })
      .join("");
    quickSlotSel.value = activeSlot ? activeSlot.id : "slot_1";
  }

  const slotDot = document.getElementById("pillSlotDot");
  const slotText = document.getElementById("pillSlotText");
  if (slotDot && slotText && activeSlot) {
    if (activeSlot.is_randomized && activeSlot.rando) {
      slotDot.className = "pill-dot host";
      slotText.textContent = `🎲 ${activeSlot.name} · ${activeSlot.rando.seed_code}`;
    } else if (activeSlot.has_save) {
      slotDot.className = "pill-dot";
      slotText.textContent = `${activeSlot.name} · ${t("normal")}`;
    } else {
      slotDot.className = "pill-dot off";
      slotText.textContent = `${activeSlot.name} · ${t("empty")}`;
    }
  }
}

// ---------------- Save Slots & Randomizer ----------------

const RANDO_BOOL_KEYS = [
  "allow_legendaries", "allow_alolan", "similar_bst",
  "wild", "wild_catch_boost", "route1_starter", "partner_random", "gifts_statics",
  "trainers", "learnsets", "prefer_stab",
  "random_types", "random_stats", "evolutions", "fix_trade_evos", "shops",
];

const RANDO_PRESETS = {
  classic: {
    allow_legendaries: false, allow_alolan: true, similar_bst: true,
    wild: true, wild_catch_boost: true, route1_starter: true, partner_random: false, gifts_statics: true,
    trainers: true, trainer_level_mult: "1.0", learnsets: true, prefer_stab: true,
    random_types: false, random_stats: false, tm_compat: "random", evolutions: false, fix_trade_evos: true, shops: true,
  },
  chaos: {
    allow_legendaries: true, allow_alolan: true, similar_bst: false,
    wild: true, wild_catch_boost: true, route1_starter: true, partner_random: true, gifts_statics: true,
    trainers: true, trainer_level_mult: "1.15", learnsets: true, prefer_stab: false,
    random_types: true, random_stats: true, tm_compat: "random", evolutions: true, fix_trade_evos: true, shops: true,
  },
  light: {
    allow_legendaries: false, allow_alolan: true, similar_bst: true,
    wild: true, wild_catch_boost: true, route1_starter: true, partner_random: false, gifts_statics: true,
    trainers: true, trainer_level_mult: "1.0", learnsets: false, prefer_stab: true,
    random_types: false, random_stats: false, tm_compat: "keep", evolutions: false, fix_trade_evos: true, shops: false,
  },
};

function getActiveSlot() {
  const slots = (appState.slotsData && appState.slotsData.slots) || [];
  const activeId = (appState.slotsData && appState.slotsData.active_slot_id) || "slot_1";
  return slots.find((s) => s.id === activeId) || slots[0] || null;
}

function populateRandoForm(opts) {
  const def = (appState.slotsData && appState.slotsData.default_options) || {};
  const merged = Object.assign({}, def, opts || {});
  const natdexAvail = Boolean(appState.slotsData && appState.slotsData.natdex_available);

  const poolSel = document.getElementById("rnd_pool");
  if (poolSel) {
    const ndOpt = poolSel.querySelector('option[value="natdex"]');
    if (ndOpt) ndOpt.disabled = !natdexAvail;
    poolSel.value = (merged.pool === "natdex" && natdexAvail) ? "natdex" : "kanto";
  }
  const poolHint = document.getElementById("randoPoolHint");
  if (poolHint) {
    poolHint.textContent = natdexAvail
      ? t("pool_natdex_ready")
      : t("pool_natdex_missing");
  }

  const lvlSel = document.getElementById("rnd_trainer_level_mult");
  if (lvlSel) lvlSel.value = String(merged.trainer_level_mult || "1.0");

  const tmSel = document.getElementById("rnd_tm_compat");
  if (tmSel) tmSel.value = String(merged.tm_compat || "keep");

  RANDO_BOOL_KEYS.forEach((k) => {
    const el = document.getElementById(`rnd_${k}`);
    if (el) el.checked = Boolean(merged[k]);
  });
}

function readRandoForm() {
  const out = {
    pool: document.getElementById("rnd_pool")?.value || "kanto",
    trainer_level_mult: document.getElementById("rnd_trainer_level_mult")?.value || "1.0",
    tm_compat: document.getElementById("rnd_tm_compat")?.value || "keep",
  };
  RANDO_BOOL_KEYS.forEach((k) => {
    const el = document.getElementById(`rnd_${k}`);
    out[k] = el ? Boolean(el.checked) : false;
  });
  return out;
}

function renderSavesView() {
  const grid = document.getElementById("slotsGrid");
  if (!grid) return;

  const slots = (appState.slotsData && appState.slotsData.slots) || [];
  const activeSlot = getActiveSlot();

  grid.innerHTML = slots
    .map((s, idx) => {
      const isAct = activeSlot && activeSlot.id === s.id;
      const statusPill = s.has_save
        ? `<span class="slot-pill saved">Con progreso</span>`
        : `<span class="slot-pill empty">Vacía</span>`;
      const randoPill = s.is_randomized && s.rando
        ? `<span class="slot-pill rando" title="Semilla: ${escapeHtml(s.rando.seed_code)}">🎲 Randomlocke</span>`
        : "";
      const mainPill = s.is_main ? `<span class="slot-pill main-lock">🔒 Principal</span>` : "";

      let metaLine = "Sin datos guardados · Lista para empezar o randomizar";
      if (s.has_save) {
        metaLine = `Guardado: ${s.last_modified || "Sí"} · ${s.save_size_kb} KB`;
      } else if (s.is_randomized && s.rando) {
        const poolLbl = s.rando.options?.pool === "natdex" ? "NatDex 809" : "Kanto 151";
        metaLine = `Semilla lista (${poolLbl}): ${s.rando.seed_code}`;
      }

      return `
        <div class="slot-card${isAct ? " active" : ""}${!s.has_save ? " empty-slot" : ""}" data-select-slot="${escapeHtml(s.id)}">
          <div>
            <div class="slot-head">
              <div class="slot-name-wrap">
                <span class="slot-num">S${idx + 1}</span>
                <span class="slot-title">${escapeHtml(s.name)}</span>
              </div>
              <button class="slot-rename-btn" data-rename-slot="${escapeHtml(s.id)}" title="Renombrar partida">✏️</button>
            </div>
            <div class="slot-badges" style="margin-top:8px;">
              ${statusPill}
              ${randoPill}
              ${mainPill}
            </div>
          </div>

          <div>
            <div class="slot-meta-line">${escapeHtml(metaLine)}</div>
            <div class="slot-footer">
              <span class="slot-active-label">${isAct ? "● SLOT ACTIVO" : "Clic para elegir"}</span>
              ${!s.is_main && (s.has_save || s.is_randomized) ? `
                <button class="btn btn-sm btn-danger" data-reset-slot="${escapeHtml(s.id)}" title="Borrar datos y dejar vacía">Vaciar</button>
              ` : ""}
            </div>
          </div>
        </div>
      `;
    })
    .join("");

  // Bind slot card clicks
  grid.querySelectorAll("[data-select-slot]").forEach((card) => {
    card.addEventListener("click", async (e) => {
      if (e.target.closest("[data-rename-slot]") || e.target.closest("[data-reset-slot]")) return;
      const sid = card.dataset.selectSlot;
      const res = await api()?.select_slot(sid);
      if (res && res.ok) {
        appState.slotsData = res.slots_data;
        const nowActive = getActiveSlot();
        if (!nowActive || !nowActive.can_randomize) {
          appState.randoPanelOpen = false;
        }
        renderSavesView();
        renderHomeStatus();
      }
    });
  });

  grid.querySelectorAll("[data-rename-slot]").forEach((btn) => {
    btn.addEventListener("click", (e) => {
      e.stopPropagation();
      openRenameModal(btn.dataset.renameSlot);
    });
  });

  grid.querySelectorAll("[data-reset-slot]").forEach((btn) => {
    btn.addEventListener("click", (e) => {
      e.stopPropagation();
      const s = slots.find((x) => x.id === btn.dataset.resetSlot);
      if (s) openResetSlotModal(s);
    });
  });

  // Update contextual action bar & panels
  if (!activeSlot) return;

  const titleEl = document.getElementById("slotActionTitle");
  const descEl = document.getElementById("slotActionDesc");
  const btnOpenRando = document.getElementById("btnOpenRandomizer");
  const btnCopySeed = document.getElementById("btnCopySlotSeed");
  const btnClearRando = document.getElementById("btnClearSlotRando");
  const readyBanner = document.getElementById("randoReadyBanner");
  const configPanel = document.getElementById("randoConfigPanel");

  if (activeSlot.can_randomize) {
    btnOpenRando.disabled = false;
    btnOpenRando.textContent = appState.randoPanelOpen
      ? "Ocultar Randomizador"
      : (activeSlot.is_randomized ? "🎲 Cambiar opciones Randomizer" : "🎲 Randomizar esta Partida");
    titleEl.textContent = `Slot activo: ${activeSlot.name} (Vacía — Randomizador disponible)`;
    descEl.textContent = activeSlot.is_randomized
      ? "Este slot vacío ya tiene un Randomlocke generado. Puedes pulsar Empezar Partida o reconfigurar las opciones."
      : "Esta ranura está vacía y segura. Pulsa 'Randomizar esta Partida' para elegir tus reglas o importar el código de un amigo.";
  } else {
    btnOpenRando.disabled = true;
    btnOpenRando.textContent = "🔒 Randomizador bloqueado";
    appState.randoPanelOpen = false;
    titleEl.textContent = `Slot activo: ${activeSlot.name} (Con progreso guardado)`;
    descEl.textContent = "Para proteger tus partidas guardadas, el Randomizador solo se activa en slots vacíos. Selecciona una ranura vacía (S2–S6) o vacía una ranura libre.";
  }

  // Show/hide quick seed buttons & Ready Banner
  if (activeSlot.is_randomized && activeSlot.rando) {
    const r = activeSlot.rando;
    const sum = r.summary || {};
    const poolLbl = r.options?.pool === "natdex" ? "Pokédex Nacional (809)" : "Kanto (151 + Alola)";
    btnCopySeed.style.display = "inline-flex";
    btnClearRando.style.display = activeSlot.can_randomize ? "inline-flex" : "none";
    readyBanner.style.display = "block";
    document.getElementById("randoBannerCode").textContent = r.seed_code || "";
    document.getElementById("randoBannerSummary").textContent =
      `Pool: ${poolLbl} · ${sum.wild_slots || 0} encuentros salvajes · ${sum.trainers_patched || 0} entrenadores (${sum.trainer_pokes || 0} Pokémon) · ${sum.learnsets_written || 0} learnsets · ${sum.shops_patched || 0} tiendas · Generado: ${r.generated_at || ""}`;
  } else {
    btnCopySeed.style.display = "none";
    btnClearRando.style.display = "none";
    readyBanner.style.display = "none";
  }

  // Show/hide configurator panel
  configPanel.style.display = (activeSlot.can_randomize && appState.randoPanelOpen) ? "flex" : "none";
}

function openResetSlotModal(slot) {
  appState.pendingModalAction = { type: "resetSlot", id: slot.id, name: slot.name };
  document.getElementById("modalTitle").textContent = `Vaciar "${slot.name}"`;
  document.getElementById("modalBody").textContent =
    `Se borrará el guardado y el randomizer de la ranura "${slot.name}" para dejarla totalmente vacía y lista para una nueva partida. Tu Partida Principal no se verá afectada. ¿Continuar?`;
  document.getElementById("modalConfirm").textContent = "Vaciar ranura";
  document.getElementById("confirmModal").classList.add("open");
}

function openRenameModal(slotId) {
  const slots = (appState.slotsData && appState.slotsData.slots) || [];
  const slot = slots.find((s) => s.id === slotId);
  if (!slot) return;
  appState.pendingRenameSlotId = slotId;
  const inp = document.getElementById("inputRenameSlot");
  inp.value = slot.name || "";
  document.getElementById("renameModal").classList.add("open");
  setTimeout(() => inp.focus(), 40);
}

function closeRenameModal() {
  appState.pendingRenameSlotId = null;
  document.getElementById("renameModal").classList.remove("open");
}

// ---------------- Co-op Rendering & Actions ----------------

function renderCoopView() {
  const { mode, ip, port } = appState.coop;
  document.querySelectorAll(".mode-card").forEach((c) => {
    c.classList.toggle("active", c.dataset.coopMode === mode);
  });

  document.getElementById("inputCoopIp").value = ip || "127.0.0.1";
  document.getElementById("inputCoopPort").value = port || 7777;
  document.getElementById("tipPortNum").textContent = String(port || 7777);

  const ipWrap = document.getElementById("coopIpFieldWrap");
  const desc = document.getElementById("coopRightDesc");
  if (mode === "host") {
    ipWrap.style.opacity = "0.55";
    desc.textContent = "Como Host, el juego abrirá el puerto indicado y esperará a que tu amigo se conecte a una de tus IPs.";
  } else if (mode === "client") {
    ipWrap.style.opacity = "1";
    desc.textContent = "Pega aquí la IP que te haya pasado el Host (Radmin VPN, LAN o Pública) y prueba la conexión antes de entrar.";
  } else {
    ipWrap.style.opacity = "0.55";
    desc.textContent = "El modo cooperativo está desactivado. Selecciona Host o Cliente arriba para jugar con un amigo.";
  }

  // Recent IPs chips
  const chipsEl = document.getElementById("recentIpsChips");
  const chips = [{ label: "Localhost (127.0.0.1)", ip: "127.0.0.1" }];
  (appState.recentIps || []).forEach((rip) => {
    if (rip && rip !== "127.0.0.1") chips.push({ label: rip, ip: rip });
  });
  chipsEl.innerHTML = chips
    .map((c) => `<button type="button" class="chip" data-fill-ip="${escapeHtml(c.ip)}">${escapeHtml(c.label)}</button>`)
    .join("");

  chipsEl.querySelectorAll(".chip").forEach((btn) => {
    btn.addEventListener("click", () => {
      document.getElementById("inputCoopIp").value = btn.dataset.fillIp;
      if (appState.coop.mode !== "client") {
        appState.coop.mode = "client";
        renderCoopView();
      }
    });
  });

  renderNetworkIPs();
  renderHomeStatus();
}

function renderNetworkIPs() {
  const container = document.getElementById("ipListContainer");
  const ifaces = appState.network.interfaces || [];
  const pubIp = appState.network.public_ip;
  const port = document.getElementById("inputCoopPort")?.value || appState.coop.port || 7777;
  const maskedCls = appState.hideIps ? " masked" : "";

  const rows = [];

  ifaces.forEach((iface) => {
    const isHi = iface.is_vpn || iface.is_primary;
    rows.push(`
      <div class="ip-row${isHi ? " highlight" : ""}">
        <div class="ip-meta">
          <span class="ip-tag">${escapeHtml(iface.category)}${iface.is_vpn ? " · Recomendada" : ""}</span>
          <span class="ip-value${maskedCls}">${escapeHtml(iface.ip)}</span>
          <span class="ip-adapter">${escapeHtml(iface.adapter)}</span>
        </div>
        <div style="display:flex; gap:6px; flex-shrink:0;">
          <button class="btn btn-sm" data-copy="${escapeHtml(iface.ip)}" data-label="IP copiada">Copiar IP</button>
          <button class="btn btn-sm" data-copy="${escapeHtml(iface.ip)}:${escapeHtml(port)}" data-label="IP:Puerto copiado">IP:${escapeHtml(port)}</button>
        </div>
      </div>
    `);
  });

  // Public IP row
  rows.push(`
    <div class="ip-row">
      <div class="ip-meta">
        <span class="ip-tag">Internet (IP Pública)</span>
        <span class="ip-value${maskedCls}">${pubIp ? escapeHtml(pubIp) : "No detectada (sin red o cargando...)"}</span>
        <span class="ip-adapter">Requiere puerto TCP/UDP ${escapeHtml(port)} abierto en router</span>
      </div>
      <div style="display:flex; gap:6px; flex-shrink:0;">
        ${pubIp ? `<button class="btn btn-sm" data-copy="${escapeHtml(pubIp)}" data-label="IP Pública copiada">Copiar IP</button>` : ""}
      </div>
    </div>
  `);

  container.innerHTML = rows.join("");
  container.querySelectorAll("[data-copy]").forEach((btn) => {
    btn.addEventListener("click", () => copyText(btn.dataset.copy, btn.dataset.label));
  });
}

async function refreshNetwork(refreshPublic = true) {
  if (!api()) return;
  try {
    const net = await api().get_network_info(refreshPublic);
    appState.network = net;
    renderNetworkIPs();
    renderHomeStatus();
  } catch (e) {
    showToast("No se pudieron actualizar las IPs", true);
  }
}

async function persistCoopConfig(silent = false) {
  if (!api()) return null;
  const mode = appState.coop.mode;
  const ip = document.getElementById("inputCoopIp").value.trim() || "127.0.0.1";
  const port = parseInt(document.getElementById("inputCoopPort").value, 10) || 7777;
  const res = await api().save_coop_config(mode, ip, port);
  if (res && res.ok) {
    appState.coop = res.coop;
    appState.recentIps = res.recent_ips || appState.recentIps;
    renderCoopView();
    if (!silent) showToast(`Configuración guardada (${res.coop.mode.toUpperCase()} · puerto ${res.coop.port})`);
  }
  return res;
}

// ---------------- Mods Rendering & Actions ----------------

function renderMods() {
  const container = document.getElementById("modsListContainer");
  const query = (document.getElementById("inputModSearch").value || "").trim().toLowerCase();
  const filtered = appState.mods.filter((m) =>
    !query || m.id.toLowerCase().includes(query) || m.title.toLowerCase().includes(query) || m.description.toLowerCase().includes(query)
  );

  const enabledList = appState.mods.filter((m) => m.enabled);
  document.getElementById("modsSummaryPill").textContent =
    `${appState.mods.length} ${appState.mods.length === 1 ? "mod instalado" : "mods instalados"} · ${enabledList.length} ${enabledList.length === 1 ? "activo" : "activos"}`;

  if (filtered.length === 0) {
    container.innerHTML = `
      <div class="empty-state">
        <div style="font-size:16px; font-weight:700; color:#fff; margin-bottom:6px;">No hay mods para mostrar</div>
        <div style="font-size:13px;">Pulsa <strong>+ Agregar Mod (.zip)</strong> o <strong>+ Agregar Carpeta</strong> para añadir tu primer mod RomFS.</div>
      </div>
    `;
    renderHomeStatus();
    return;
  }

  container.innerHTML = filtered
    .map((m) => {
      const initials = m.title.slice(0, 2).toUpperCase();
      const prioIdx = enabledList.findIndex((x) => x.id === m.id);
      const prioBadge = m.enabled ? `<span class="mod-pill prio">#${prioIdx + 1}</span>` : "";
      const romfsBadge = m.has_romfs
        ? `<span class="mod-pill ok">RomFS listo</span>`
        : `<span class="mod-pill warn">Sin romfs/</span>`;

      return `
        <div class="mod-card${m.enabled ? " enabled" : ""}">
          <div class="mod-left">
            <div class="mod-badge-icon">${escapeHtml(initials)}</div>
            <div class="mod-info">
              <div class="mod-title-row">
                <span class="mod-name">${escapeHtml(m.title)}</span>
                ${prioBadge}
                ${romfsBadge}
              </div>
              <div class="mod-desc">${escapeHtml(m.description)}</div>
              <div class="mod-stats">Carpeta: <code>mods/${escapeHtml(m.id)}</code> · ${m.file_count.toLocaleString()} archivos · ${m.size_mb} MB</div>
            </div>
          </div>
          <div class="mod-actions">
            ${m.enabled && enabledList.length > 1 ? `
              <button class="btn btn-sm" data-move-mod="${escapeHtml(m.id)}" data-dir="-1" title="Subir prioridad">↑</button>
              <button class="btn btn-sm" data-move-mod="${escapeHtml(m.id)}" data-dir="1" title="Bajar prioridad">↓</button>
            ` : ""}
            <label class="switch" title="${m.enabled ? "Desactivar mod" : "Activar mod"}">
              <input type="checkbox" data-toggle-mod="${escapeHtml(m.id)}" ${m.enabled ? "checked" : ""}/>
              <span class="slider"></span>
            </label>
            <button class="btn btn-sm btn-danger" data-del-mod="${escapeHtml(m.id)}" title="Eliminar mod">Eliminar</button>
          </div>
        </div>
      `;
    })
    .join("");

  container.querySelectorAll("[data-toggle-mod]").forEach((inp) => {
    inp.addEventListener("change", async () => {
      const res = await api().toggle_mod(inp.dataset.toggleMod, inp.checked);
      if (res && res.ok) {
        appState.mods = res.mods;
        renderMods();
        showToast(inp.checked ? `Mod "${inp.dataset.toggleMod}" activado` : `Mod "${inp.dataset.toggleMod}" desactivado`);
      }
    });
  });

  container.querySelectorAll("[data-move-mod]").forEach((btn) => {
    btn.addEventListener("click", async () => {
      const res = await api().move_mod(btn.dataset.moveMod, parseInt(btn.dataset.dir, 10));
      if (res && res.ok) {
        appState.mods = res.mods;
        renderMods();
      }
    });
  });

  container.querySelectorAll("[data-del-mod]").forEach((btn) => {
    btn.addEventListener("click", () => openDeleteModal(btn.dataset.delMod));
  });

  renderHomeStatus();
}

function openDeleteModal(modId) {
  appState.pendingModalAction = { type: "deleteMod", id: modId };
  document.getElementById("modalTitle").textContent = `Eliminar mod "${modId}"`;
  document.getElementById("modalBody").textContent =
    `Se eliminará permanentemente la carpeta mods/${modId} y se desactivará de larecomp.ini. ¿Deseas continuar?`;
  document.getElementById("modalConfirm").textContent = "Eliminar";
  document.getElementById("confirmModal").classList.add("open");
}

function closeModal() {
  appState.pendingModalAction = null;
  document.getElementById("confirmModal").classList.remove("open");
}

// ---------------- Changelog ----------------

function renderChangelog() {
  const container = document.getElementById("changelogContainer");
  container.innerHTML = (appState.changelog || [])
    .map((item) => `
      <article class="changelog-card">
        <div class="changelog-head">
          <span class="changelog-ver">${escapeHtml(item.version)}</span>
          <span class="card-tag">${escapeHtml(item.tag)}</span>
          <span class="card-date">${escapeHtml(item.date)}</span>
        </div>
        <h2 style="font-size:18px; font-weight:800; margin-bottom:6px;">${escapeHtml(item.title)}</h2>
        <p style="font-size:13.5px; color:var(--text-dim);">${escapeHtml(item.summary)}</p>
        <ul class="changelog-bullets">
          ${(item.bullets || []).map((b) => `<li>${escapeHtml(b)}</li>`).join("")}
        </ul>
      </article>
    `)
    .join("");
}

// ---------------- Settings Rendering & Saving ----------------

const SETTING_BOOLS = [
  "fullscreen", "ui2x", "show_fps", "render_thread",
  "reverb", "movie_audio", "dpad_move", "wild_battle", "classic_catch", "skip_controller",
];
const SETTING_SELECTS = [
  "fps", "render_height", "resolution", "aa", "fsr3_preset",
  "ssao_level", "gi_level", "shadow_filter", "game_lang", "pad_layout",
];
const SETTING_RANGES = [
  "brightness", "contrast", "saturation", "volume", "mouse_sens", "stick_deadzone",
];

function updateRangeLabel(id, val) {
  const lbl = document.getElementById(`val_${id}`);
  if (!lbl) return;
  const n = Number(val);
  if (id === "volume") lbl.textContent = `${Math.round(n * 100)}%`;
  else lbl.textContent = n.toFixed(2);
}

function syncClassicCatchVisibility() {
  const wb = document.getElementById("set_wild_battle");
  const row = document.getElementById("row_classic_catch");
  if (!wb || !row) return;
  row.style.display = wb.checked ? "" : "none";
}

function populateSettingsForm(s) {
  SETTING_BOOLS.forEach((k) => {
    const el = document.getElementById(`set_${k}`);
    if (el) el.checked = Boolean(Number(s[k]));
  });
  syncClassicCatchVisibility();
  SETTING_SELECTS.forEach((k) => {
    const el = document.getElementById(`set_${k}`);
    if (el && s[k] !== undefined) el.value = String(s[k]);
  });
  SETTING_RANGES.forEach((k) => {
    const el = document.getElementById(`set_${k}`);
    if (el && s[k] !== undefined) {
      el.value = String(s[k]);
      updateRangeLabel(k, s[k]);
    }
  });
  document.getElementById("settingsDirtyLabel").textContent = "Ajustes sincronizados con larecomp.ini";
}

function readSettingsForm() {
  const payload = {};
  SETTING_BOOLS.forEach((k) => {
    const el = document.getElementById(`set_${k}`);
    if (el) payload[k] = el.checked ? 1 : 0;
  });
  SETTING_SELECTS.forEach((k) => {
    const el = document.getElementById(`set_${k}`);
    if (el) {
      payload[k] = ["fps", "render_height", "ssao_level", "gi_level"].includes(k)
        ? parseInt(el.value, 10)
        : el.value;
    }
  });
  SETTING_RANGES.forEach((k) => {
    const el = document.getElementById(`set_${k}`);
    if (el) payload[k] = parseFloat(el.value);
  });
  return payload;
}

// ---------------- Game Launch ----------------

async function handleLaunchGame() {
  if (!api()) return;
  const res = await api().launch_game(null, null, null, null, false);
  if (res && res.ok) {
    appState.running = res.running;
    renderHomeStatus();
    const roleLabel = res.role === "host" ? "Host" : res.role === "client" ? `Cliente → ${res.ip}` : "Individual";
    const slotTag = res.slot_name ? ` · ${res.slot_name}` : "";
    showToast(`Iniciando Pokémon: Let's Go (${roleLabel}${slotTag})...`);
  } else if (res && res.needs_setup) {
    showToast(res.error || "Configura tu copia del juego antes de jugar", true);
    openSetupWizardModal();
  } else {
    showToast((res && res.error) || "No se pudo iniciar el juego", true);
  }
}

async function handleLaunchLocalClient() {
  if (!api()) return;
  const res = await api().launch_local_client();
  if (res && res.ok) {
    appState.running = res.running;
    renderHomeStatus();
    showToast(`2ª Ventana Cliente iniciada → 127.0.0.1:${res.port}`);
  } else {
    showToast((res && res.error) || "No se pudo abrir la 2ª ventana", true);
  }
}

// ---------------- Event Listeners ----------------

function bindEvents() {
  // Window controls
  document.getElementById("btnWinMin").addEventListener("click", () => api()?.window_minimize());
  document.getElementById("btnWinMax").addEventListener("click", () => api()?.window_toggle_maximize());
  document.getElementById("btnWinClose").addEventListener("click", () => api()?.window_close());
  document.getElementById("topbarDragSpacer").addEventListener("dblclick", () => api()?.window_toggle_maximize());
  document.getElementById("set_wild_battle")?.addEventListener("change", syncClassicCatchVisibility);

  // Navigation
  document.getElementById("sideGameBtn").addEventListener("click", () => switchTab("home"));
  document.querySelectorAll(".top-tab, .side-nav-btn").forEach((btn) => {
    btn.addEventListener("click", () => switchTab(btn.dataset.tab));
  });
  document.querySelectorAll("[data-goto]").forEach((card) => {
    card.addEventListener("click", () => switchTab(card.dataset.goto));
  });

  // Sidebar utilities
  document.getElementById("btnCycleTheme").addEventListener("click", () => {
    const next = THEMES[(THEMES.indexOf(appState.theme) + 1) % THEMES.length];
    applyTheme(next);
    api()?.set_ui_pref("theme", next);
    showToast(THEME_NAMES[next]);
  });

  const togglePriv = () => {
    applyPrivacy(!appState.hideIps);
    api()?.set_ui_pref("hide_ips", appState.hideIps);
    showToast(appState.hideIps ? "Modo Streamer: IPs ocultas" : "IPs visibles");
  };
  document.getElementById("btnTogglePrivacy").addEventListener("click", togglePriv);
  document.getElementById("btnCoopEyeToggle").addEventListener("click", togglePriv);

  document.getElementById("btnOpenRoot").addEventListener("click", () => api()?.open_folder("root"));

  // Home CTA & quick controls
  document.getElementById("btnPlayMain").addEventListener("click", handleLaunchGame);
  document.getElementById("btnQuickLocalClient").addEventListener("click", handleLaunchLocalClient);

  document.getElementById("homeQuickSlot").addEventListener("change", async (e) => {
    const res = await api()?.select_slot(e.target.value);
    if (res && res.ok) {
      appState.slotsData = res.slots_data;
      appState.randoPanelOpen = false;
      renderSavesView();
      renderHomeStatus();
      const s = getActiveSlot();
      if (s) showToast(`Partida activa: ${s.name}`);
    }
  });

  document.getElementById("pillSlotStatus").addEventListener("click", () => switchTab("saves"));

  document.getElementById("homeQuickMode").addEventListener("change", async (e) => {
    appState.coop.mode = e.target.value;
    renderCoopView();
    await persistCoopConfig(false);
  });

  document.getElementById("homeQuickPreset").addEventListener("change", async (e) => {
    const val = e.target.value;
    if (val === "custom") return;
    const res = await api()?.apply_graphics_preset(val);
    if (res && res.ok) {
      appState.settings = res.settings;
      populateSettingsForm(res.settings);
      showToast(`Perfil gráfico "${val}" aplicado en larecomp.ini`);
    }
  });

  document.getElementById("pillCoopStatus").addEventListener("click", () => switchTab("coop"));
  document.getElementById("pillModsCount").addEventListener("click", () => switchTab("mods"));
  document.getElementById("pillMyIp").addEventListener("click", () => {
    const ip = appState.network.recommended_ip || "127.0.0.1";
    copyText(ip, "IP copiada");
  });

  // Co-op controls
  document.querySelectorAll(".mode-card").forEach((card) => {
    card.addEventListener("click", async () => {
      appState.coop.mode = card.dataset.coopMode;
      renderCoopView();
      await persistCoopConfig(true);
    });
  });

  document.getElementById("inputCoopPort").addEventListener("input", () => {
    const p = document.getElementById("inputCoopPort").value || "7777";
    document.getElementById("tipPortNum").textContent = p;
    renderNetworkIPs();
  });

  document.getElementById("btnRefreshIps").addEventListener("click", async () => {
    showToast("Actualizando interfaces e IP pública...");
    await refreshNetwork(true);
    showToast("IPs actualizadas");
  });

  document.getElementById("btnSaveCoop").addEventListener("click", () => persistCoopConfig(false));

  document.getElementById("btnCoopSaveAndPlay").addEventListener("click", async () => {
    await persistCoopConfig(true);
    await handleLaunchGame();
  });

  document.getElementById("btnCoopLocalClient").addEventListener("click", handleLaunchLocalClient);

  document.getElementById("btnTestConn").addEventListener("click", async () => {
    const ip = document.getElementById("inputCoopIp").value.trim() || "127.0.0.1";
    const port = parseInt(document.getElementById("inputCoopPort").value, 10) || 7777;
    const box = document.getElementById("coopTestResult");
    box.className = "test-result show";
    box.style.borderColor = "rgba(255,255,255,0.2)";
    box.textContent = `Probando conexión TCP hacia ${ip}:${port}...`;

    const res = await api()?.test_tcp_connection(ip, port);
    if (res && res.reachable) {
      box.className = "test-result show ok";
      box.textContent = `✓ ${res.message}`;
    } else {
      box.className = "test-result show err";
      box.textContent = `✕ ${(res && res.message) || "No se pudo conectar"}`;
    }
  });

  // Mods controls
  document.getElementById("inputModSearch").addEventListener("input", renderMods);
  document.getElementById("btnOpenModsFolder").addEventListener("click", () => api()?.open_folder("mods"));
  document.getElementById("btnReloadMods").addEventListener("click", async () => {
    appState.mods = await api().list_mods();
    renderMods();
    showToast("Lista de mods actualizada");
  });

  document.getElementById("btnAddModZip").addEventListener("click", async () => {
    const res = await api().add_mod_zip();
    if (!res || res.cancelled) return;
    if (res.ok) {
      appState.mods = res.mods;
      renderMods();
      showToast(`Mod "${res.mod_id}" instalado${res.has_romfs ? " y activado" : ""}`);
    } else {
      showToast(res.error || "Error al instalar mod", true);
    }
  });

  document.getElementById("btnAddModFolder").addEventListener("click", async () => {
    const res = await api().add_mod_folder();
    if (!res || res.cancelled) return;
    if (res.ok) {
      appState.mods = res.mods;
      renderMods();
      showToast(`Mod "${res.mod_id}" añadido${res.has_romfs ? " y activado" : ""}`);
    } else {
      showToast(res.error || "Error al añadir carpeta", true);
    }
  });

  // Saves & Randomizer controls
  document.getElementById("btnOpenSavesFolder").addEventListener("click", () => api()?.open_folder("saves"));
  document.getElementById("btnReloadSlots").addEventListener("click", async () => {
    const d = await api()?.list_slots();
    if (d) {
      appState.slotsData = d;
      renderSavesView();
      renderHomeStatus();
      showToast("Ranuras de guardado actualizadas");
    }
  });
  document.getElementById("btnPlaySelectedSlot").addEventListener("click", handleLaunchGame);
  document.getElementById("btnBannerPlay").addEventListener("click", handleLaunchGame);

  const copyActiveSeed = () => {
    const s = getActiveSlot();
    if (s && s.rando && s.rando.seed_code) {
      copyText(s.rando.seed_code, "Código Co-op copiado");
    }
  };
  document.getElementById("btnCopySlotSeed").addEventListener("click", copyActiveSeed);
  document.getElementById("btnBannerCopyCode").addEventListener("click", copyActiveSeed);

  document.getElementById("btnOpenRandomizer").addEventListener("click", () => {
    const s = getActiveSlot();
    if (!s || !s.can_randomize) return;
    appState.randoPanelOpen = !appState.randoPanelOpen;
    if (appState.randoPanelOpen) {
      populateRandoForm(s.rando ? s.rando.options : appState.slotsData.default_options);
      document.getElementById("inputRandoSeed").value = s.rando ? Number(s.rando.seed).toString(16).toUpperCase().padStart(8, "0") : "";
      document.getElementById("inputCoopSeedImport").value = "";
    }
    renderSavesView();
    if (appState.randoPanelOpen) {
      document.getElementById("randoConfigPanel")?.scrollIntoView({ behavior: "smooth", block: "start" });
    }
  });

  document.getElementById("btnCancelRandoPanel").addEventListener("click", () => {
    appState.randoPanelOpen = false;
    renderSavesView();
  });

  document.getElementById("btnClearSlotRando").addEventListener("click", async () => {
    const s = getActiveSlot();
    if (!s) return;
    const res = await api()?.clear_slot_randomizer(s.id);
    if (res && res.ok) {
      appState.slotsData = res.slots_data;
      renderSavesView();
      renderHomeStatus();
      showToast(`Randomizer quitado de "${s.name}" (vuelve a modo Normal)`);
    } else {
      showToast((res && res.error) || "No se pudo quitar el randomizer", true);
    }
  });

  document.getElementById("btnRandomSeedHex").addEventListener("click", () => {
    const hex = Math.floor(Math.random() * 0xFFFFFFFF).toString(16).toUpperCase().padStart(8, "0");
    document.getElementById("inputRandoSeed").value = hex;
  });

  document.getElementById("btnApplySeedCode").addEventListener("click", async () => {
    const code = (document.getElementById("inputCoopSeedImport").value || "").trim();
    if (!code) {
      showToast("Pega primero un código KL1-... de tu amigo", true);
      return;
    }
    const res = await api()?.import_seed_code(code);
    if (res && res.ok) {
      document.getElementById("inputRandoSeed").value = res.seed_hex;
      populateRandoForm(res.options);
      showToast("¡Código Co-op aplicado! Pulsa 'Randomizar Slot Ahora' para generar el mismo mundo.");
    } else {
      showToast((res && res.error) || "Código de semilla no válido", true);
    }
  });

  document.querySelectorAll("[data-rando-preset]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const preset = RANDO_PRESETS[btn.dataset.randoPreset];
      if (!preset) return;
      const curPool = document.getElementById("rnd_pool")?.value || "kanto";
      populateRandoForm(Object.assign({ pool: curPool }, preset));
      showToast(`Perfil "${btn.textContent.trim()}" aplicado`);
    });
  });

  document.getElementById("btnGenerateRandomizer").addEventListener("click", async () => {
    if (appState.randoBusy) return;
    const s = getActiveSlot();
    if (!s || !s.can_randomize) {
      showToast("Selecciona primero un slot vacío para randomizar", true);
      return;
    }
    appState.randoBusy = true;
    const btn = document.getElementById("btnGenerateRandomizer");
    const footer = document.getElementById("randoFooterStatus");
    btn.disabled = true;
    btn.textContent = "⏳ Generando RomFS...";
    footer.textContent = "Generando encuentros, entrenadores, ataques y tiendas... espera un momento.";

    try {
      const seedStr = (document.getElementById("inputRandoSeed").value || "").trim();
      const opts = readRandoForm();
      const res = await api().generate_slot_randomizer(s.id, seedStr, opts);
      if (res && res.ok) {
        appState.slotsData = res.slots_data;
        appState.randoPanelOpen = false;
        renderSavesView();
        renderHomeStatus();
        showToast(`¡Randomlocke listo! Código Co-op: ${res.meta.seed_code}`);
      } else {
        showToast((res && res.error) || "Error al generar la partida randomizada", true);
      }
    } catch (e) {
      showToast("Error inesperado generando el randomizer", true);
    } finally {
      appState.randoBusy = false;
      btn.disabled = false;
      btn.textContent = "🎲 Randomizar Slot Ahora";
      footer.textContent = "Se generará un mod aislado exclusivo para este slot sin tocar tu Partida Principal.";
    }
  });

  // Rename Modal controls
  document.getElementById("renameCancel").addEventListener("click", closeRenameModal);
  document.getElementById("renameModal").addEventListener("click", (e) => {
    if (e.target.id === "renameModal") closeRenameModal();
  });
  document.getElementById("renameSave").addEventListener("click", async () => {
    const sid = appState.pendingRenameSlotId;
    const newName = (document.getElementById("inputRenameSlot").value || "").trim();
    closeRenameModal();
    if (!sid) return;
    const res = await api()?.rename_slot(sid, newName);
    if (res && res.ok) {
      appState.slotsData = res.slots_data;
      renderSavesView();
      renderHomeStatus();
      showToast("Nombre de partida actualizado");
    }
  });
  document.getElementById("inputRenameSlot").addEventListener("keydown", (e) => {
    if (e.key === "Enter") document.getElementById("renameSave").click();
  });

  // Modal controls
  document.getElementById("modalCancel").addEventListener("click", closeModal);
  document.getElementById("confirmModal").addEventListener("click", (e) => {
    if (e.target.id === "confirmModal") closeModal();
  });
  document.getElementById("modalConfirm").addEventListener("click", async () => {
    const act = appState.pendingModalAction;
    closeModal();
    if (!act) return;
    if (act.type === "deleteMod") {
      const res = await api().delete_mod(act.id);
      if (res && res.ok) {
        appState.mods = res.mods;
        renderMods();
        showToast(`Mod "${act.id}" eliminado`);
      } else {
        showToast((res && res.error) || "No se pudo eliminar el mod", true);
      }
    } else if (act.type === "resetSlot") {
      const res = await api().reset_slot(act.id);
      if (res && res.ok) {
        appState.slotsData = res.slots_data;
        appState.randoPanelOpen = false;
        renderSavesView();
        renderHomeStatus();
        showToast(`Ranura "${act.name}" vaciada y lista`);
      } else {
        showToast((res && res.error) || "No se pudo vaciar la ranura", true);
      }
    }
  });

  // Settings controls
  SETTING_RANGES.forEach((k) => {
    const el = document.getElementById(`set_${k}`);
    if (el) {
      el.addEventListener("input", () => {
        updateRangeLabel(k, el.value);
        document.getElementById("settingsDirtyLabel").textContent = "Tienes cambios sin guardar";
      });
    }
  });
  [...SETTING_BOOLS, ...SETTING_SELECTS].forEach((k) => {
    const el = document.getElementById(`set_${k}`);
    if (el) {
      el.addEventListener("change", () => {
        document.getElementById("settingsDirtyLabel").textContent = "Tienes cambios sin guardar";
      });
    }
  });

  document.getElementById("btnSaveSettings").addEventListener("click", async () => {
    const payload = readSettingsForm();
    const res = await api().save_settings(payload);
    if (res && res.ok) {
      appState.settings = res.settings;
      populateSettingsForm(res.settings);
      document.getElementById("homeQuickPreset").value = "custom";
      showToast(t("settings_saved"));
    }
  });

  document.getElementById("btnResetSettingsForm").addEventListener("click", () => {
    populateSettingsForm(appState.settings);
    showToast(t("settings_discarded"));
  });

  document.getElementById("btnReloadSettings").addEventListener("click", async () => {
    const s = await api().get_settings();
    appState.settings = s;
    populateSettingsForm(s);
    showToast(t("settings_reloaded"));
  });

  document.getElementById("btnOpenSettingsIni").addEventListener("click", () => api()?.open_folder("settings"));

  // Client UI Language selector in Settings (instant switch + save)
  const uiLangSel = document.getElementById("set_ui_lang");
  if (uiLangSel) {
    uiLangSel.addEventListener("change", async (e) => {
      const lang = e.target.value === "en" ? "en" : "es";
      applyUiLanguage(lang);
      await api()?.set_ui_pref("ui_lang", lang);
      showToast(t("lang_changed"));
    });
  }

  // First-Run Language Picker Modal buttons
  document.querySelectorAll("[data-pick-lang]").forEach((btn) => {
    btn.addEventListener("click", async () => {
      const lang = btn.dataset.pickLang === "en" ? "en" : "es";
      applyUiLanguage(lang);
      await api()?.set_ui_pref("ui_lang", lang);
      closeLangPickerModal();
      showToast(t("lang_changed"));
    });
  });

  document.addEventListener("keydown", (e) => {
    if (e.key === "Escape") {
      closeModal();
      closeRenameModal();
    }
  });
}

// ---------------- Bootstrap ----------------

let _initialized = false;

async function initApp() {
  if (_initialized) return;
  _initialized = true;
  bindEvents();

  if (!api()) {
    // Fallback preview if opened outside pywebview
    return;
  }

  try {
    const data = await api().get_initial_data();
    appState.gameReady = !!data.game_ready;
    appState.coop = data.coop || appState.coop;
    appState.recentIps = (data.state && data.state.recent_ips) || [];
    appState.network = data.network || appState.network;
    appState.mods = data.mods || [];
    appState.slotsData = data.slots_data || appState.slotsData;
    appState.settings = data.settings || {};
    appState.running = data.running || appState.running;
    appState.changelog = data.changelog || [];

    applyTheme((data.state && data.state.theme) || "kanto");
    applyPrivacy(Boolean(data.state && data.state.hide_ips));

    renderSavesView();
    renderCoopView();
    renderMods();
    renderChangelog();
    populateSettingsForm(appState.settings);

    const savedLang = data.state && data.state.ui_lang;
    if (savedLang === "es" || savedLang === "en") {
      applyUiLanguage(savedLang);
    } else {
      applyUiLanguage("es");
      openLangPickerModal();
    }

    // Poll game status & playtime every 4s
    setInterval(async () => {
      try {
        const st = await api().get_game_status();
        if (st) {
          appState.running = st;
          renderHomeStatus();
        }
      } catch (_) {}
    }, 4000);

    // Fetch public IP in background shortly after start so it's ready when user opens Co-op
    setTimeout(() => {
      if (!appState.network.public_ip) refreshNetwork(true);
    }, 1500);

    // Check game setup status for the Home pill
    refreshSetupWizard(false);
  } catch (e) {
    showToast("Error al inicializar KantoLink", true);
  }
}

// =========================================================================
// Game Setup & National Dex Wizard
// =========================================================================
let _setupPollTimer = null;

function _isEn() {
  return (window.KantoI18n && window.KantoI18n.getLang && window.KantoI18n.getLang() === "en");
}

function updateSetupWizardLanguage() {
  const en = _isEn();
  const setTxt = (id, es, enStr) => { const el = document.getElementById(id); if (el) el.textContent = en ? enStr : es; };
  const setHtml = (id, es, enStr) => { const el = document.getElementById(id); if (el) el.innerHTML = en ? enStr : es; };
  setTxt("setupWizardTitle", "Configuración de Juegos", "Game Setup & Importer");
  setTxt("setupStep1Title", "1. Pokémon: Let's Go, Pikachu! / Eevee! (Obligatorio)", "1. Pokémon: Let's Go, Pikachu! / Eevee! (Required)");
  setHtml(
    "setupStep1Desc",
    "Elige tu carpeta extraída (con <code>exefs/</code> y <code>romfs/</code>): KantoLink copiará los archivos y compilará <code>lasgame.dll</code> automáticamente en 1 solo paso.",
    "Select your extracted folder (with <code>exefs/</code> and <code>romfs/</code>): KantoLink will copy the files and compile <code>lasgame.dll</code> automatically in 1 step."
  );
  setTxt("btnImportLetsGo", "📁 Elegir carpeta e Instalar (1 clic)", "📁 Select folder & Install (1-click)");
  setTxt("btnLaunchRecompSetup", "⚙️ Solo recompilar lasgame.dll", "⚙️ Recompile lasgame.dll only");
  setTxt("setupStep2Title", "2. Mod National Dex — 809 Pokémon + 48 Megas (Opcional)", "2. National Dex Mod — 809 Pokémon + 48 Megas (Optional)");
  setHtml(
    "setupStep2Desc",
    "Indica las rutas de tus copias legítimas para generar <code>mods/national_dex</code> automáticamente (sin duplicar GB):",
    "Point to your legally dumped copies to build <code>mods/national_dex</code> automatically (no duplicate GB copied):"
  );
  setTxt("lblShieldPath", "Pokémon Escudo (Switch — romfs extraído con DLC 1.3.x):", "Pokémon Shield (Switch — extracted romfs with DLC 1.3.x):");
  setTxt("lblUsumPath", "Pokémon UltraSol (3DS — archivo .3ds descifrado):", "Pokémon Ultra Sun (3DS — decrypted .3ds ROM file):");
  setTxt("btnPickShield", "Examinar...", "Browse...");
  setTxt("btnPickUsum", "Examinar...", "Browse...");
  setTxt("btnBuildNatDex", "✨ Generar e instalar Mod National Dex", "✨ Build & Install National Dex Mod");
  setTxt("btnRefreshSetup", "🔄 Actualizar estado", "🔄 Refresh status");
}

async function refreshSetupWizard(fillInputs = true) {
  if (!api() || !api().get_setup_status) return;
  try {
    const st = await api().get_setup_status();
    if (!st) return;
    const en = _isEn();

    // Home status pill
    const dot = document.getElementById("pillSetupDot");
    const txt = document.getElementById("pillSetupText");
    if (dot && txt) {
      if (st.has_runtime && st.has_game_dll) {
        dot.className = "pill-dot on";
        txt.textContent = en ? "Game Ready" : "Juego listo";
      } else {
        dot.className = "pill-dot warn";
        txt.textContent = en ? "Setup Needed" : "Configurar Juego";
      }
    }

    // Step 1 badge
    const b1 = document.getElementById("setupBadgeLetsGo");
    if (b1) {
      if (st.has_game_dll && st.has_extracted) {
        b1.className = "setup-badge ok";
        b1.textContent = en ? "Ready (lasgame.dll)" : "Listo (lasgame.dll)";
      } else if (st.has_extracted) {
        b1.className = "setup-badge warn";
        b1.textContent = en ? "Needs compile (lasrecomp.exe)" : "Falta compilar (lasrecomp.exe)";
      } else {
        b1.className = "setup-badge warn";
        b1.textContent = en ? "Not installed" : "Sin instalar";
      }
    }

    // Step 2 badge
    const b2 = document.getElementById("setupBadgeNatDex");
    if (b2) {
      if (st.natdex_job && st.natdex_job.running) {
        b2.className = "setup-badge warn";
        b2.textContent = en ? "Building..." : "Generando...";
      } else if (st.has_natdex) {
        b2.className = "setup-badge ok";
        b2.textContent = en ? "Installed" : "Instalado";
      } else {
        b2.className = "setup-badge";
        b2.textContent = en ? "Optional" : "Opcional";
      }
    }

    if (fillInputs) {
      const shIn = document.getElementById("inputShieldPath");
      const usIn = document.getElementById("inputUsumPath");
      if (shIn && !shIn.value && st.shield_path) shIn.value = st.shield_path;
      if (usIn && !usIn.value && st.usum_path) usIn.value = st.usum_path;
    }

    // Step 1 import progress + spinner
    const impWrap = document.getElementById("setupImportProgress");
    const impTxt = document.getElementById("setupImportText");
    const impFill = document.getElementById("setupImportFill");
    const impBtn = document.getElementById("btnImportLetsGo");
    const recompBtn = document.getElementById("btnLaunchRecompSetup");
    const imp = st.import_job;
    if (imp) {
      if (impBtn) impBtn.disabled = !!imp.running;
      if (recompBtn) recompBtn.disabled = !!imp.running;
      if (impWrap) impWrap.style.display = imp.running ? "block" : "none";
      if (imp.running && impTxt && impFill) {
        if (imp.stage === "scanning") {
          impTxt.textContent = en ? "Scanning game files..." : "Analizando archivos del juego...";
          impFill.style.width = "4%";
        } else if (imp.stage === "copying") {
          impTxt.textContent = en
            ? `Step 1/2 — Copying files to extracted/... (${imp.copied_mb} / ${imp.total_mb} MB)`
            : `Paso 1/2 — Copiando archivos a extracted/... (${imp.copied_mb} / ${imp.total_mb} MB)`;
          impFill.style.width = `${Math.max(4, imp.pct || 0)}%`;
        } else if (imp.stage === "compiling") {
          const det = imp.detail ? ` · ${imp.detail}` : "";
          impTxt.textContent = en
            ? `Step 2/2 — Compiling game code (lasgame.dll)... ${imp.pct}%${det}`
            : `Paso 2/2 — Compilando código del juego (lasgame.dll)... ${imp.pct}%${det}`;
          impFill.style.width = `${Math.max(20, imp.pct || 0)}%`;
        }
      }
      if (imp.done && imp.ok && impWrap && impWrap.dataset.notified !== "1") {
        impWrap.dataset.notified = "1";
        showToast(en ? "Game installed & compiled! You can click Play now." : "¡Juego instalado y compilado! Ya puedes pulsar Jugar.");
      } else if (imp.done && imp.error && impWrap && impWrap.dataset.notified !== "err") {
        impWrap.dataset.notified = "err";
        showToast(imp.error, true);
      } else if (imp.running && impWrap) {
        impWrap.dataset.notified = "";
      }
    }

    // NatDex job log + spinner
    const logBox = document.getElementById("setupNatDexLog");
    const buildBtn = document.getElementById("btnBuildNatDex");
    const ndSpinRow = document.getElementById("setupNatDexSpinnerRow");
    const ndSpinTxt = document.getElementById("setupNatDexSpinnerText");
    const anyRunning = Boolean((st.natdex_job && st.natdex_job.running) || (imp && imp.running));
    if (st.natdex_job) {
      if (buildBtn) buildBtn.disabled = !!st.natdex_job.running;
      if (ndSpinRow) ndSpinRow.style.display = st.natdex_job.running ? "flex" : "none";
      if (ndSpinTxt) ndSpinTxt.textContent = en ? "Building National Dex mod (this may take a few minutes)..." : "Generando Mod National Dex (puede tardar unos minutos)...";
      if (logBox && st.natdex_job.log && st.natdex_job.log.length > 0) {
        logBox.style.display = "block";
        logBox.textContent = st.natdex_job.log.join("\n");
        logBox.scrollTop = logBox.scrollHeight;
      }
      if (anyRunning && !_setupPollTimer) {
        _setupPollTimer = setInterval(() => refreshSetupWizard(false), 500);
      } else if (!anyRunning && _setupPollTimer) {
        clearInterval(_setupPollTimer);
        _setupPollTimer = null;
        if (st.natdex_job.done && st.natdex_job.ok) {
          showToast(en ? "National Dex mod built & enabled!" : "¡Mod National Dex generado y activado!");
          appState.mods = await api().list_mods();
          renderMods();
        } else if (st.natdex_job.done && st.natdex_job.error) {
          showToast(st.natdex_job.error, true);
        }
      }
    }
  } catch (_) {}
}

function openSetupWizardModal() {
  updateSetupWizardLanguage();
  refreshSetupWizard(true);
  document.getElementById("setupWizardModal")?.classList.add("open");
}

function closeSetupWizardModal() {
  document.getElementById("setupWizardModal")?.classList.remove("open");
}

function bindSetupWizardEvents() {
  document.getElementById("pillGameSetup")?.addEventListener("click", openSetupWizardModal);
  document.getElementById("btnCloseSetupModal")?.addEventListener("click", closeSetupWizardModal);
  document.getElementById("btnRefreshSetup")?.addEventListener("click", () => refreshSetupWizard(true));

  document.getElementById("btnImportLetsGo")?.addEventListener("click", async () => {
    const picked = await api()?.pick_setup_folder("Select extracted Let's Go folder (exefs + romfs)");
    if (!picked || !picked.ok || !picked.path) return;
    const impWrap = document.getElementById("setupImportProgress");
    if (impWrap) impWrap.dataset.notified = "";
    const res = await api().import_letsgo_folder(picked.path);
    if (res && res.ok) {
      refreshSetupWizard(false);
    } else {
      showToast((res && res.error) || "Import error", true);
    }
  });

  document.getElementById("btnLaunchRecompSetup")?.addEventListener("click", async () => {
    const impWrap = document.getElementById("setupImportProgress");
    if (impWrap) impWrap.dataset.notified = "";
    const res = await api()?.launch_recompiler_setup();
    if (res && res.ok) {
      refreshSetupWizard(false);
    } else {
      showToast((res && res.error) || "Could not start compiler", true);
    }
  });

  document.getElementById("btnPickShield")?.addEventListener("click", async () => {
    const picked = await api()?.pick_setup_folder("Select extracted Pokémon Shield romfs folder");
    if (picked && picked.ok && picked.path) {
      document.getElementById("inputShieldPath").value = picked.path;
    }
  });

  document.getElementById("btnPickUsum")?.addEventListener("click", async () => {
    const picked = await api()?.pick_setup_file("Select decrypted Pokémon Ultra Sun (.3ds)");
    if (picked && picked.ok && picked.path) {
      document.getElementById("inputUsumPath").value = picked.path;
    }
  });

  document.getElementById("btnBuildNatDex")?.addEventListener("click", async () => {
    const sh = (document.getElementById("inputShieldPath")?.value || "").trim();
    const us = (document.getElementById("inputUsumPath")?.value || "").trim();
    const res = await api()?.start_natdex_build(sh, us);
    if (res && res.ok) {
      showToast(_isEn() ? "Building National Dex mod in background..." : "Generando mod National Dex en segundo plano...");
      refreshSetupWizard(false);
    } else {
      showToast((res && res.error) || "Could not start National Dex builder", true);
    }
  });
}

document.addEventListener("DOMContentLoaded", bindSetupWizardEvents);

window.addEventListener("pywebviewready", initApp);
// Fallback in case pywebviewready fired before listener registration
if (window.pywebview && window.pywebview.api) {
  initApp();
}
