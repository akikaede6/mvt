const API_BASE = "";

const STORAGE_KEYS = {
  apiToken: "mvt:apiToken",
};

const state = {
  apiToken: null,
  me: null,
  users: [],
  bootstrapNeeded: false,
};

function qs(id) {
  return document.getElementById(id);
}

function isBlank(s) {
  return s === null || s === undefined || String(s).trim().length === 0;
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

function escapeHtml(s) {
  return String(s)
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;")
    .replaceAll('"', "&quot;")
    .replaceAll("'", "&#039;");
}

function initAuthTokenFromStorage() {
  const t = localStorage.getItem(STORAGE_KEYS.apiToken);
  state.apiToken = t && t.trim().length > 0 ? t.trim() : null;
  if (state.apiToken) {
    document.cookie = `mvt_token=${state.apiToken}; Path=/; Max-Age=604800; SameSite=Lax`;
  }
}

function setAuthToken(token) {
  const t = token && token.trim().length > 0 ? token.trim() : "";
  if (t.length > 0) {
    state.apiToken = t;
    localStorage.setItem(STORAGE_KEYS.apiToken, t);
    document.cookie = `mvt_token=${t}; Path=/; Max-Age=604800; SameSite=Lax`;
  } else {
    state.apiToken = null;
    localStorage.removeItem(STORAGE_KEYS.apiToken);
    document.cookie = `mvt_token=; Path=/; Max-Age=0; SameSite=Lax`;
  }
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

function render() {
  const loggedIn = !!state.me && !!state.apiToken;
  const isAdmin = !!state.me?.is_admin;

  qs("bootstrapPanel").classList.toggle("hidden", loggedIn || !state.bootstrapNeeded);
  qs("loginPanel").classList.toggle("hidden", loggedIn || state.bootstrapNeeded);
  qs("forbiddenPanel").classList.toggle("hidden", !loggedIn || isAdmin);
  qs("adminPanel").classList.toggle("hidden", !loggedIn || !isAdmin);

  qs("adminLogoutBtn").classList.toggle("hidden", !loggedIn);
  qs("adminMeLabel").textContent = loggedIn ? `${state.me.username}${isAdmin ? "（管理员）" : ""}` : "";
}

async function loadBootstrapNeeded() {
  const out = await apiJson("GET", "/api/v1/auth/bootstrap_needed");
  state.bootstrapNeeded = !!out.needed;
}

async function tryLoadMe() {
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

async function doBootstrap() {
  hideBanner();
  const username = qs("bootstrapUsername").value.trim();
  const display_name = qs("bootstrapDisplayName").value.trim();
  const password = qs("bootstrapPassword").value;
  if (isBlank(username) || isBlank(password)) {
    showBanner("请输入 username 和 password");
    return;
  }
  const out = await apiJson("POST", "/api/v1/auth/bootstrap", { username, display_name, password });
  setAuthToken(out.token);
  state.me = out.user;
  state.bootstrapNeeded = false;
  await refresh();
}

async function doLogin() {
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
  await refresh();
}

async function doLogout() {
  hideBanner();
  try {
    await apiJson("POST", "/api/v1/auth/logout", {});
  } catch {
    // ignore
  }
  setAuthToken("");
  state.me = null;
  state.users = [];
  await refresh();
}

async function loadUsers() {
  const out = await apiJson("GET", "/api/v1/admin/users");
  state.users = out.items || [];
  renderUsers();
}

function renderUsers() {
  const root = qs("usersList");
  root.innerHTML = "";
  if (!state.users.length) {
    root.innerHTML = `<div class="empty">暂无用户。</div>`;
    return;
  }

  for (const u of state.users) {
    const item = document.createElement("div");
    item.className = "user-item";
    const dn = u.display_name && u.display_name.length > 0 ? ` (${u.display_name})` : "";
    const badge = u.is_admin ? `<span class="chip">admin</span>` : "";
    item.innerHTML = `
      <div class="user-main">
        <div class="user-name">${escapeHtml(u.username)}${escapeHtml(dn)} ${badge}</div>
        <div class="user-sub">${escapeHtml(u.id)}</div>
      </div>
      <div class="user-actions">
        <button class="btn" data-action="toggle-admin" data-user-id="${escapeHtml(u.id)}">${
          u.is_admin ? "取消管理员" : "设为管理员"
        }</button>
        <button class="btn" data-action="rename" data-user-id="${escapeHtml(u.id)}">修改昵称</button>
        <button class="btn" data-action="reset-pw" data-user-id="${escapeHtml(u.id)}">重置密码</button>
        <button class="btn btn-danger" data-action="delete" data-user-id="${escapeHtml(u.id)}">删除</button>
      </div>
    `;
    root.appendChild(item);
  }
}

async function createUser() {
  hideBanner();
  const username = qs("newUsername").value.trim();
  const display_name = qs("newDisplayName").value.trim();
  const password = qs("newPassword").value;
  const is_admin = !!qs("newIsAdmin").checked;
  if (isBlank(username) || isBlank(password)) {
    showBanner("username 和 password 为必填");
    return;
  }
  await apiJson("POST", "/api/v1/admin/users", { username, display_name, password, is_admin });
  qs("newUsername").value = "";
  qs("newDisplayName").value = "";
  qs("newPassword").value = "";
  qs("newIsAdmin").checked = false;
  await loadUsers();
}

async function patchUser(userId, patch) {
  await apiJson("PATCH", `/api/v1/admin/users/${userId}`, patch);
  await loadUsers();
}

async function deleteUser(userId) {
  if (!confirm("确认删除该用户吗？")) return;
  await apiJson("DELETE", `/api/v1/admin/users/${userId}`);
  await loadUsers();
}

async function refresh() {
  await loadBootstrapNeeded();
  await tryLoadMe();
  render();
  if (state.me?.is_admin) {
    await loadUsers();
  }
}

function wireUi() {
  qs("bootstrapBtn").addEventListener("click", () => doBootstrap().catch((e) => showBanner(e.message)));
  qs("loginBtn").addEventListener("click", () => doLogin().catch((e) => showBanner(e.message)));
  qs("adminLogoutBtn").addEventListener("click", () => doLogout().catch((e) => showBanner(e.message)));
  qs("createUserBtn").addEventListener("click", () => createUser().catch((e) => showBanner(e.message)));

  qs("usersList").addEventListener("click", (ev) => {
    const btn = ev.target.closest("button[data-action]");
    if (!btn) return;
    const userId = btn.dataset.userId;
    if (!userId) return;
    const action = btn.dataset.action;

    const user = state.users.find((x) => x.id === userId);
    if (!user) return;

    if (action === "toggle-admin") {
      patchUser(userId, { is_admin: !user.is_admin }).catch((e) => showBanner(e.message));
    } else if (action === "rename") {
      const dn = prompt("新的 display_name：", user.display_name || "");
      if (dn === null) return;
      patchUser(userId, { display_name: dn }).catch((e) => showBanner(e.message));
    } else if (action === "reset-pw") {
      const pw = prompt("新的密码：");
      if (pw === null) return;
      if (pw.trim().length === 0) {
        showBanner("密码不能为空");
        return;
      }
      patchUser(userId, { password: pw }).catch((e) => showBanner(e.message));
    } else if (action === "delete") {
      deleteUser(userId).catch((e) => showBanner(e.message));
    }
  });
}

async function boot() {
  wireUi();
  initAuthTokenFromStorage();

  try {
    await apiJson("GET", "/api/v1/health");
  } catch (e) {
    showBanner(`后端不可用：${e.message}（请先启动 server，或用 Docker Compose）`);
    return;
  }

  await refresh();
}

boot().catch((e) => showBanner(e.message));
