const API_BASE = ""; // same-origin, nginx will proxy /api/* to backend

const state = {
  documents: [],
  documentId: null,
  tables: [],
  tableId: null,
  fields: [],
  records: [],
  pageLimit: 50,
  pageOffset: 0,
  pageTotal: 0,
  colWidths: {}, // field_id -> px
  frozenFieldId: null,
  linkCache: new Map(), // target_table_id -> { fields, primaryFieldId, idToTitle, records }
  viewMode: "grid", // grid | gallery
  editingRecordId: null, // used by edit dialog
  editOriginalValues: null,
  editingFieldId: null,
  returnToFieldsDialog: false,
  me: null,
  apiToken: null,
};

function qs(id) {
  return document.getElementById(id);
}

function isBlank(s) {
  return s === null || s === undefined || String(s).trim().length === 0;
}

function escapeHtml(s) {
  return String(s)
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;")
    .replaceAll('"', "&quot;")
    .replaceAll("'", "&#039;");
}

// ---------------- UI Helpers: Menus / Dialog Prompts ----------------
let activeMenuEl = null;
let activeMenuCleanup = null;

function closeActiveMenu() {
  if (typeof activeMenuCleanup === "function") {
    try {
      activeMenuCleanup();
    } catch {
      // ignore
    }
  }
  activeMenuCleanup = null;
  if (!activeMenuEl) return;
  try {
    activeMenuEl.remove();
  } catch {
    // ignore
  }
  activeMenuEl = null;
}

function openMenu(anchorEl, items, { minWidth = 220 } = {}) {
  closeActiveMenu();
  if (!anchorEl) return;

  const menu = document.createElement("div");
  menu.className = "menu";
  menu.style.minWidth = `${minWidth}px`;

  for (const it of items || []) {
    if (!it) continue;
    if (it.type === "separator") {
      const sep = document.createElement("div");
      sep.className = "menu-sep";
      menu.appendChild(sep);
      continue;
    }

    const btn = document.createElement("button");
    btn.type = "button";
    btn.className = `menu-item${it.danger ? " menu-item-danger" : ""}`;
    btn.textContent = String(it.label || "");
    btn.disabled = !!it.disabled;
    btn.addEventListener("click", () => {
      closeActiveMenu();
      if (typeof it.onClick === "function") it.onClick();
    });
    menu.appendChild(btn);
  }

  document.body.appendChild(menu);
  activeMenuEl = menu;

  const r = anchorEl.getBoundingClientRect();
  const pad = 8;
  const maxLeft = window.innerWidth - menu.offsetWidth - pad;
  const maxTop = window.innerHeight - menu.offsetHeight - pad;
  let left = Math.max(pad, Math.min(maxLeft, r.left));
  let top = Math.max(pad, Math.min(maxTop, r.bottom + 6));
  // If no space below, open above.
  if (top + menu.offsetHeight + pad > window.innerHeight && r.top - menu.offsetHeight - 6 > pad) {
    top = Math.max(pad, r.top - menu.offsetHeight - 6);
  }
  menu.style.left = `${Math.round(left)}px`;
  menu.style.top = `${Math.round(top)}px`;

  // Close on outside click / escape.
  const onDown = (ev) => {
    if (!activeMenuEl) return;
    const target = ev.target;
    if (target instanceof Node) {
      if (activeMenuEl.contains(target)) return;
      if (anchorEl.contains(target)) return;
    }
    closeActiveMenu();
  };
  const onKey = (ev) => {
    if (ev.key === "Escape") closeActiveMenu();
  };
  const onScroll = () => closeActiveMenu();

  document.addEventListener("mousedown", onDown, { capture: true });
  document.addEventListener("keydown", onKey, { capture: true });
  window.addEventListener("scroll", onScroll, { capture: true, passive: true });
  window.addEventListener("resize", onScroll, { passive: true });
  activeMenuCleanup = () => {
    document.removeEventListener("mousedown", onDown, { capture: true });
    document.removeEventListener("keydown", onKey, { capture: true });
    window.removeEventListener("scroll", onScroll, { capture: true });
    window.removeEventListener("resize", onScroll);
  };

  return menu;
}

let promptResolve = null;
let confirmResolve = null;

function openPromptDialog({
  title = "输入",
  subtitle = "",
  label = "内容",
  value = "",
  placeholder = "",
  okText = "确定",
  required = true,
} = {}) {
  return new Promise((resolve) => {
    promptResolve = resolve;
    qs("promptTitle").textContent = title;
    qs("promptSubtitle").textContent = subtitle || "";
    qs("promptLabel").textContent = label;
    const input = qs("promptInput");
    input.value = value || "";
    input.placeholder = placeholder || "";
    input.required = !!required;
    qs("promptOkBtn").textContent = okText;
    openDialog("promptDialog");
    setTimeout(() => input.focus(), 0);
  });
}

function closePromptDialog(valueOrNull) {
  closeDialog("promptDialog");
  const r = promptResolve;
  promptResolve = null;
  if (typeof r === "function") r(valueOrNull);
}

function openConfirmDialog({
  title = "确认操作",
  message = "",
  okText = "确定",
  cancelText = "取消",
  danger = true,
} = {}) {
  return new Promise((resolve) => {
    confirmResolve = resolve;
    qs("confirmTitle").textContent = title;
    qs("confirmMessage").textContent = message || "";
    qs("confirmOkBtn").textContent = okText;
    qs("confirmOkBtn").classList.toggle("btn-danger", !!danger);
    qs("confirmOkBtn").classList.toggle("btn-primary", !danger);
    qs("confirmCancelBtn").textContent = cancelText;
    openDialog("confirmDialog");
  });
}

function closeConfirmDialog(value) {
  closeDialog("confirmDialog");
  const r = confirmResolve;
  confirmResolve = null;
  if (typeof r === "function") r(!!value);
}

async function apiJson(method, path, body) {
  const headers = {};
  if (body) headers["Content-Type"] = "application/json";
  if (state.apiToken) headers["Authorization"] = `Bearer ${state.apiToken}`;

  const res = await fetch(`${API_BASE}${path}`, {
    method,
    headers: Object.keys(headers).length ? headers : undefined,
    body: body ? JSON.stringify(body) : undefined,
  });
  const ct = res.headers.get("content-type") || "";
  const payload = ct.includes("application/json") ? await res.json() : await res.text();
  if (!res.ok) {
    const msg = payload?.error?.message || `${res.status} ${res.statusText}`;
    throw new Error(msg);
  }
  return payload;
}

async function uploadImage(file) {
  const fd = new FormData();
  fd.append("file", file, file.name || "image");
  const headers = state.apiToken ? { Authorization: `Bearer ${state.apiToken}` } : undefined;
  const res = await fetch(`${API_BASE}/api/v1/images`, { method: "POST", body: fd, headers });
  const payload = await res.json().catch(() => null);
  if (!res.ok) {
    const msg = payload?.error?.message || `${res.status} ${res.statusText}`;
    throw new Error(msg);
  }
  return payload; // {id, mime, size_bytes, url}
}

function showBanner(msg) {
  const el = qs("banner");
  el.textContent = msg;
  el.classList.remove("hidden");
}

function hideBanner() {
  const el = qs("banner");
  el.classList.add("hidden");
  el.textContent = "";
}

function setTableTitle(title, meta = "") {
  qs("tableTitle").textContent = title;
  qs("tableMeta").textContent = meta;
}

function getTableById(tableId) {
  return state.tables.find((t) => t.id === tableId) || null;
}

function getFieldById(fieldId) {
  return state.fields.find((f) => f.id === fieldId) || null;
}

function splitCsv(input) {
  return String(input)
    .split(",")
    .map((s) => s.trim())
    .filter((s) => s.length > 0);
}

function createMultiCombo({
  options,
  selectedValues = [],
  placeholder = "（留空）",
  searchPlaceholder = "搜索…",
  commitOnClose = false,
  onChange = null,
  onCommit = null,
  onCancel = null,
} = {}) {
  const opts = (options || []).map((o) => ({ value: String(o.value), label: String(o.label ?? o.value) }));
  const selected = new Set((selectedValues || []).map((v) => String(v)));

  const root = document.createElement("div");
  root.className = "combo";

  const btn = document.createElement("button");
  btn.type = "button";
  btn.className = "combo-btn";
  root.appendChild(btn);

  const pop = document.createElement("div");
  pop.className = "combo-pop hidden";
  root.appendChild(pop);

  const search = document.createElement("input");
  search.type = "text";
  search.className = "input combo-search";
  search.placeholder = searchPlaceholder;
  pop.appendChild(search);

  const list = document.createElement("div");
  list.className = "combo-list";
  pop.appendChild(list);

  let isOpen = false;
  let docHandler = null;

  const updateButtonText = () => {
    const selectedArr = [...selected];
    if (!selectedArr.length) {
      btn.textContent = placeholder;
      btn.classList.add("combo-muted");
      return;
    }
    btn.classList.remove("combo-muted");
    if (selectedArr.length === 1) {
      const only = selectedArr[0];
      const o = opts.find((x) => x.value === only);
      btn.textContent = o?.label || only;
      return;
    }
    if (selectedArr.length <= 3) {
      const labels = selectedArr
        .map((v) => opts.find((x) => x.value === v)?.label || v)
        .map((s) => String(s));
      btn.textContent = labels.join("、");
      return;
    }
    btn.textContent = `已选 ${selectedArr.length} 项`;
  };

  const renderList = () => {
    const q = search.value.trim().toLowerCase();
    list.innerHTML = "";
    const filtered = q.length
      ? opts.filter((o) => o.label.toLowerCase().includes(q) || o.value.toLowerCase().includes(q))
      : opts;
    if (!filtered.length) {
      const empty = document.createElement("div");
      empty.className = "empty";
      empty.style.padding = "10px";
      empty.textContent = "无匹配项";
      list.appendChild(empty);
      return;
    }
    for (const o of filtered) {
      const item = document.createElement("div");
      item.className = `combo-item ${selected.has(o.value) ? "combo-item-selected" : ""}`;
      item.dataset.value = o.value;
      item.innerHTML = `<span>${escapeHtml(o.label)}</span><span class="combo-check">✓</span>`;
      list.appendChild(item);
    }
  };

  const emitChange = () => {
    const arr = [...selected];
    if (typeof onChange === "function") onChange(arr);
  };

  const open = () => {
    if (isOpen) return;
    isOpen = true;
    pop.classList.remove("hidden");
    search.value = "";
    renderList();
    search.focus();
    docHandler = (ev) => {
      if (root.contains(ev.target)) return;
      close(true);
    };
    document.addEventListener("mousedown", docHandler, true);
  };

  const close = (commit) => {
    if (!isOpen) return;
    isOpen = false;
    pop.classList.add("hidden");
    if (docHandler) document.removeEventListener("mousedown", docHandler, true);
    docHandler = null;
    if (commitOnClose && commit && typeof onCommit === "function") onCommit([...selected]);
  };

  btn.addEventListener("click", () => {
    if (isOpen) close(true);
    else open();
  });
  search.addEventListener("input", () => renderList());
  search.addEventListener("keydown", (ev) => {
    if (ev.key === "Enter") {
      ev.preventDefault();
      return;
    }
    if (ev.key === "Escape") {
      ev.preventDefault();
      close(false);
      if (typeof onCancel === "function") onCancel();
    }
  });
  list.addEventListener("click", (ev) => {
    const item = ev.target.closest(".combo-item");
    if (!item) return;
    const v = item.dataset.value;
    if (!v) return;
    if (selected.has(v)) selected.delete(v);
    else selected.add(v);
    item.classList.toggle("combo-item-selected", selected.has(v));
    updateButtonText();
    emitChange();
  });

  updateButtonText();

  return {
    root,
    open,
    close,
    getSelected: () => [...selected],
    setSelected: (arr) => {
      selected.clear();
      for (const v of arr || []) selected.add(String(v));
      updateButtonText();
      renderList();
      emitChange();
    },
  };
}

function setActionsEnabled(enabled) {
  for (const id of ["addRowBtn", "tableActionsBtn"]) {
    const el = qs(id);
    if (!el) continue;
    el.disabled = !enabled;
  }
}

const STORAGE_KEYS = {
  viewMode: "mvt:viewMode",
  apiToken: "mvt:apiToken",
  colWidthsPrefix: "mvt:colWidths:",
  frozenColPrefix: "mvt:frozenCol:",
};

function loadTableUiPrefs(tableId) {
  state.colWidths = {};
  state.frozenFieldId = null;
  if (!tableId) return;

  try {
    const raw = localStorage.getItem(`${STORAGE_KEYS.colWidthsPrefix}${tableId}`);
    const obj = raw ? JSON.parse(raw) : null;
    if (obj && typeof obj === "object") state.colWidths = obj;
  } catch {
    state.colWidths = {};
  }

  try {
    const fid = localStorage.getItem(`${STORAGE_KEYS.frozenColPrefix}${tableId}`);
    state.frozenFieldId = fid && fid.trim().length > 0 ? fid.trim() : null;
  } catch {
    state.frozenFieldId = null;
  }
}

function saveColWidths(tableId) {
  if (!tableId) return;
  try {
    localStorage.setItem(`${STORAGE_KEYS.colWidthsPrefix}${tableId}`, JSON.stringify(state.colWidths || {}));
  } catch {
    // ignore
  }
}

function setColWidth(tableId, fieldId, widthPx) {
  if (!tableId || !fieldId) return;
  const w = Math.max(60, Math.min(900, Number.parseInt(String(widthPx || 0), 10) || 0));
  if (!w) return;
  if (!state.colWidths || typeof state.colWidths !== "object") state.colWidths = {};
  state.colWidths[fieldId] = w;
  saveColWidths(tableId);
}

function clearColWidth(tableId, fieldId) {
  if (!tableId || !fieldId) return;
  if (!state.colWidths || typeof state.colWidths !== "object") state.colWidths = {};
  delete state.colWidths[fieldId];
  saveColWidths(tableId);
}

function setFrozenField(tableId, fieldIdOrNull) {
  if (!tableId) return;
  const v = fieldIdOrNull && String(fieldIdOrNull).trim().length > 0 ? String(fieldIdOrNull).trim() : "";
  state.frozenFieldId = v.length ? v : null;
  try {
    localStorage.setItem(`${STORAGE_KEYS.frozenColPrefix}${tableId}`, v);
  } catch {
    // ignore
  }
}

function defaultColWidthForField(field) {
  const t = field?.type || "string";
  if (t === "int") return 120;
  if (t === "float") return 140;
  if (t === "date") return 150;
  if (t === "enum_single") return 170;
  if (t === "enum_multi") return 220;
  if (t === "image") return 140;
  if (t === "link") return 240;
  return 240; // string/default
}

function getColWidthForField(field) {
  if (!state.tableId) return defaultColWidthForField(field);
  const fid = field?.id || "";
  const raw = state.colWidths && typeof state.colWidths === "object" ? state.colWidths[fid] : null;
  const v = Number.parseInt(String(raw || ""), 10);
  if (Number.isFinite(v) && v >= 60 && v <= 900) return v;
  return defaultColWidthForField(field);
}

function setTokenCookie(token) {
  const t = token && token.trim().length > 0 ? token.trim() : "";
  if (t.length > 0) {
    document.cookie = `mvt_token=${t}; Path=/; Max-Age=604800; SameSite=Lax`;
  } else {
    document.cookie = `mvt_token=; Path=/; Max-Age=0; SameSite=Lax`;
  }
}

function updateViewModeButtons() {
  const isGrid = state.viewMode === "grid";
  qs("viewGridBtn").classList.toggle("seg-btn-active", isGrid);
  qs("viewGalleryBtn").classList.toggle("seg-btn-active", !isGrid);
}

function initViewModeFromStorage() {
  const v = localStorage.getItem(STORAGE_KEYS.viewMode);
  if (v === "grid" || v === "gallery") state.viewMode = v;
  updateViewModeButtons();
}

function initAuthTokenFromStorage() {
  const t = localStorage.getItem(STORAGE_KEYS.apiToken);
  state.apiToken = t && t.trim().length > 0 ? t.trim() : null;
  if (state.apiToken) setTokenCookie(state.apiToken);
}

function setAuthToken(token) {
  const t = token && token.trim().length > 0 ? token.trim() : "";
  if (t.length > 0) {
    state.apiToken = t;
    localStorage.setItem(STORAGE_KEYS.apiToken, t);
    setTokenCookie(t);
  } else {
    state.apiToken = null;
    localStorage.removeItem(STORAGE_KEYS.apiToken);
    setTokenCookie("");
  }
}

function setViewMode(mode) {
  if (mode !== "grid" && mode !== "gallery") return;
  state.viewMode = mode;
  localStorage.setItem(STORAGE_KEYS.viewMode, mode);
  updateViewModeButtons();
  renderTableView();
}

function renderDocuments() {
  const select = qs("docSelect");
  select.innerHTML = "";

  if (!state.documents.length) {
    const opt = document.createElement("option");
    opt.value = "";
    opt.textContent = "（暂无文档）";
    select.appendChild(opt);
    select.disabled = true;
    if (qs("newTableBtn")) qs("newTableBtn").disabled = true;
    return;
  }

  select.disabled = false;
  for (const d of state.documents) {
    const opt = document.createElement("option");
    opt.value = d.id;
    opt.textContent = d.name || d.id;
    select.appendChild(opt);
  }
  if (state.documentId) select.value = state.documentId;
  if (qs("newTableBtn")) qs("newTableBtn").disabled = !state.documentId;
}

function renderTables() {
  const list = qs("tableList");
  list.innerHTML = "";

  if (!state.tables.length) {
    list.innerHTML = `<div class="empty">这个文档还没有表。点击「+ 新建表」创建第一张表。</div>`;
    return;
  }

  for (const t of state.tables) {
    const item = document.createElement("div");
    item.className = `table-item ${t.id === state.tableId ? "active" : ""}`;
    item.dataset.tableId = t.id;
    item.innerHTML = `
      <div>
        <div class="table-name">${escapeHtml(t.name)}</div>
      </div>
      <button
        type="button"
        class="btn btn-ghost btn-icon table-menu-btn"
        data-action="table-menu"
        data-table-id="${escapeHtml(t.id)}"
        aria-label="表操作"
        title="表操作"
      >⋯</button>
    `;
    list.appendChild(item);
  }
}

function normalizeImageIds(value) {
  if (value === null || value === undefined) return [];
  if (typeof value === "string") return value.length > 0 ? [value] : [];
  if (Array.isArray(value)) {
    return value.filter((x) => typeof x === "string" && x.length > 0);
  }
  return [];
}

function jsonStable(value) {
  if (value === undefined) return "undefined";
  try {
    return JSON.stringify(value);
  } catch {
    return String(value);
  }
}

function formatValue(field, value) {
  if (value === undefined || value === null) return "";

  if (field?.type === "image") {
    const ids = normalizeImageIds(value);
    if (!ids.length) return "";
    const url = `/api/v1/images/${encodeURIComponent(ids[0])}`;
    const badge = ids.length > 1 ? `<span class="img-badge">+${ids.length - 1}</span>` : "";
    return `<span class="img-wrap"><img class="img" src="${url}" alt="image" loading="lazy" />${badge}</span>`;
  }

  if (field?.type === "link") {
    const targetTableId = field?.options?.target_table_id || null;
    const cache = targetTableId ? state.linkCache.get(targetTableId) : null;
    const items = Array.isArray(value) ? value : [value];
    const chips = items
      .filter((x) => x !== null && x !== undefined && String(x).length > 0)
      .map((x) => {
        const id = String(x);
        const label = cache?.idToTitle?.[id] || id;
        return `<span class="chip" title="${escapeHtml(id)}">${escapeHtml(label)}</span>`;
      })
      .join("");
    return `<div class="chips">${chips}</div>`;
  }

  if (Array.isArray(value)) {
    return `<div class="chips">${value
      .map((x) => `<span class="chip">${escapeHtml(x)}</span>`)
      .join("")}</div>`;
  }

  if (typeof value === "object") {
    return `<span class="cell-muted">${escapeHtml(JSON.stringify(value))}</span>`;
  }

  return escapeHtml(value);
}

function renderTableView() {
  const root = qs("tableView");
  root.innerHTML = "";

  if (!state.tableId) {
    root.innerHTML = `<div class="empty">左侧选择一个表来查看数据。</div>`;
    setActionsEnabled(false);
    return;
  }
  setActionsEnabled(true);

  if (!state.fields.length) {
    root.innerHTML = `<div class="empty">这个表还没有字段（列）。点击右上角「操作」→「字段管理」添加字段，然后再「+ 新建记录」。</div>`;
    return;
  }

  if (state.viewMode === "gallery") {
    renderGalleryView(root);
    return;
  }

  renderGridView(root);
}

function pickRecordTitle(record) {
  return pickRecordTitleFromFields(state.fields, record);
}

function pickRecordTitleFromFields(fields, record) {
  for (const f of fields || []) {
    if (f.type !== "string") continue;
    const v = record?.values ? record.values[f.id] : undefined;
    if (typeof v === "string" && v.trim().length > 0) return v.trim();
  }
  return record?.id ? `${record.id.slice(0, 8)}…` : "Record";
}

async function loadLinkTargetCache(targetTableId) {
  if (!targetTableId) return;
  const [fieldsOut, recordsOut] = await Promise.all([
    apiJson("GET", `/api/v1/tables/${targetTableId}/fields`),
    apiJson("GET", `/api/v1/tables/${targetTableId}/records?limit=200&offset=0`),
  ]);

  const fields = fieldsOut.items || [];
  const records = recordsOut.items || [];

  const primary = fields.find((f) => f.type === "string") || null;
  const primaryFieldId = primary?.id || null;

  const idToTitle = {};
  for (const r of records) {
    idToTitle[r.id] = pickRecordTitleFromFields(fields, r);
  }

  state.linkCache.set(targetTableId, { fields, records, primaryFieldId, idToTitle });
}

async function refreshLinkCachesForCurrentTable() {
  const targets = state.fields
    .filter((f) => f.type === "link")
    .map((f) => f.options?.target_table_id)
    .filter((x) => !isBlank(x));
  const uniq = [...new Set(targets)];
  await Promise.all(uniq.map((tid) => loadLinkTargetCache(tid).catch(() => null)));
}

function renderGalleryView(root) {
  const imageField = state.fields.find((f) => f.type === "image") || null;
  const grid = document.createElement("div");
  grid.className = "gallery-grid";

  for (const r of state.records) {
    const ids = imageField ? normalizeImageIds(r.values ? r.values[imageField.id] : undefined) : [];
    const coverId = ids[0] || null;
    const badge = ids.length > 1 ? `<span class="img-badge">+${ids.length - 1}</span>` : "";
    const thumb = coverId
      ? `<img src="/api/v1/images/${encodeURIComponent(coverId)}" alt="cover" loading="lazy" />${badge}`
      : `<div class="placeholder">${imageField ? "No Image" : "No Image Field"}</div>`;

    const card = document.createElement("div");
    card.className = "card";
    card.innerHTML = `
      <div class="card-thumb">${thumb}</div>
      <div class="card-body">
        <div class="card-title">${escapeHtml(pickRecordTitle(r))}</div>
        <div class="card-actions">
          <button class="btn btn-ghost" data-action="edit-record" data-record-id="${escapeHtml(r.id)}">编辑</button>
          <button class="btn btn-ghost btn-danger" data-action="delete-record" data-record-id="${escapeHtml(
            r.id
          )}">删除</button>
        </div>
      </div>
    `;
    grid.appendChild(card);
  }

  root.appendChild(grid);

  if (!state.records.length) {
    const empty = document.createElement("div");
    empty.className = "empty";
    empty.textContent = "这个表还没有记录（行）。点击「+ 新建记录」。";
    root.appendChild(empty);
  }
}

function renderGridView(root) {
  const cols = state.fields.slice();
  const frozenId = state.frozenFieldId;
  const colgroup = `
    <colgroup>
      ${cols
        .map((f) => {
          const w = getColWidthForField(f);
          return `<col data-field-id="${escapeHtml(f.id)}" style="width: ${w}px" />`;
        })
        .join("")}
      <col class="actions-col-col" style="width: 108px" />
    </colgroup>
  `;
  const header = `
    <thead>
      <tr>
        ${cols
          .map((f) => {
            const frozen = frozenId && frozenId === f.id;
            const pin = frozen ? "取消固定" : "固定";
            return `<th class="${frozen ? "frozen" : ""}" data-field-id="${escapeHtml(f.id)}">
              <div class="th-head">
                <div class="th-title">${escapeHtml(f.name)}</div>
                <div class="cell-muted">${escapeHtml(f.type)}</div>
              </div>
              <button type="button" class="pin-btn" data-action="freeze-col" data-field-id="${escapeHtml(
                f.id
              )}">${pin}</button>
              <span class="col-resizer" title="拖动调整列宽（双击重置）" data-field-id="${escapeHtml(f.id)}"></span>
            </th>`;
          })
          .join("")}
        <th class="actions-col">操作</th>
      </tr>
    </thead>
  `;

  const body = `
    <tbody>
      ${state.records
        .map((r) => {
          const cells = cols
            .map((f) => {
              const v = r.values ? r.values[f.id] : undefined;
              const frozen = frozenId && frozenId === f.id;
              return `<td class="${frozen ? "frozen" : ""}" data-record-id="${escapeHtml(
                r.id
              )}" data-field-id="${escapeHtml(f.id)}">${formatValue(f, v)}</td>`;
            })
            .join("");
          return `<tr>
            ${cells}
            <td class="actions-col">
              <button class="btn btn-ghost btn-sm" data-action="edit-record" data-record-id="${escapeHtml(
                r.id
              )}">编辑</button>
              <button class="btn btn-ghost btn-danger btn-sm" data-action="delete-record" data-record-id="${escapeHtml(
                r.id
              )}">删除</button>
            </td>
          </tr>`;
        })
        .join("")}
    </tbody>
  `;

  const table = document.createElement("table");
  table.className = "data";
  table.innerHTML = colgroup + header + body;
  root.appendChild(table);

  if (!state.records.length) {
    const empty = document.createElement("div");
    empty.className = "empty";
    empty.style.marginTop = "12px";
    empty.textContent = "这个表还没有记录（行）。点击「+ 新建记录」。";
    root.appendChild(empty);
  }
}

function toggleFrozenColumn(fieldId) {
  if (!state.tableId || !fieldId) return;
  const next = state.frozenFieldId === fieldId ? null : fieldId;
  setFrozenField(state.tableId, next);
  renderTableView();
}

let colResizeState = null;

function startColumnResize(fieldId, ev) {
  if (!state.tableId || !fieldId) return;
  const root = qs("tableView");
  const table = root ? root.querySelector("table.data") : null;
  if (!table) return;

  const col = table.querySelector(`col[data-field-id="${fieldId}"]`);
  const th = table.querySelector(`th[data-field-id="${fieldId}"]`);
  if (!col || !th) return;

  const startX = ev.clientX;
  const startW = Math.max(60, Math.round(th.getBoundingClientRect().width));

  colResizeState = { fieldId, col, th, startX, startW };
  document.body.classList.add("col-resizing");

  const onMove = (e) => {
    if (!colResizeState) return;
    const dx = e.clientX - colResizeState.startX;
    const nextW = Math.max(60, Math.min(900, colResizeState.startW + dx));
    colResizeState.col.style.width = `${Math.round(nextW)}px`;
  };

  const onUp = () => {
    if (!colResizeState) return;
    const widthStr = colResizeState.col.style.width || "";
    const w = Number.parseInt(widthStr.replace("px", "").trim(), 10);
    if (Number.isFinite(w) && w >= 60) setColWidth(state.tableId, colResizeState.fieldId, w);
    colResizeState = null;
    document.body.classList.remove("col-resizing");
    document.removeEventListener("mousemove", onMove);
    document.removeEventListener("mouseup", onUp);
  };

  document.addEventListener("mousemove", onMove);
  document.addEventListener("mouseup", onUp);
}

async function loadDocuments() {
  const data = await apiJson("GET", "/api/v1/documents");
  const items = data.items || [];
  const prev = state.documentId;
  state.documents = items;
  state.documentId = items.find((d) => d.id === prev)?.id ?? items[0]?.id ?? null;
  renderDocuments();
}

async function loadTables() {
  if (!state.documentId) {
    state.tables = [];
    state.tableId = null;
    renderTables();
    return;
  }
  const data = await apiJson("GET", `/api/v1/documents/${state.documentId}/tables`);
  const items = data.items || [];
  const prev = state.tableId;
  state.tables = items;
  state.tableId = items.find((t) => t.id === prev)?.id ?? items[0]?.id ?? null;
  renderTables();
}

async function loadTableData() {
  if (!state.tableId) {
    state.fields = [];
    state.records = [];
    state.pageTotal = 0;
    setTableTitle("请选择一个表");
    qs("pager").classList.add("hidden");
    renderTableView();
    return;
  }

  const table = state.tables.find((t) => t.id === state.tableId);
  setTableTitle(table?.name || "Table", "");

  const fields = await apiJson("GET", `/api/v1/tables/${state.tableId}/fields`);
  state.fields = fields.items || [];
  if (state.frozenFieldId && !state.fields.some((f) => f.id === state.frozenFieldId)) {
    setFrozenField(state.tableId, null);
  }

  const limit = Math.max(1, Math.min(200, Number.parseInt(String(state.pageLimit || 50), 10) || 50));
  state.pageLimit = limit;
  const offset0 = Math.max(0, Number.parseInt(String(state.pageOffset || 0), 10) || 0);
  state.pageOffset = offset0;

  let records = await apiJson(
    "GET",
    `/api/v1/tables/${state.tableId}/records?limit=${encodeURIComponent(limit)}&offset=${encodeURIComponent(offset0)}`
  );

  const total0 = Number.parseInt(String(records.total ?? 0), 10) || 0;
  state.pageTotal = total0;

  // If current page is out-of-range (e.g. deleted rows), jump back to last page and retry once.
  const items0 = records.items || [];
  if (items0.length === 0 && total0 > 0 && offset0 > 0) {
    const lastOffset = Math.max(0, Math.floor((total0 - 1) / limit) * limit);
    if (lastOffset !== offset0) {
      state.pageOffset = lastOffset;
      records = await apiJson(
        "GET",
        `/api/v1/tables/${state.tableId}/records?limit=${encodeURIComponent(limit)}&offset=${encodeURIComponent(
          lastOffset
        )}`
      );
      state.pageTotal = Number.parseInt(String(records.total ?? total0), 10) || total0;
    }
  }

  state.records = records.items || [];
  await refreshLinkCachesForCurrentTable();
  if (state.editingRecordId && !state.records.some((r) => r.id === state.editingRecordId)) {
    state.editingRecordId = null;
  }

  setTableTitle(
    table?.name || "Table",
    `fields: ${state.fields.length} · records: ${state.pageTotal} · showing: ${state.records.length}`
  );

  updatePagerUi({ limit: state.pageLimit, offset: state.pageOffset, total: state.pageTotal, count: state.records.length });
  renderTableView();
}

function updatePagerUi({ limit, offset, total, count }) {
  const pager = qs("pager");
  const label = qs("pagerLabel");
  const prev = qs("prevPageBtn");
  const next = qs("nextPageBtn");
  const size = qs("pageSize");
  if (!pager || !label || !prev || !next || !size) return;

  const lim = Math.max(1, Math.min(200, Number.parseInt(String(limit || 50), 10) || 50));
  const off = Math.max(0, Number.parseInt(String(offset || 0), 10) || 0);
  const tot = Math.max(0, Number.parseInt(String(total || 0), 10) || 0);
  const cnt = Math.max(0, Number.parseInt(String(count || 0), 10) || 0);

  const show = tot > lim || off > 0;
  pager.classList.toggle("hidden", !show);
  size.value = String(lim);

  const start = tot === 0 ? 0 : Math.min(tot, off + 1);
  const end = tot === 0 ? 0 : Math.min(tot, off + cnt);
  label.textContent = tot === 0 ? "暂无记录" : `显示 ${start}-${end} / ${tot}`;

  prev.disabled = off <= 0;
  next.disabled = off + lim >= tot;
}

async function selectDocument(docId) {
  state.documentId = docId;
  state.tableId = null;
  state.fields = [];
  state.records = [];
  state.editingRecordId = null;
  state.pageOffset = 0;
  state.pageTotal = 0;
  loadTableUiPrefs(null);
  renderDocuments();
  await loadTables();
  await selectTable(state.tableId);
}

async function selectTable(tableId) {
  state.tableId = tableId;
  state.editingRecordId = null;
  state.pageOffset = 0;
  state.pageTotal = 0;
  loadTableUiPrefs(tableId);
  renderTables();
  await loadTableData();
}

async function createDocument() {
  hideBanner();
  const name0 = await openPromptDialog({
    title: "新建文档",
    subtitle: "一个文档包含多个表（Tables）。",
    label: "文档名",
    value: "我的文档",
    placeholder: "例如：吃谷记录",
    okText: "创建",
  });
  if (name0 === null) return;
  const name = String(name0).trim();
  if (!name) return;
  await apiJson("POST", "/api/v1/documents", { name });
  await refreshAll();
  showBanner("文档已创建。");
}

async function renameCurrentDocument() {
  if (!state.documentId) {
    showBanner("请先选择一个文档。");
    return;
  }
  const doc = state.documents.find((d) => d.id === state.documentId) || null;
  hideBanner();
  const next0 = await openPromptDialog({
    title: "重命名文档",
    subtitle: "仅修改名称，不影响表/字段/记录。",
    label: "文档名",
    value: doc?.name || "",
    placeholder: "输入新的文档名",
    okText: "保存",
  });
  if (next0 === null) return;
  const name = String(next0).trim();
  if (!name) return;
  if (doc && doc.name === name) return;
  await apiJson("PATCH", `/api/v1/documents/${state.documentId}`, { name });
  await loadDocuments();
  renderDocuments();
  showBanner("文档已重命名。");
}

async function deleteCurrentDocument() {
  if (!state.documentId) {
    showBanner("请先选择一个文档。");
    return;
  }
  const doc = state.documents.find((d) => d.id === state.documentId) || null;
  const label = doc?.name ? `「${doc.name}」` : state.documentId;
  const ok = await openConfirmDialog({
    title: "删除文档",
    message: `确认删除文档 ${label} 吗？\n\n将同时删除该文档下的所有表/字段/记录。\n此操作不可恢复。`,
    okText: "删除",
    danger: true,
  });
  if (!ok) return;
  hideBanner();
  await apiJson("DELETE", `/api/v1/documents/${state.documentId}`);
  await refreshAll();
  showBanner("文档已删除。");
}

async function createTable() {
  if (!state.documentId) {
    showBanner("请先创建一个文档。");
    return;
  }
  hideBanner();
  const name0 = await openPromptDialog({
    title: "新建表",
    subtitle: "表（Table）包含字段（列）和记录（行）。",
    label: "表名",
    value: "新表",
    placeholder: "例如：(谷)表格视图",
    okText: "创建",
  });
  if (name0 === null) return;
  const name = String(name0).trim();
  if (!name) return;
  await apiJson("POST", `/api/v1/documents/${state.documentId}/tables`, { name });
  await refreshAll();
  showBanner("表已创建。");
}

async function renameTableById(tableId) {
  if (!tableId) return;
  const table = state.tables.find((t) => t.id === tableId) || null;
  hideBanner();
  const next0 = await openPromptDialog({
    title: "重命名表",
    subtitle: "仅修改名称，不影响字段/记录。",
    label: "表名",
    value: table?.name || "",
    placeholder: "输入新的表名",
    okText: "保存",
  });
  if (next0 === null) return;
  const name = String(next0).trim();
  if (!name) return;
  if (table && table.name === name) return;
  await apiJson("PATCH", `/api/v1/tables/${tableId}`, { name });
  await loadTables();
  if (state.tableId === tableId) await loadTableData();
  showBanner("表已重命名。");
}

async function deleteTableById(tableId) {
  if (!tableId) return;
  const table = state.tables.find((t) => t.id === tableId) || null;
  const label = table?.name ? `「${table.name}」` : tableId;
  const ok = await openConfirmDialog({
    title: "删除表",
    message: `确认删除表 ${label} 吗？\n\n将同时删除该表下的字段/记录。\n此操作不可恢复。`,
    okText: "删除",
    danger: true,
  });
  if (!ok) return;
  hideBanner();
  await apiJson("DELETE", `/api/v1/tables/${tableId}`);
  await loadTables();
  await selectTable(state.tableId);
  showBanner("表已删除。");
}

async function renameCurrentTable() {
  if (!state.tableId) {
    showBanner("请先选择一个表。");
    return;
  }
  await renameTableById(state.tableId);
}

async function deleteCurrentTable() {
  if (!state.tableId) {
    showBanner("请先选择一个表。");
    return;
  }
  await deleteTableById(state.tableId);
}

function openDialog(dialogId) {
  const dlg = qs(dialogId);
  if (!dlg) return;
  if (typeof dlg.showModal === "function") {
    dlg.showModal();
    return;
  }
  showBanner("当前浏览器不支持 <dialog>，建议使用 Chrome/Edge。");
}

function closeDialog(dialogId) {
  const dlg = qs(dialogId);
  if (!dlg) return;
  if (typeof dlg.close === "function") dlg.close();
}

function clearDataState() {
  state.documents = [];
  state.documentId = null;
  state.tables = [];
  state.tableId = null;
  state.fields = [];
  state.records = [];
  state.editingRecordId = null;
  state.pageOffset = 0;
  state.pageTotal = 0;
  state.colWidths = {};
  state.frozenFieldId = null;
}

function setUiEnabled(enabled) {
  for (const id of [
    "docSelect",
    "docActionsBtn",
    "newTableBtn",
    "refreshBtn",
    "viewGridBtn",
    "viewGalleryBtn",
    "addRowBtn",
    "tableActionsBtn",
    "pageSize",
    "prevPageBtn",
    "nextPageBtn",
  ]) {
    const el = qs(id);
    if (!el) continue;
    el.disabled = !enabled;
  }
  if (!enabled) setActionsEnabled(false);
}

function renderAuth() {
  const loggedIn = !!state.me && !!state.apiToken;
  qs("authLoggedOut").classList.toggle("hidden", loggedIn);
  qs("authLoggedIn").classList.toggle("hidden", !loggedIn);

  const label = qs("meLabel");
  if (label) {
    if (!loggedIn) {
      label.textContent = "";
    } else {
      const name = (state.me.display_name || state.me.username || "").trim();
      label.textContent = state.me.is_admin ? `${name}（管理员）` : name;
    }
  }

  const adminLink = qs("adminLink");
  if (adminLink) adminLink.classList.toggle("hidden", !loggedIn || !state.me.is_admin);

  setUiEnabled(loggedIn);
}

async function tryRestoreSession() {
  if (!state.apiToken) return false;
  try {
    state.me = await apiJson("GET", "/api/v1/me");
    return true;
  } catch {
    setAuthToken("");
    state.me = null;
    return false;
  }
}

async function loginFromTopbar() {
  hideBanner();
  const username = qs("loginUsername").value.trim();
  const password = qs("loginPassword").value;
  if (isBlank(username) || isBlank(password)) {
    showBanner("请输入 username 和 password");
    return;
  }
  const out = await apiJson("POST", "/api/v1/auth/login", { username, password });
  setAuthToken(out.token);
  state.me = out.user;
  qs("loginPassword").value = "";
  renderAuth();
  await refreshAll();
}

async function logoutFromTopbar() {
  hideBanner();
  try {
    await apiJson("POST", "/api/v1/auth/logout", {});
  } catch {
    // ignore
  }
  setAuthToken("");
  state.me = null;
  clearDataState();
  renderAuth();
  renderDocuments();
  renderTables();
  renderTableView();
  setTableTitle("请先登录", "登录后可查看自己的文档/表/记录");
}

async function hintBootstrapIfNeeded() {
  try {
    const out = await apiJson("GET", "/api/v1/auth/bootstrap_needed");
    if (out.needed) {
      showBanner("系统未初始化：请访问 /admin.html 初始化管理员账号，然后再登录。");
    }
  } catch {
    // ignore
  }
}

function syncFieldDialogVisibility() {
  const type = qs("fieldType").value;
  qs("enumOptions").classList.toggle("hidden", !(type === "enum_single" || type === "enum_multi"));
  qs("linkOptions").classList.toggle("hidden", !(type === "link"));
}

function renderFieldsManageList() {
  const list = qs("fieldsList");
  if (!list) return;
  list.innerHTML = "";

  if (!state.tableId) {
    list.innerHTML = `<div class="empty">请先选择一个表。</div>`;
    return;
  }

  if (!state.fields.length) {
    list.innerHTML = `<div class="empty">当前表还没有字段。</div>`;
    return;
  }

  const q = (qs("fieldsSearch")?.value || "").trim().toLowerCase();
  const items = !q
    ? state.fields
    : state.fields.filter((f) => {
        const name = String(f.name || "").toLowerCase();
        const type = String(f.type || "").toLowerCase();
        return name.includes(q) || type.includes(q) || String(f.id || "").toLowerCase().includes(q);
      });

  if (!items.length) {
    list.innerHTML = `<div class="empty">未找到匹配字段。</div>`;
    return;
  }

  for (const f of items) {
    const item = document.createElement("div");
    item.className = "fields-item";

    const title = document.createElement("div");
    title.innerHTML = `
      <div class="fields-item-title">${escapeHtml(f.name)} ${f.is_required ? '<span class="req">*</span>' : ""}</div>
      <div class="fields-item-meta">type=${escapeHtml(f.type)} · id=${escapeHtml(f.id)}</div>
    `;

    const actions = document.createElement("div");
    actions.className = "fields-item-actions";
    actions.innerHTML = `
      <button type="button" class="btn btn-ghost btn-sm" data-action="edit-field" data-field-id="${escapeHtml(
        f.id
      )}">编辑</button>
      <button type="button" class="btn btn-ghost btn-danger btn-sm" data-action="delete-field" data-field-id="${escapeHtml(
        f.id
      )}">删除</button>
    `;

    item.appendChild(title);
    item.appendChild(actions);
    list.appendChild(item);
  }
}

function parseChoiceList(text) {
  const raw = String(text || "")
    .replaceAll("，", ",")
    .replaceAll("；", ";")
    .replaceAll("\t", " ");
  const parts = raw
    .split(/[,;\n\r]+/)
    .map((s) => s.trim())
    .filter((s) => s.length > 0);
  const seen = new Set();
  const out = [];
  for (const p of parts) {
    if (seen.has(p)) continue;
    seen.add(p);
    out.push(p);
  }
  return out;
}

function syncEditFieldDialogVisibility() {
  const type = qs("editFieldType").value;
  qs("editEnumOptions").classList.toggle("hidden", !(type === "enum_single" || type === "enum_multi"));
  qs("editLinkOptions").classList.toggle("hidden", !(type === "link"));
}

function fillEditLinkTargetTables(selectedId) {
  const select = qs("editLinkTargetTable");
  if (!select) return;
  select.innerHTML = "";
  for (const t of state.tables) {
    const opt = document.createElement("option");
    opt.value = t.id;
    opt.textContent = `${t.name} (${t.id.slice(0, 8)}…)`;
    select.appendChild(opt);
  }
  if (selectedId && state.tables.some((t) => t.id === selectedId)) select.value = selectedId;
  if (!select.value && state.tables.length) select.value = state.tables[0].id;
}

async function openEditFieldDialog(fieldId, { returnToManage = false } = {}) {
  if (!state.tableId) {
    showBanner("请先选择一个表。");
    return;
  }
  hideBanner();

  const fields = await apiJson("GET", `/api/v1/tables/${state.tableId}/fields`);
  state.fields = fields.items || [];

  const field = state.fields.find((f) => f.id === fieldId) || null;
  if (!field) {
    showBanner("字段不存在，请刷新后重试。");
    return;
  }

  state.editingFieldId = fieldId;
  state.returnToFieldsDialog = !!returnToManage;

  qs("fieldEditMeta").textContent = `id=${field.id} · 当前类型=${field.type}`;
  qs("editFieldName").value = field.name || "";
  qs("editFieldType").value = field.type || "string";
  qs("editFieldRequired").checked = !!field.is_required;

  // Enum options
  if (field.type === "enum_single" || field.type === "enum_multi") {
    const choices = Array.isArray(field.options?.choices) ? field.options.choices.map((c) => String(c)) : [];
    qs("editEnumChoices").value = choices.join(", ");
  } else {
    qs("editEnumChoices").value = "";
  }

  // Link options
  const targetId = field.options?.target_table_id ? String(field.options.target_table_id) : "";
  fillEditLinkTargetTables(targetId);
  qs("editLinkMulti").checked = !!field.options?.multi;

  syncEditFieldDialogVisibility();
  openDialog("fieldEditDialog");
}

async function closeEditFieldDialog() {
  closeDialog("fieldEditDialog");
  state.editingFieldId = null;
  const back = state.returnToFieldsDialog;
  state.returnToFieldsDialog = false;
  if (back) {
    try {
      await openManageFieldsDialog();
    } catch (e) {
      showBanner(e.message);
    }
  }
}

async function submitEditFieldForm(e) {
  e.preventDefault();
  hideBanner();
  if (!state.tableId) return;

  const fieldId = state.editingFieldId;
  if (!fieldId) return;

  const current = state.fields.find((f) => f.id === fieldId) || null;
  if (!current) {
    showBanner("字段不存在，请刷新后重试。");
    return;
  }

  const name = qs("editFieldName").value.trim();
  const type = qs("editFieldType").value;
  const is_required = !!qs("editFieldRequired").checked;

  if (isBlank(name)) {
    showBanner("字段名不能为空。");
    return;
  }

  let options = null;
  if (type === "enum_single" || type === "enum_multi") {
    const choices = parseChoiceList(qs("editEnumChoices").value);
    if (!choices.length) {
      showBanner("枚举字段需要提供 choices。");
      return;
    }
    options = { choices };
  } else if (type === "link") {
    const target_table_id = qs("editLinkTargetTable").value;
    if (isBlank(target_table_id)) {
      showBanner("关联字段需要选择 target_table_id。");
      return;
    }
    const multi = !!qs("editLinkMulti").checked;
    options = { target_table_id, multi };
  } else {
    options = null; // not used
  }

  const patch = {};
  if (name !== current.name) patch.name = name;
  if (is_required !== !!current.is_required) patch.is_required = is_required;

  const typeChanged = type !== current.type;
  if (typeChanged) {
    const ok = confirm("切换字段类型会清空该字段在所有记录中的数据（不可恢复）。是否继续？");
    if (!ok) return;
    patch.type = type;
    patch.clear_values = true;
    patch.options = options || {};
  } else {
    // Only send options for types that have editable options UI.
    if (type === "enum_single" || type === "enum_multi" || type === "link") {
      const next = options || {};
      const prev = current.options || {};
      if (jsonStable(prev) !== jsonStable(next)) patch.options = next;
    }
  }

  if (!Object.keys(patch).length) {
    showBanner("未检测到修改。");
    await closeEditFieldDialog();
    return;
  }

  try {
    await apiJson("PATCH", `/api/v1/fields/${fieldId}`, patch);
    showBanner("字段已保存。");
    await loadTableData();
    await closeEditFieldDialog();
  } catch (err) {
    showBanner(err.message);
  }
}

async function openManageFieldsDialog() {
  if (!state.tableId) {
    showBanner("请先选择一个表。");
    return;
  }
  hideBanner();
  // Ensure latest fields before managing.
  const fields = await apiJson("GET", `/api/v1/tables/${state.tableId}/fields`);
  state.fields = fields.items || [];
  if (qs("fieldsSearch")) qs("fieldsSearch").value = "";
  renderFieldsManageList();
  openDialog("fieldsDialog");
}

async function deleteField(fieldId) {
  if (!fieldId) return;
  const field = state.fields.find((f) => f.id === fieldId) || null;
  const name = field?.name || fieldId;
  if (!confirm(`确认删除字段「${name}」吗？\n这会同时删除该字段在所有记录里的值（不可恢复）。`)) return;
  hideBanner();
  try {
    await apiJson("DELETE", `/api/v1/fields/${fieldId}`);
    showBanner(`已删除字段：${name}`);
    await loadTableData();
    renderFieldsManageList();
  } catch (e) {
    showBanner(e.message);
  }
}

function fillLinkTargetTables() {
  const select = qs("linkTargetTable");
  select.innerHTML = "";
  for (const t of state.tables) {
    const opt = document.createElement("option");
    opt.value = t.id;
    opt.textContent = `${t.name} (${t.id.slice(0, 8)}…)`;
    select.appendChild(opt);
  }
  if (state.tableId) {
    // Prefer the first non-current table when possible.
    const other = state.tables.find((t) => t.id !== state.tableId);
    select.value = other?.id ?? state.tableId;
  }
}

async function openCreateFieldDialog() {
  if (!state.tableId) {
    showBanner("请先选择一个表。");
    return;
  }
  hideBanner();
  qs("fieldName").value = "";
  qs("fieldType").value = "string";
  qs("fieldRequired").checked = false;
  qs("enumChoices").value = "";
  qs("linkMulti").checked = false;
  fillLinkTargetTables();
  syncFieldDialogVisibility();
  openDialog("fieldDialog");
}

async function submitCreateFieldForm(e) {
  e.preventDefault();
  hideBanner();
  if (!state.tableId) return;

  const name = qs("fieldName").value.trim();
  const type = qs("fieldType").value;
  const is_required = !!qs("fieldRequired").checked;
  if (isBlank(name)) {
    showBanner("字段名不能为空。");
    return;
  }

  let options = {};
  if (type === "enum_single" || type === "enum_multi") {
    const choices = splitCsv(qs("enumChoices").value);
    if (!choices.length) {
      showBanner("枚举字段需要提供 choices。");
      return;
    }
    options = { choices };
  } else if (type === "link") {
    const target_table_id = qs("linkTargetTable").value;
    if (isBlank(target_table_id)) {
      showBanner("关联字段需要选择 target_table_id。");
      return;
    }
    const multi = !!qs("linkMulti").checked;
    options = { target_table_id, multi };
  }

  try {
    await apiJson("POST", `/api/v1/tables/${state.tableId}/fields`, { name, type, is_required, options });
    const back = state.returnToFieldsDialog;
    state.returnToFieldsDialog = false;
    closeDialog("fieldDialog");
    await loadTableData();
    if (back) await openManageFieldsDialog();
  } catch (err) {
    showBanner(err.message);
  }
}

async function listRecordsForTable(tableId) {
  const data = await apiJson("GET", `/api/v1/tables/${tableId}/records?limit=200&offset=0`);
  return data.items || [];
}

function buildRecordFieldRow(container, field) {
  const wrapper = document.createElement("label");
  wrapper.className = "field";

  const label = document.createElement("div");
  label.className = "field-label";
  label.innerHTML = `${escapeHtml(field.name)} <span class="cell-muted">${escapeHtml(field.type)}</span>${
    field.is_required ? ' <span class="req">*</span>' : ""
  }`;

  wrapper.appendChild(label);

  const id = `rf-${field.id}`;
  const hint = document.createElement("div");
  hint.className = "hint";

  const options = field.options || {};

  if (field.type === "string") {
    const input = document.createElement("input");
    input.className = "input";
    input.id = id;
    input.placeholder = field.is_required ? "必填" : "可选";
    wrapper.appendChild(input);
  } else if (field.type === "int") {
    const input = document.createElement("input");
    input.className = "input";
    input.id = id;
    input.type = "number";
    input.step = "1";
    input.placeholder = field.is_required ? "必填" : "可选";
    wrapper.appendChild(input);
  } else if (field.type === "float") {
    const input = document.createElement("input");
    input.className = "input";
    input.id = id;
    input.type = "number";
    input.step = "any";
    input.placeholder = field.is_required ? "必填" : "可选";
    wrapper.appendChild(input);
  } else if (field.type === "date") {
    const input = document.createElement("input");
    input.className = "input";
    input.id = id;
    input.type = "date";
    input.placeholder = field.is_required ? "必填" : "可选";
    wrapper.appendChild(input);
  } else if (field.type === "enum_single") {
    const select = document.createElement("select");
    select.className = "select";
    select.id = id;
    const empty = document.createElement("option");
    empty.value = "";
    empty.textContent = field.is_required ? "请选择…" : "（留空）";
    select.appendChild(empty);
    for (const c of options.choices || []) {
      const opt = document.createElement("option");
      opt.value = c;
      opt.textContent = c;
      select.appendChild(opt);
    }
    wrapper.appendChild(select);
  } else if (field.type === "enum_multi") {
    const hidden = document.createElement("input");
    hidden.type = "hidden";
    hidden.id = id;
    wrapper.appendChild(hidden);

    const choices = options.choices || [];
    const combo = createMultiCombo({
      options: choices.map((c) => ({ value: c, label: c })),
      placeholder: field.is_required ? "请选择…" : "（留空）",
      onChange: (arr) => {
        hidden.value = arr.length ? JSON.stringify(arr) : "";
      },
    });
    wrapper.appendChild(combo.root);

    hint.textContent = "多选：点击选择/取消（支持搜索）";
    wrapper.appendChild(hint);
  } else if (field.type === "image") {
    const input = document.createElement("input");
    input.className = "input";
    input.id = id;
    input.type = "file";
    input.accept = "image/*";
    input.multiple = true;
    wrapper.appendChild(input);
    hint.textContent = "可选择多张图片（预览默认取第一张）";
    wrapper.appendChild(hint);
  } else if (field.type === "link") {
    const target = options.target_table_id || "";
    const multi = !!options.multi;
    const cache = target ? state.linkCache.get(target) : null;
    const candidates = cache?.records || [];
    const idToTitle = cache?.idToTitle || {};
    if (!target) {
      hint.textContent = "该关联字段缺少 target_table_id（请检查字段 options）";
      wrapper.appendChild(hint);
    } else if (!multi) {
      const select = document.createElement("select");
      select.className = "select";
      select.id = id;
      const empty = document.createElement("option");
      empty.value = "";
      empty.textContent = field.is_required ? "请选择关联记录…" : "（留空）";
      select.appendChild(empty);
      for (const r of candidates) {
        const opt = document.createElement("option");
        opt.value = r.id;
        const title = idToTitle[r.id] || r.id;
        opt.textContent = `${title} (${r.id.slice(0, 8)}…)`;
        select.appendChild(opt);
      }
      wrapper.appendChild(select);
      const tname = getTableById(target)?.name || target;
      hint.textContent = `目标表：${tname}`;
      wrapper.appendChild(hint);
    } else {
      const hidden = document.createElement("input");
      hidden.type = "hidden";
      hidden.id = id;
      wrapper.appendChild(hidden);

      const combo = createMultiCombo({
        options: candidates.map((r) => {
          const title = idToTitle[r.id] || r.id;
          return { value: r.id, label: `${title} (${r.id.slice(0, 8)}…)` };
        }),
        placeholder: field.is_required ? "请选择关联记录…" : "（留空）",
        onChange: (arr) => {
          hidden.value = arr.length ? JSON.stringify(arr) : "";
        },
      });
      wrapper.appendChild(combo.root);
      const tname = getTableById(target)?.name || target;
      hint.textContent = `目标表：${tname}（多选）`;
      wrapper.appendChild(hint);
    }
  } else {
    const input = document.createElement("input");
    input.className = "input";
    input.id = id;
    input.placeholder = "暂不支持的字段类型";
    input.disabled = true;
    wrapper.appendChild(input);
  }

  container.appendChild(wrapper);
}

async function openCreateRecordDialog() {
  if (!state.tableId) {
    showBanner("请先选择一个表。");
    return;
  }
  if (!state.fields.length) {
    showBanner("请先创建字段（列），再创建记录（行）。");
    return;
  }
  hideBanner();

  await refreshLinkCachesForCurrentTable();

  const container = qs("recordFormFields");
  container.innerHTML = "";
  for (const f of state.fields) buildRecordFieldRow(container, f);

  openDialog("recordDialog");
}

function buildEditFieldRow(container, field, record) {
  const wrapper = document.createElement("label");
  wrapper.className = "field";

  const label = document.createElement("div");
  label.className = "field-label";
  label.innerHTML = `${escapeHtml(field.name)} <span class="cell-muted">${escapeHtml(field.type)}</span>${
    field.is_required ? ' <span class="req">*</span>' : ""
  }`;
  wrapper.appendChild(label);

  const id = `ef-${field.id}`;
  const hint = document.createElement("div");
  hint.className = "hint";

  const options = field.options || {};
  const cur = record?.values ? record.values[field.id] : undefined;

  if (field.type === "string") {
    const input = document.createElement("input");
    input.className = "input";
    input.id = id;
    input.value = typeof cur === "string" ? cur : "";
    input.placeholder = field.is_required ? "必填" : "（留空表示清空）";
    wrapper.appendChild(input);
  } else if (field.type === "int") {
    const input = document.createElement("input");
    input.className = "input";
    input.id = id;
    input.type = "number";
    input.step = "1";
    input.value = typeof cur === "number" ? String(Math.trunc(cur)) : "";
    input.placeholder = field.is_required ? "必填" : "（留空表示清空）";
    wrapper.appendChild(input);
  } else if (field.type === "float") {
    const input = document.createElement("input");
    input.className = "input";
    input.id = id;
    input.type = "number";
    input.step = "any";
    input.value = typeof cur === "number" ? String(cur) : "";
    input.placeholder = field.is_required ? "必填" : "（留空表示清空）";
    wrapper.appendChild(input);
  } else if (field.type === "date") {
    const input = document.createElement("input");
    input.className = "input";
    input.id = id;
    input.type = "date";
    input.value = typeof cur === "string" ? cur : "";
    input.placeholder = field.is_required ? "必填" : "（留空表示清空）";
    wrapper.appendChild(input);
  } else if (field.type === "enum_single") {
    const select = document.createElement("select");
    select.className = "select";
    select.id = id;
    const empty = document.createElement("option");
    empty.value = "";
    empty.textContent = field.is_required ? "请选择…" : "（清空）";
    select.appendChild(empty);
    for (const c of options.choices || []) {
      const opt = document.createElement("option");
      opt.value = c;
      opt.textContent = c;
      select.appendChild(opt);
    }
    if (typeof cur === "string") select.value = cur;
    wrapper.appendChild(select);
  } else if (field.type === "enum_multi") {
    const hidden = document.createElement("input");
    hidden.type = "hidden";
    hidden.id = id;
    const curArr = Array.isArray(cur) ? cur.map((x) => String(x)) : [];
    hidden.value = curArr.length ? JSON.stringify(curArr) : "";
    wrapper.appendChild(hidden);

    const choices = options.choices || [];
    const combo = createMultiCombo({
      options: choices.map((c) => ({ value: c, label: c })),
      selectedValues: curArr,
      placeholder: field.is_required ? "请选择…" : "（清空）",
      onChange: (arr) => {
        hidden.value = arr.length ? JSON.stringify(arr) : "";
      },
    });
    wrapper.appendChild(combo.root);
    hint.textContent = "多选：点击选择/取消（支持搜索）";
    wrapper.appendChild(hint);
  } else if (field.type === "image") {
    const existing = normalizeImageIds(cur);
    if (existing.length) {
      const thumbs = document.createElement("div");
      thumbs.className = "thumbs";
      for (const imgId of existing.slice(0, 8)) {
        const img = document.createElement("img");
        img.className = "img";
        img.src = `/api/v1/images/${encodeURIComponent(imgId)}`;
        img.alt = "image";
        img.loading = "lazy";
        thumbs.appendChild(img);
      }
      wrapper.appendChild(thumbs);

      const note = document.createElement("div");
      note.className = "thumb-note";
      note.textContent = existing.length > 8 ? `当前 ${existing.length} 张（仅预览前 8 张）` : `当前 ${existing.length} 张`;
      wrapper.appendChild(note);
    }

    const input = document.createElement("input");
    input.className = "input";
    input.id = id;
    input.type = "file";
    input.accept = "image/*";
    input.multiple = true;
    wrapper.appendChild(input);

    const row = document.createElement("div");
    row.style.display = "flex";
    row.style.gap = "14px";
    row.style.flexWrap = "wrap";
    row.style.marginTop = "8px";

    const clearLbl = document.createElement("label");
    clearLbl.className = "check";
    clearLbl.style.marginTop = "0";
    const clearCb = document.createElement("input");
    clearCb.type = "checkbox";
    clearCb.id = `${id}-clear`;
    clearLbl.appendChild(clearCb);
    const clearSp = document.createElement("span");
    clearSp.textContent = "清空";
    clearLbl.appendChild(clearSp);

    const replaceLbl = document.createElement("label");
    replaceLbl.className = "check";
    replaceLbl.style.marginTop = "0";
    const replaceCb = document.createElement("input");
    replaceCb.type = "checkbox";
    replaceCb.id = `${id}-replace`;
    replaceLbl.appendChild(replaceCb);
    const replaceSp = document.createElement("span");
    replaceSp.textContent = "替换现有（否则追加）";
    replaceLbl.appendChild(replaceSp);

    row.appendChild(clearLbl);
    row.appendChild(replaceLbl);
    wrapper.appendChild(row);

    hint.textContent = "不选择图片则保持不变；选择图片会上传并追加/替换";
    wrapper.appendChild(hint);
  } else if (field.type === "link") {
    const target = options.target_table_id || "";
    const multi = !!options.multi;
    const cache = target ? state.linkCache.get(target) : null;
    const candidates = cache?.records || [];
    const idToTitle = cache?.idToTitle || {};
    if (!target) {
      hint.textContent = "该关联字段缺少 target_table_id（请检查字段 options）";
      wrapper.appendChild(hint);
    } else if (!multi) {
      const curId = typeof cur === "string" ? cur : "";
      const select = document.createElement("select");
      select.className = "select";
      select.id = id;
      const empty = document.createElement("option");
      empty.value = "";
      empty.textContent = field.is_required ? "请选择关联记录…" : "（清空）";
      select.appendChild(empty);

      const hasCandidate = (id) => candidates.some((r) => r.id === id);
      if (curId && !hasCandidate(curId)) {
        const opt = document.createElement("option");
        opt.value = curId;
        opt.textContent = `${(idToTitle[curId] || curId).slice(0, 80)}（不在列表）`;
        select.appendChild(opt);
      }

      for (const r of candidates) {
        const opt = document.createElement("option");
        opt.value = r.id;
        const title = idToTitle[r.id] || r.id;
        opt.textContent = `${title} (${r.id.slice(0, 8)}…)`;
        select.appendChild(opt);
      }
      if (curId) select.value = curId;
      wrapper.appendChild(select);
      const tname = getTableById(target)?.name || target;
      hint.textContent = `目标表：${tname}`;
      wrapper.appendChild(hint);
    } else {
      const hidden = document.createElement("input");
      hidden.type = "hidden";
      hidden.id = id;
      const curArr = Array.isArray(cur) ? cur.map((x) => String(x)) : [];
      hidden.value = curArr.length ? JSON.stringify(curArr) : "";
      wrapper.appendChild(hidden);

      const optionMap = new Map();
      for (const r of candidates) {
        const title = idToTitle[r.id] || r.id;
        optionMap.set(r.id, { value: r.id, label: `${title} (${r.id.slice(0, 8)}…)` });
      }
      for (const rid of curArr) {
        if (!optionMap.has(rid)) optionMap.set(rid, { value: rid, label: `${rid.slice(0, 8)}…（不在列表）` });
      }

      const combo = createMultiCombo({
        options: [...optionMap.values()],
        selectedValues: curArr,
        placeholder: field.is_required ? "请选择关联记录…" : "（清空）",
        onChange: (arr) => {
          hidden.value = arr.length ? JSON.stringify(arr) : "";
        },
      });
      wrapper.appendChild(combo.root);
      const tname = getTableById(target)?.name || target;
      hint.textContent = `目标表：${tname}（多选）`;
      wrapper.appendChild(hint);
    }
  } else {
    const input = document.createElement("input");
    input.className = "input";
    input.id = id;
    input.placeholder = "暂不支持的字段类型";
    input.disabled = true;
    wrapper.appendChild(input);
  }

  container.appendChild(wrapper);
}

async function openEditRecordDialog(recordId) {
  if (!state.tableId) {
    showBanner("请先选择一个表。");
    return;
  }
  const record = state.records.find((r) => r.id === recordId) || null;
  if (!record) {
    showBanner("记录不存在，请刷新后重试。");
    return;
  }
  hideBanner();
  await refreshLinkCachesForCurrentTable();

  state.editingRecordId = recordId;
  state.editOriginalValues = JSON.parse(JSON.stringify(record.values || {}));

  qs("editSubtitle").textContent = `当前记录：${pickRecordTitle(record)}`;

  const container = qs("editFormFields");
  container.innerHTML = "";
  for (const f of state.fields) buildEditFieldRow(container, f, record);

  openDialog("editDialog");
}

function closeEditRecordDialog() {
  closeDialog("editDialog");
  state.editingRecordId = null;
  state.editOriginalValues = null;
  const container = qs("editFormFields");
  if (container) container.innerHTML = "";
}

async function submitEditRecordForm(e) {
  e.preventDefault();
  hideBanner();

  const recordId = state.editingRecordId;
  if (!recordId) return;

  const record = state.records.find((r) => r.id === recordId) || null;
  if (!record) {
    showBanner("记录不存在，请刷新后重试。");
    return;
  }

  const original = state.editOriginalValues || {};
  const patch = {};

  for (const f of state.fields) {
    const id = `ef-${f.id}`;
    const el = document.getElementById(id);
    const cur = original[f.id];
    const options = f.options || {};

    const requiredFail = () => {
      showBanner(`必填字段未填写：${f.name}`);
    };

    if (f.type === "image") {
      const clearCb = document.getElementById(`${id}-clear`);
      const replaceCb = document.getElementById(`${id}-replace`);
      const clear = !!clearCb?.checked;
      const replace = !!replaceCb?.checked;
      const files = el ? Array.from(el.files || []) : [];

      if (clear) {
        if (f.is_required) {
          requiredFail();
          return;
        }
        const origNorm = normalizeImageIds(cur);
        if (origNorm.length) patch[f.id] = null;
        continue;
      }

      if (!files.length) continue; // keep unchanged

      try {
        const uploaded = [];
        for (const file of files) {
          const img = await uploadImage(file);
          uploaded.push(img.id);
        }
        const base = replace ? [] : normalizeImageIds(cur);
        const next = base.concat(uploaded);
        if (!next.length) {
          if (f.is_required) {
            requiredFail();
            return;
          }
          patch[f.id] = null;
        } else {
          patch[f.id] = next;
        }
      } catch (err) {
        showBanner(`图片上传失败：${err.message}`);
        return;
      }
      continue;
    }

    if (f.type === "enum_multi" || (f.type === "link" && options.multi)) {
      const raw = el ? String(el.value || "").trim() : "";
      const arr = raw ? JSON.parse(raw) : [];
      if (!arr.length) {
        if (f.is_required) {
          requiredFail();
          return;
        }
      }

      const origArr = Array.isArray(cur) ? cur.map((x) => String(x)) : [];
      const nextArr = arr.map((x) => String(x));

      if (jsonStable(origArr) !== jsonStable(nextArr)) {
        patch[f.id] = nextArr.length ? nextArr : null;
      }
      continue;
    }

    if (!el) continue;

    if (f.type === "string") {
      const raw = el.value;
      if (isBlank(raw)) {
        if (f.is_required) {
          requiredFail();
          return;
        }
        if (cur !== undefined && cur !== null) patch[f.id] = null;
      } else if (cur !== raw) {
        patch[f.id] = raw;
      }
      continue;
    }

    if (f.type === "date") {
      const raw = String(el.value || "").trim();
      if (raw.length === 0) {
        if (f.is_required) {
          requiredFail();
          return;
        }
        if (cur !== undefined && cur !== null) patch[f.id] = null;
      } else if (cur !== raw) {
        patch[f.id] = raw;
      }
      continue;
    }

    if (f.type === "int") {
      const raw = String(el.value || "").trim();
      if (raw.length === 0) {
        if (f.is_required) {
          requiredFail();
          return;
        }
        if (cur !== undefined && cur !== null) patch[f.id] = null;
      } else {
        const v = Number.parseInt(raw, 10);
        if (Number.isNaN(v)) {
          showBanner(`字段 ${f.name} 需要整数。`);
          return;
        }
        if (typeof cur !== "number" || Math.trunc(cur) !== v) patch[f.id] = v;
      }
      continue;
    }

    if (f.type === "float") {
      const raw = String(el.value || "").trim();
      if (raw.length === 0) {
        if (f.is_required) {
          requiredFail();
          return;
        }
        if (cur !== undefined && cur !== null) patch[f.id] = null;
      } else {
        const v = Number.parseFloat(raw);
        if (Number.isNaN(v)) {
          showBanner(`字段 ${f.name} 需要数字。`);
          return;
        }
        if (typeof cur !== "number" || cur !== v) patch[f.id] = v;
      }
      continue;
    }

    if (f.type === "enum_single" || f.type === "link") {
      const raw = String(el.value || "");
      const next = raw.length ? raw : null;
      if (next === null) {
        if (f.is_required) {
          requiredFail();
          return;
        }
        if (cur !== undefined && cur !== null) patch[f.id] = null;
      } else if (cur !== next) {
        patch[f.id] = next;
      }
      continue;
    }
  }

  if (!Object.keys(patch).length) {
    showBanner("未检测到修改。");
    closeEditRecordDialog();
    return;
  }

  try {
    await apiJson("PATCH", `/api/v1/records/${recordId}`, { values: patch });
    closeEditRecordDialog();
    await loadTableData();
    showBanner("已保存。");
  } catch (err) {
    showBanner(err.message);
  }
}

async function submitCreateRecordForm(e) {
  e.preventDefault();
  hideBanner();
  if (!state.tableId) return;

  const values = {};

  for (const f of state.fields) {
    const id = `rf-${f.id}`;
    const el = document.getElementById(id);
    const options = f.options || {};

    if (f.type === "enum_multi") {
      const raw = el ? String(el.value || "").trim() : "";
      const selected = raw ? JSON.parse(raw) : [];
      if (!selected.length) {
        if (f.is_required) {
          showBanner(`必填字段未填写：${f.name}`);
          return;
        }
      } else {
        values[f.id] = selected;
      }
      continue;
    }

    if (f.type === "link" && options.multi) {
      const raw = el ? String(el.value || "").trim() : "";
      const checked = raw ? JSON.parse(raw) : [];
      if (!checked.length) {
        if (f.is_required) {
          showBanner(`必填字段未填写：${f.name}`);
          return;
        }
      } else {
        values[f.id] = checked;
      }
      continue;
    }

    if (!el) continue;

    if (f.type === "image") {
      const files = Array.from(el.files || []);
      if (!files.length) {
        if (f.is_required) {
          showBanner(`必填字段未填写：${f.name}`);
          return;
        }
        continue;
      }
      try {
        const ids = [];
        for (const file of files) {
          const img = await uploadImage(file);
          ids.push(img.id);
        }
        values[f.id] = ids;
      } catch (err) {
        showBanner(`图片上传失败：${err.message}`);
        return;
      }
      continue;
    }

    const raw = el.value;
    if (isBlank(raw)) {
      if (f.is_required) {
        showBanner(`必填字段未填写：${f.name}`);
        return;
      }
      continue;
    }

    if (f.type === "string") {
      values[f.id] = raw;
    } else if (f.type === "int") {
      const v = Number.parseInt(raw, 10);
      if (Number.isNaN(v)) {
        showBanner(`字段 ${f.name} 需要整数。`);
        return;
      }
      values[f.id] = v;
    } else if (f.type === "float") {
      const v = Number.parseFloat(raw);
      if (Number.isNaN(v)) {
        showBanner(`字段 ${f.name} 需要数字。`);
        return;
      }
      values[f.id] = v;
    } else if (f.type === "date") {
      values[f.id] = raw;
    } else if (f.type === "enum_single") {
      values[f.id] = raw;
    } else if (f.type === "link") {
      values[f.id] = raw;
    }
  }

  try {
    await apiJson("POST", `/api/v1/tables/${state.tableId}/records`, { values });
    closeDialog("recordDialog");
    await loadTableData();
  } catch (err) {
    showBanner(err.message);
  }
}

async function deleteRecord(recordId) {
  if (!confirm("确认删除这条记录吗？")) return;
  try {
    await apiJson("DELETE", `/api/v1/records/${recordId}`);
    await loadTableData();
  } catch (err) {
    showBanner(err.message);
  }
}

function parseFilenameFromContentDisposition(headerValue) {
  if (!headerValue) return null;
  const h = String(headerValue);
  const m1 = h.match(/filename\\*=UTF-8''([^;]+)/i);
  if (m1 && m1[1]) {
    try {
      return decodeURIComponent(m1[1]);
    } catch {
      return m1[1];
    }
  }
  const m2 = h.match(/filename=\"([^\"]+)\"/i);
  if (m2 && m2[1]) return m2[1];
  const m3 = h.match(/filename=([^;]+)/i);
  if (m3 && m3[1]) return m3[1].trim().replace(/^\"|\"$/g, "");
  return null;
}

async function exportCurrentTable(format0 = "csv") {
  if (!state.tableId) {
    showBanner("请先选择一个表。");
    return;
  }
  hideBanner();

  const format = String(format0 || "csv").trim();
  const url = `${API_BASE}/api/v1/tables/${encodeURIComponent(state.tableId)}/export?format=${encodeURIComponent(
    format
  )}`;
  const headers = state.apiToken ? { Authorization: `Bearer ${state.apiToken}` } : undefined;

  const actionsBtn = qs("tableActionsBtn");
  if (actionsBtn) actionsBtn.disabled = true;
  try {
    const res = await fetch(url, { method: "GET", headers });
    if (!res.ok) {
      const ct = res.headers.get("content-type") || "";
      let msg = `${res.status} ${res.statusText}`;
      if (ct.includes("application/json")) {
        const payload = await res.json().catch(() => null);
        msg = payload?.error?.message || msg;
      } else {
        const text = await res.text().catch(() => "");
        if (text && text.trim().length > 0) msg = text.trim();
      }
      throw new Error(msg);
    }

    const blob = await res.blob();
    const cd = res.headers.get("content-disposition") || "";
    let filename = parseFilenameFromContentDisposition(cd);
    if (!filename) filename = `mvt_export_${state.tableId.slice(0, 8)}_${format}.zip`;
    if (!filename.toLowerCase().endsWith(".zip")) filename += ".zip";

    const href = URL.createObjectURL(blob);
    const a = document.createElement("a");
    a.href = href;
    a.download = filename;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(href), 30_000);
  } finally {
    if (actionsBtn) actionsBtn.disabled = false;
  }
}

let currentImportXhr = null;
let currentImportReject = null;
let currentImportToken = null;
let importCancelRequested = false;
let currentImportRunId = 0;
let importRunSeq = 0;

function showImportOverlay(statusText, pct) {
  const ov = qs("importOverlay");
  const bar = qs("importBar");
  const status = qs("importStatus");
  ov.classList.remove("hidden");
  status.textContent = statusText || "上传中…";
  const p = Number.isFinite(pct) ? Math.max(0, Math.min(100, pct)) : 0;
  bar.style.width = `${p.toFixed(0)}%`;
}

function hideImportOverlay() {
  const ov = qs("importOverlay");
  ov.classList.add("hidden");
}

function setImportOverlay(statusText, pct) {
  const bar = qs("importBar");
  const status = qs("importStatus");
  status.textContent = statusText || "";
  if (pct === null) {
    bar.style.width = "100%";
    return;
  }
  const p = Number.isFinite(pct) ? Math.max(0, Math.min(100, pct)) : 0;
  bar.style.width = `${p.toFixed(0)}%`;
}

function generateImportToken() {
  try {
    if (typeof crypto !== "undefined") {
      if (typeof crypto.randomUUID === "function") return crypto.randomUUID();
      if (typeof crypto.getRandomValues === "function") {
        const bytes = new Uint8Array(16);
        crypto.getRandomValues(bytes);
        return [...bytes].map((b) => b.toString(16).padStart(2, "0")).join("");
      }
    }
  } catch {
  }
  return `${Date.now()}_${Math.random().toString(16).slice(2)}`;
}

function requestCancelImport() {
  importCancelRequested = true;

  const token = currentImportToken;
  if (token) {
    const headers = { "Content-Type": "application/json" };
    if (state.apiToken) headers.Authorization = `Bearer ${state.apiToken}`;
    fetch(`${API_BASE}/api/v1/imports/cancel`, {
      method: "POST",
      headers,
      body: JSON.stringify({ token }),
    }).catch(() => {});
  }

  if (currentImportXhr) {
    try {
      currentImportXhr.abort();
    } catch {
    }
  }
  if (typeof currentImportReject === "function") {
    try {
      currentImportReject(new Error("已取消导入"));
    } catch {
    }
  }

  // Always unblock UI immediately (server will best-effort stop too).
  hideImportOverlay();
  if (qs("tableActionsBtn")) qs("tableActionsBtn").disabled = false;
  if (qs("addRowBtn")) qs("addRowBtn").disabled = false;
  qs("importCancelBtn").disabled = true;
}

async function importFileToCurrentTable(file) {
  if (!state.tableId) {
    showBanner("请先选择一个表。");
    return;
  }
  if (!file) return;
  hideBanner();

  const fd = new FormData();
  fd.append("file", file, file.name || "import");

  const url = `${API_BASE}/api/v1/tables/${encodeURIComponent(state.tableId)}/import`;

  if (qs("tableActionsBtn")) qs("tableActionsBtn").disabled = true;
  if (qs("addRowBtn")) qs("addRowBtn").disabled = true;
  qs("importCancelBtn").disabled = false;
  showImportOverlay("上传中 0%", 0);

  importCancelRequested = false;
  currentImportToken = generateImportToken();

  const runId = ++importRunSeq;
  currentImportRunId = runId;

  try {
    const payload = await new Promise((resolve, reject) => {
      const xhr = new XMLHttpRequest();
      currentImportXhr = xhr;
      currentImportReject = reject;
      xhr.open("POST", url, true);
      if (state.apiToken) xhr.setRequestHeader("Authorization", `Bearer ${state.apiToken}`);
      if (currentImportToken) xhr.setRequestHeader("X-MVT-Import-Token", currentImportToken);

      if (importCancelRequested) {
        try {
          xhr.abort();
        } catch {
        }
        reject(new Error("已取消导入"));
        return;
      }

      xhr.upload.onprogress = (ev) => {
        if (currentImportRunId !== runId) return;
        if (ev.lengthComputable && ev.total > 0) {
          const pct = (ev.loaded / ev.total) * 100;
          setImportOverlay(`上传中 ${pct.toFixed(0)}%`, pct);
        } else {
          setImportOverlay("上传中…", null);
        }
      };

      xhr.upload.onload = () => {
        if (currentImportRunId !== runId) return;
        setImportOverlay("处理中…", 100);
      };

      xhr.onerror = () => {
        if (currentImportRunId !== runId) return;
        reject(new Error("网络错误：上传失败"));
      };
      xhr.onabort = () => {
        if (currentImportRunId !== runId) return;
        reject(new Error("已取消导入"));
      };

      xhr.onload = () => {
        if (currentImportRunId !== runId) return;
        const ct = xhr.getResponseHeader("content-type") || "";
        let body = xhr.responseText || "";
        let json = null;
        try {
          if (ct.includes("application/json")) json = JSON.parse(body || "null");
          else json = JSON.parse(body || "null");
        } catch {
          json = null;
        }

        if (xhr.status < 200 || xhr.status >= 300) {
          const msg = json?.error?.message || `${xhr.status} ${xhr.statusText || "Error"}`;
          reject(new Error(msg));
          return;
        }
        resolve(json || {});
      };

      xhr.send(fd);
    });

	    const imported = payload?.imported ?? 0;
	    showBanner(`导入完成：已创建 ${imported} 条记录`);

	    // Import is done; hide progress UI immediately, table refresh can happen in background.
	    hideImportOverlay();
	    qs("importCancelBtn").disabled = true;

	    state.pageOffset = 0;
	    await loadTableData();
	  } finally {
    if (currentImportRunId === runId) currentImportRunId = 0;
    currentImportXhr = null;
    currentImportReject = null;
    currentImportToken = null;
    hideImportOverlay();
    if (qs("tableActionsBtn")) qs("tableActionsBtn").disabled = false;
    if (qs("addRowBtn")) qs("addRowBtn").disabled = false;
    qs("importCancelBtn").disabled = true;
	  }
	}

async function truncateCurrentTable() {
  if (!state.tableId) {
    showBanner("请先选择一个表。");
    return;
  }
  const ok = await openConfirmDialog({
    title: "清空表",
    message: "确认清空当前表的所有记录吗？此操作不可恢复。",
    okText: "清空",
    danger: true,
  });
  if (!ok) return;
  hideBanner();
  try {
    const out = await apiJson("POST", `/api/v1/tables/${state.tableId}/truncate`, {});
    state.pageOffset = 0;
    await loadTableData();
    showBanner(`已清空：删除 ${out.deleted ?? 0} 条记录`);
  } catch (e) {
    showBanner(e.message);
  }
}

async function refreshAll() {
  hideBanner();
  await loadDocuments();
  await loadTables();
  await loadTableData();
}

function wireUi() {
  hideImportOverlay();
  qs("importCancelBtn").disabled = true;
  qs("pager").classList.add("hidden");
  qs("pageSize").value = String(state.pageLimit || 50);

  // Prompt / Confirm dialogs
  qs("promptCancelBtn").addEventListener("click", () => closePromptDialog(null));
  qs("promptForm").addEventListener("submit", (e) => {
    e.preventDefault();
    closePromptDialog(qs("promptInput").value);
  });
  qs("promptDialog").addEventListener("cancel", (e) => {
    e.preventDefault();
    closePromptDialog(null);
  });
  qs("confirmCancelBtn").addEventListener("click", () => closeConfirmDialog(false));
  qs("confirmForm").addEventListener("submit", (e) => {
    e.preventDefault();
    closeConfirmDialog(true);
  });
  qs("confirmDialog").addEventListener("cancel", (e) => {
    e.preventDefault();
    closeConfirmDialog(false);
  });

  qs("docSelect").addEventListener("change", (e) => selectDocument(e.target.value));

  const safe = (fn) => () => fn().catch((e) => showBanner(e.message));

  qs("docActionsBtn").addEventListener("click", (ev) => {
    const btn = ev.currentTarget;
    if (!(btn instanceof HTMLElement)) return;
    openMenu(btn, [
      { label: "新建文档", onClick: safe(createDocument) },
      { label: "重命名当前文档", disabled: !state.documentId, onClick: safe(renameCurrentDocument) },
      { type: "separator" },
      { label: "删除当前文档", danger: true, disabled: !state.documentId, onClick: safe(deleteCurrentDocument) },
    ]);
  });

  qs("newTableBtn").addEventListener("click", safe(createTable));
  qs("refreshBtn").addEventListener("click", () => refreshAll().catch((e) => showBanner(e.message)));
  qs("importCancelBtn").addEventListener("click", () => requestCancelImport());

  qs("tableActionsBtn").addEventListener("click", (ev) => {
    const btn = ev.currentTarget;
    if (!(btn instanceof HTMLElement)) return;
    const disabled = !state.tableId;
    openMenu(btn, [
      { label: "字段管理", disabled, onClick: safe(openManageFieldsDialog) },
      { type: "separator" },
      {
        label: "导入…",
        disabled,
        onClick: () => {
          if (!state.tableId) return;
          qs("importFile").click();
        },
      },
      { label: "导出 CSV（zip + 图片）", disabled, onClick: safe(() => exportCurrentTable("csv")) },
      { label: "导出 Excel（zip + 图片）", disabled, onClick: safe(() => exportCurrentTable("excel")) },
      { type: "separator" },
      { label: "重新加载", disabled, onClick: safe(loadTableData) },
      { label: "清空表", danger: true, disabled, onClick: safe(truncateCurrentTable) },
    ]);
  });

  qs("tableList").addEventListener("click", (ev) => {
    const menuBtn = ev.target.closest('button[data-action="table-menu"]');
    if (menuBtn) {
      const tid = menuBtn.dataset.tableId;
      if (!tid) return;
      ev.preventDefault();
      ev.stopPropagation();
      openMenu(menuBtn, [
        { label: "重命名表", onClick: safe(() => renameTableById(tid)) },
        { label: "删除表", danger: true, onClick: safe(() => deleteTableById(tid)) },
      ]);
      return;
    }

    const item = ev.target.closest(".table-item");
    if (!item) return;
    const tid = item.dataset.tableId;
    if (!tid) return;
    selectTable(tid).catch((e) => showBanner(e.message));
  });

  qs("fieldsAddBtn").addEventListener("click", () => {
    state.returnToFieldsDialog = true;
    closeDialog("fieldsDialog");
    openCreateFieldDialog().catch((e) => showBanner(e.message));
  });
  qs("fieldsSearch").addEventListener("input", () => renderFieldsManageList());
  qs("fieldsCloseBtn").addEventListener("click", () => closeDialog("fieldsDialog"));
  qs("fieldsList").addEventListener("click", (ev) => {
    const btn = ev.target.closest("button[data-action]");
    if (!btn) return;
    if (btn.dataset.action === "delete-field") {
      const fid = btn.dataset.fieldId;
      if (fid) deleteField(fid);
      return;
    }
    if (btn.dataset.action === "edit-field") {
      const fid = btn.dataset.fieldId;
      if (!fid) return;
      closeDialog("fieldsDialog");
      openEditFieldDialog(fid, { returnToManage: true }).catch((e) => showBanner(e.message));
    }
  });

  qs("prevPageBtn").addEventListener("click", () => {
    if (!state.tableId) return;
    state.pageOffset = Math.max(0, (state.pageOffset || 0) - (state.pageLimit || 50));
    loadTableData().catch((e) => showBanner(e.message));
  });
  qs("nextPageBtn").addEventListener("click", () => {
    if (!state.tableId) return;
    state.pageOffset = Math.max(0, (state.pageOffset || 0) + (state.pageLimit || 50));
    loadTableData().catch((e) => showBanner(e.message));
  });
  qs("pageSize").addEventListener("change", () => {
    const v = Number.parseInt(String(qs("pageSize").value || "50"), 10) || 50;
    state.pageLimit = Math.max(1, Math.min(200, v));
    state.pageOffset = 0;
    loadTableData().catch((e) => showBanner(e.message));
  });

  qs("addRowBtn").addEventListener("click", () => openCreateRecordDialog().catch((e) => showBanner(e.message)));
  qs("importFile").addEventListener("change", async () => {
    const input = qs("importFile");
    const file = input.files && input.files[0] ? input.files[0] : null;
    input.value = "";
    if (!file) return;
    try {
      await importFileToCurrentTable(file);
    } catch (e) {
      showBanner(e.message);
    }
  });

  qs("viewGridBtn").addEventListener("click", () => setViewMode("grid"));
  qs("viewGalleryBtn").addEventListener("click", () => setViewMode("gallery"));

  qs("loginBtn").addEventListener("click", () => loginFromTopbar().catch((e) => showBanner(e.message)));
  qs("logoutBtn").addEventListener("click", () => logoutFromTopbar().catch((e) => showBanner(e.message)));
  for (const id of ["loginUsername", "loginPassword"]) {
    qs(id).addEventListener("keydown", (ev) => {
      if (ev.key === "Enter") loginFromTopbar().catch((e) => showBanner(e.message));
    });
  }

  qs("fieldCancelBtn").addEventListener("click", () => {
    closeDialog("fieldDialog");
    const back = state.returnToFieldsDialog;
    state.returnToFieldsDialog = false;
    if (back) openManageFieldsDialog().catch((e) => showBanner(e.message));
  });
  qs("fieldType").addEventListener("change", syncFieldDialogVisibility);
  qs("fieldForm").addEventListener("submit", submitCreateFieldForm);

  qs("fieldEditCancelBtn").addEventListener("click", () => closeEditFieldDialog().catch((e) => showBanner(e.message)));
  qs("editFieldType").addEventListener("change", syncEditFieldDialogVisibility);
  qs("fieldEditForm").addEventListener("submit", submitEditFieldForm);

  qs("recordCancelBtn").addEventListener("click", () => closeDialog("recordDialog"));
  qs("recordForm").addEventListener("submit", submitCreateRecordForm);

  qs("editCancelBtn").addEventListener("click", () => closeEditRecordDialog());
  qs("editForm").addEventListener("submit", submitEditRecordForm);

  qs("tableView").addEventListener("click", (ev) => {
    const btn = ev.target.closest("button[data-action]");
    if (btn) {
      if (btn.dataset.action === "freeze-col") {
        const fid = btn.dataset.fieldId;
        if (fid) toggleFrozenColumn(fid);
        return;
      }
      const rid = btn.dataset.recordId;
      if (btn.dataset.action === "delete-record") {
        if (rid) deleteRecord(rid);
        return;
      }
      if (btn.dataset.action === "edit-record") {
        if (rid) openEditRecordDialog(rid).catch((e) => showBanner(e.message));
        return;
      }
    }
  });

  qs("tableView").addEventListener("mousedown", (ev) => {
    const handle = ev.target.closest(".col-resizer");
    if (!handle) return;
    const fid = handle.dataset.fieldId;
    if (!fid) return;
    ev.preventDefault();
    ev.stopPropagation();
    startColumnResize(fid, ev);
  });

  qs("tableView").addEventListener("dblclick", (ev) => {
    const handle = ev.target.closest(".col-resizer");
    if (!handle) return;
    const fid = handle.dataset.fieldId;
    if (!fid || !state.tableId) return;
    ev.preventDefault();
    ev.stopPropagation();
    clearColWidth(state.tableId, fid);
    renderTableView();
  });
}

async function boot() {
  wireUi();
  initViewModeFromStorage();
  initAuthTokenFromStorage();
  renderAuth();

  try {
    await apiJson("GET", "/api/v1/health");
  } catch (e) {
    showBanner(`后端不可用：${e.message}（请先启动 server，或用 Docker Compose）`);
    return;
  }

  const ok = await tryRestoreSession();
  renderAuth();
  if (!ok) {
    setTableTitle("请先登录", "登录后可查看自己的文档/表/记录");
    renderDocuments();
    renderTables();
    renderTableView();
    await hintBootstrapIfNeeded();
    return;
  }

  await refreshAll();
  if (!state.documents.length) {
    setTableTitle("暂无数据", "点击右上角「文档 ▾」→「新建文档」开始使用");
    renderTables();
    renderTableView();
  }
}

boot().catch((e) => showBanner(e.message));
