import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const webDir = path.resolve(__dirname, "../web");

const apiSrc = fs.readFileSync(path.join(webDir, "api.js"), "utf8");
const projectionSrc = fs.readFileSync(path.join(webDir, "projection.js"), "utf8");
const viewsSrc = fs.readFileSync(path.join(webDir, "views.js"), "utf8");
const appSrc = fs.readFileSync(path.join(webDir, "app.js"), "utf8");

function createFakeEnv(fetchImpl, opts = {}) {
  const byId = new Map();

  class FakeClassList {
    constructor(el) {
      this.el = el;
      this.set = new Set();
    }
    syncFromString(str) {
      this.set = new Set((str || "").split(/\s+/).filter(Boolean));
    }
    _commit() {
      this.el._className = Array.from(this.set).join(" ");
    }
    add(...names) {
      for (const n of names) if (n) this.set.add(n);
      this._commit();
    }
    remove(...names) {
      for (const n of names) this.set.delete(n);
      this._commit();
    }
    toggle(name, force) {
      if (force === undefined) {
        if (this.set.has(name)) this.set.delete(name);
        else this.set.add(name);
      } else if (force) {
        this.set.add(name);
      } else {
        this.set.delete(name);
      }
      this._commit();
    }
    contains(name) {
      return this.set.has(name);
    }
  }

  class FakeNode {
    constructor(tagName = "#text") {
      this.tagName = tagName.toLowerCase();
      this.children = [];
      this.parentElement = null;
      this.listeners = new Map();
      this.attributes = new Map();
      this.dataset = {};
      this._className = "";
      this.classList = new FakeClassList(this);
      this._textContent = "";
      this.hidden = false;
      this.disabled = false;
      this.value = "";
      this.checked = false;
      this.title = "";
      this.open = false;
      this.files = [];
      this.isConnected = false;
    }
    get className() {
      return this._className;
    }
    set className(val) {
      this._className = String(val || "");
      this.classList.syncFromString(this._className);
    }
    get textContent() {
      if (this.tagName === "#text") return this._textContent;
      if (this.children.length === 0) return this._textContent;
      return this.children.map((c) => c.textContent).join("");
    }
    set textContent(val) {
      this.children = [];
      this._textContent = val === null || val === undefined ? "" : String(val);
    }
    get innerHTML() {
      return this.children.map((c) => c.textContent).join("");
    }
    set innerHTML(val) {
      this.children = [];
      this._textContent = val ? String(val) : "";
    }
    get rows() {
      return this.children.filter((c) => c.tagName === "tr");
    }
    get cells() {
      return this.children.filter((c) => c.tagName === "td" || c.tagName === "th");
    }
    get cellIndex() {
      if (!this.parentElement) return -1;
      return this.parentElement.cells.indexOf(this);
    }
    _propagateConnected(state) {
      this.isConnected = state;
      for (const ch of this.children) ch._propagateConnected(state);
    }
    appendChild(child) {
      if (child.parentElement) child.parentElement.removeChild(child);
      child.parentElement = this;
      this.children.push(child);
      child._propagateConnected(this.isConnected);
      return child;
    }
    removeChild(child) {
      const idx = this.children.indexOf(child);
      if (idx >= 0) {
        this.children.splice(idx, 1);
        child.parentElement = null;
        child._propagateConnected(false);
      }
      return child;
    }
    remove() {
      if (this.parentElement) this.parentElement.removeChild(this);
    }
    replaceChildren(...nodes) {
      for (const ch of this.children) {
        ch.parentElement = null;
        ch._propagateConnected(false);
      }
      this.children = [];
      this._textContent = "";
      for (const n of nodes) {
        if (n === null || n === undefined) continue;
        this.appendChild(typeof n === "string" ? doc.createTextNode(n) : n);
      }
    }
    setAttribute(k, v) {
      this.attributes.set(k, String(v));
      if (k === "id") byId.set(String(v), this);
      if (k === "value") this.value = String(v);
    }
    getAttribute(k) {
      return this.attributes.get(k) ?? null;
    }
    addEventListener(type, fn) {
      if (!this.listeners.has(type)) this.listeners.set(type, []);
      this.listeners.get(type).push(fn);
    }
    removeEventListener(type, fn) {
      const arr = this.listeners.get(type);
      if (!arr) return;
      const idx = arr.indexOf(fn);
      if (idx >= 0) arr.splice(idx, 1);
    }
    dispatch(type, ev = {}) {
      const event = {
        type,
        target: ev.target || this,
        preventDefault() {},
        stopPropagation() {},
        ...ev,
      };
      for (const fn of this.listeners.get(type) || []) {
        fn(event);
      }
      return event;
    }
    click() {
      return this.dispatch("click");
    }
    showModal() {
      this.open = true;
    }
    close() {
      this.open = false;
    }
    contains(other) {
      if (other === this) return true;
      return this.children.some((c) => c.contains(other));
    }
    closest(selector) {
      let cur = this;
      while (cur) {
        if (cur.tagName === selector.toLowerCase()) return cur;
        cur = cur.parentElement;
      }
      return null;
    }
    querySelectorAll(selector) {
      const out = [];
      const walk = (node) => {
        if (selector.startsWith(".")) {
          if (node.classList.contains(selector.slice(1))) out.push(node);
        } else if (node.tagName === selector.toLowerCase()) {
          out.push(node);
        }
        for (const ch of node.children) walk(ch);
      };
      walk(this);
      return out;
    }
  }

  const root = new FakeNode("body");
  root._propagateConnected(true);

  const doc = {
    body: root,
    createElement(tag) {
      return new FakeNode(tag);
    },
    createElementNS(_ns, tag) {
      return new FakeNode(tag);
    },
    createTextNode(text) {
      const n = new FakeNode("#text");
      n._textContent = String(text);
      return n;
    },
    getElementById(id) {
      return byId.get(id) || null;
    },
    querySelectorAll(selector) {
      return root.querySelectorAll(selector);
    },
  };

  function makeEl(tag, id, extra = {}) {
    const node = doc.createElement(tag);
    node.setAttribute("id", id);
    if (extra.className) node.className = extra.className;
    if (extra.dataset) node.dataset = { ...extra.dataset };
    root.appendChild(node);
    return node;
  }

  // Build required DOM nodes expected by app.js
  makeEl("span", "conn-badge");
  makeEl("span", "conn-text");
  makeEl("div", "os-identity-row");
  makeEl("span", "os-identity-badge");
  makeEl("span", "os-identity-text");
  makeEl("form", "upstream-form");
  makeEl("input", "upstream-input");
  makeEl("span", "adapter-mode");
  makeEl("small", "workbench-version");
  makeEl("button", "verify-btn");
  makeEl("button", "refresh-btn");
  makeEl("ul", "spaces-list");
  makeEl("button", "export-bundle-btn");
  makeEl("label", "import-bundle-label");
  makeEl("input", "import-bundle-input");
  makeEl("input", "ingest-proposal-input");
  makeEl("button", "open-ingest-tab-btn");
  makeEl("span", "ingest-count");
  makeEl("span", "active-space-label");
  makeEl("span", "active-state-badge");
  makeEl("span", "historical-badge");
  makeEl("button", "back-to-head-btn");
  makeEl("code", "active-digest");
  makeEl("button", "copy-digest-btn");
  makeEl("div", "state-counters");
  makeEl("div", "constituents-bar");
  makeEl("div", "constituents-pills");
  for (const tab of ["network", "matrix", "descriptors", "trajectory", "compare", "ingest", "archive", "research"]) {
    const b = doc.createElement("button");
    b.className = "tab-btn";
    b.dataset.tab = tab;
    root.appendChild(b);
  }
  if (opts.withBenchSidebar) {
    makeEl("div", "workbench-shell", { className: "workbench-shell" });
    makeEl("section", "bench-nav-section");
    makeEl("div", "bench-nav-kicker");
    makeEl("nav", "bench-sidebar-nav");
    for (const stTab of ["network", "matrix", "descriptors", "trajectory", "compare"]) {
      const sb = doc.createElement("button");
      sb.className = "bench-side-btn struct-tab-btn";
      sb.dataset.structTab = stTab;
      root.appendChild(sb);
    }
  }
  makeEl("main", "main-stage");
  makeEl("section", "revision-bar");
  makeEl("div", "revision-pills");
  makeEl("div", "inspector-body");
  makeEl("button", "clear-selection-btn");
  makeEl("div", "notice");
  makeEl("dialog", "modal");
  makeEl("h3", "modal-title");
  makeEl("div", "modal-body");
  makeEl("button", "modal-close-btn");

  const windowObj = {
    addEventListener() {},
    removeEventListener() {},
  };

  const context = vm.createContext({
    window: windowObj,
    document: doc,
    fetch: fetchImpl,
    AbortController,
    URL: {
      createObjectURL: () => "blob:fake",
      revokeObjectURL: () => {},
    },
    Blob: class {
      constructor(parts) {
        this.parts = parts;
      }
    },
    navigator: {
      clipboard: { writeText: async () => {} },
    },
    setTimeout: () => 1,
    clearTimeout: () => {},
    TextEncoder,
    TextDecoder,
    console,
    Map,
    Set,
    Array,
    Object,
    Promise,
    JSON,
    Math,
    Error,
  });

  vm.runInContext(apiSrc, context);
  vm.runInContext(projectionSrc, context);
  vm.runInContext(viewsSrc, context);
  vm.runInContext(appSrc, context);

  return { doc, byId, windowObj };
}

function jsonResp(status, obj) {
  return {
    ok: status >= 200 && status < 300,
    status,
    async text() {
      return JSON.stringify(obj);
    },
  };
}

async function flushMicrotasks(rounds = 8) {
  for (let i = 0; i < rounds; i += 1) {
    await new Promise((r) => setImmediate(r));
  }
}

function makeSpaceState(spaceId, stateId, identities, relations = [], descriptors = []) {
  return {
    contract: "rrsk/0.1",
    ok: true,
    result: {
      space_id: spaceId,
      state_id: stateId,
      revision: 1,
      state_digest: "deadbeef".repeat(8),
      identities,
      descriptors,
      relations,
      correspondences: [],
      materialities: [],
      contexts: [],
      origins: {},
    },
  };
}

test("verifyStore handles HTTP 422 structured violations and renders modal", async () => {
  const spA = makeSpaceState("sp_a", "sp_a@r0", [{ id: "id_1", status: "active" }]);
  const fetchImpl = async (url) => {
    if (url === "/workbench/info") {
      return jsonResp(200, {
        ok: true,
        version: "0.1.0",
        mode: "read-only",
        allow_import: false,
        upstream_url: "http://127.0.0.1:8099",
      });
    }
    if (url === "/api/health") return jsonResp(200, { contract: "rrsk/0.1", ok: true });
    if (url === "/api/v0.1/spaces") {
      return jsonResp(200, { ok: true, result: { spaces: [{ space_id: "sp_a", head_state_id: "sp_a@r0", revisions: 1 }] } });
    }
    if (url === "/api/v0.1/spaces/sp_a") return jsonResp(200, spA);
    if (url === "/api/v0.1/spaces/sp_a/trajectory") return jsonResp(200, { ok: true, result: { trajectory: [] } });
    if (url === "/api/v0.1/verify") {
      return jsonResp(422, {
        contract: "rrsk/0.1",
        ok: false,
        store_format: "rrsk-store/0.2",
        digest_scheme: "rrsk-digest/0.2",
        invariants: {
          summary: { digest_chain: false },
          violations: [{ code: "DIGEST_MISMATCH", state_id: "sp_a@r0", message: "Digest adulterado" }],
        },
        replay: { deterministic_replay_ok: false, transitions_replayed: 1 },
      });
    }
    if (url === "/api/v0.1/migrations") return jsonResp(200, { ok: true, result: { migrations: [] } });
    throw new Error(`Unexpected fetch: ${url}`);
  };

  const { byId } = createFakeEnv(fetchImpl);
  await flushMicrotasks();

  byId.get("verify-btn").click();
  await flushMicrotasks();

  assert.equal(byId.get("modal").open, true);
  const modalText = byId.get("modal-body").textContent;
  assert.match(modalText, /Violações detectadas/);
  assert.match(modalText, /DIGEST_MISMATCH/);
  assert.match(modalText, /Digest adulterado/);
});

test("async race condition: delayed space A does not overwrite newer space B", async () => {
  let resolveA;
  const spADeferred = new Promise((res) => {
    resolveA = res;
  });
  const spB = makeSpaceState("sp_b", "sp_b@r0", [{ id: "id_b", status: "active" }]);
  const spA = makeSpaceState("sp_a", "sp_a@r0", [{ id: "id_a", status: "active" }]);

  let initialLoad = true;
  const fetchImpl = async (url) => {
    if (url === "/workbench/info") {
      return jsonResp(200, { ok: true, version: "0.1.0", mode: "read-only", allow_import: false, upstream_url: "http://127.0.0.1:8099" });
    }
    if (url === "/api/health") return jsonResp(200, { ok: true });
    if (url === "/api/v0.1/spaces") {
      return jsonResp(200, {
        ok: true,
        result: {
          spaces: [
            { space_id: "sp_a", head_state_id: "sp_a@r0", revisions: 1 },
            { space_id: "sp_b", head_state_id: "sp_b@r0", revisions: 1 },
          ],
        },
      });
    }
    if (url === "/api/v0.1/spaces/sp_a") {
      if (initialLoad) {
        initialLoad = false;
        return jsonResp(200, spA);
      }
      await spADeferred;
      return jsonResp(200, spA);
    }
    if (url === "/api/v0.1/spaces/sp_a/trajectory") return jsonResp(200, { ok: true, result: { trajectory: [] } });
    if (url === "/api/v0.1/spaces/sp_b") return jsonResp(200, spB);
    if (url === "/api/v0.1/spaces/sp_b/trajectory") return jsonResp(200, { ok: true, result: { trajectory: [] } });
    throw new Error(`Unexpected fetch: ${url}`);
  };

  const { byId } = createFakeEnv(fetchImpl);
  await flushMicrotasks();

  const spaceBtns = byId.get("spaces-list").querySelectorAll(".space-item-btn");
  assert.equal(spaceBtns.length, 2);

  // Click space A (slow), then immediately click space B (fast)
  spaceBtns[0].click();
  spaceBtns[1].click();
  await flushMicrotasks();
  assert.equal(byId.get("active-space-label").textContent, "sp_b");

  // Resolve slow space A response after B already won
  resolveA();
  await flushMicrotasks();
  assert.equal(byId.get("active-space-label").textContent, "sp_b");
});

test("search inputs in Network and Descriptors preserve exact DOM input instance on input event", async () => {
  const sp = makeSpaceState(
    "sp_a",
    "sp_a@r0",
    [
      { id: "id_1", status: "active" },
      { id: "id_2", status: "active" },
    ],
    [{ id: "rel_1", kind: "alimenta", source_id: "id_1", target_id: "id_2", status: "active" }],
    [
      { id: "desc_1", target_id: "id_1", dimension: "nome", value: "Nascente", status: "active" },
      { id: "desc_2", target_id: "id_2", dimension: "nome", value: "Riacho", status: "active" },
    ]
  );

  const fetchImpl = async (url) => {
    if (url === "/workbench/info") {
      return jsonResp(200, { ok: true, version: "0.1.0", mode: "read-only", allow_import: false, upstream_url: "http://127.0.0.1:8099" });
    }
    if (url === "/api/health") return jsonResp(200, { ok: true });
    if (url === "/api/v0.1/spaces") {
      return jsonResp(200, { ok: true, result: { spaces: [{ space_id: "sp_a", head_state_id: "sp_a@r0", revisions: 1 }] } });
    }
    if (url === "/api/v0.1/spaces/sp_a") return jsonResp(200, sp);
    if (url === "/api/v0.1/spaces/sp_a/trajectory") return jsonResp(200, { ok: true, result: { trajectory: [] } });
    throw new Error(`Unexpected fetch: ${url}`);
  };

  const { doc, byId } = createFakeEnv(fetchImpl);
  await flushMicrotasks();

  // Network view search
  const netInputBefore = byId.get("main-stage").querySelectorAll(".search-input")[0];
  netInputBefore.value = "Nascente";
  netInputBefore.dispatch("input");
  const netInputAfter = byId.get("main-stage").querySelectorAll(".search-input")[0];
  assert.strictEqual(netInputAfter, netInputBefore);

  // Switch to Descriptors tab
  const descTab = doc.querySelectorAll(".tab-btn").find((b) => b.dataset.tab === "descriptors");
  descTab.click();
  const descInputs = byId.get("main-stage").querySelectorAll(".search-input");
  const queryInputBefore = descInputs[2];
  queryInputBefore.value = "Riacho";
  queryInputBefore.dispatch("input");
  const queryInputAfter = byId.get("main-stage").querySelectorAll(".search-input")[2];
  assert.strictEqual(queryInputAfter, queryInputBefore);
  assert.equal(byId.get("main-stage").querySelectorAll("tbody")[0].rows.length, 1);
});

test("rejected upstream switch preserves active space and restores input URL", async () => {
  const sp = makeSpaceState("sp_a", "sp_a@r0", [{ id: "id_1", status: "active" }]);
  const fetchImpl = async (url, opts = {}) => {
    if (url === "/workbench/info") {
      return jsonResp(200, { ok: true, version: "0.1.0", mode: "read-only", allow_import: false, upstream_url: "http://127.0.0.1:8099" });
    }
    if (url === "/workbench/upstream" && opts.method === "POST") {
      return jsonResp(422, { ok: false, error: { code: "INCOMPATIBLE_UPSTREAM", message: "Incompatible" } });
    }
    if (url === "/api/health") return jsonResp(200, { ok: true });
    if (url === "/api/v0.1/spaces") {
      return jsonResp(200, { ok: true, result: { spaces: [{ space_id: "sp_a", head_state_id: "sp_a@r0", revisions: 1 }] } });
    }
    if (url === "/api/v0.1/spaces/sp_a") return jsonResp(200, sp);
    if (url === "/api/v0.1/spaces/sp_a/trajectory") return jsonResp(200, { ok: true, result: { trajectory: [] } });
    throw new Error(`Unexpected fetch: ${url}`);
  };

  const { byId } = createFakeEnv(fetchImpl);
  await flushMicrotasks();

  byId.get("upstream-input").value = "http://127.0.0.1:9999";
  byId.get("upstream-form").dispatch("submit");
  await flushMicrotasks();

  assert.equal(byId.get("active-space-label").textContent, "sp_a");
  assert.equal(byId.get("upstream-input").value, "http://127.0.0.1:8099");
  assert.match(byId.get("notice").textContent, /Falha ao trocar upstream/);
});

test("read-only disables import; read+import requires confirmation modal before POST import", async () => {
  let allowImport = false;
  let importPostCount = 0;
  const sp = makeSpaceState("sp_a", "sp_a@r0", [{ id: "id_1", status: "active" }]);
  const fetchImpl = async (url, opts = {}) => {
    if (url === "/workbench/info") {
      return jsonResp(200, {
        ok: true,
        version: "0.1.0",
        mode: allowImport ? "read+import" : "read-only",
        allow_import: allowImport,
        upstream_url: "http://127.0.0.1:8099",
      });
    }
    if (url === "/api/health") return jsonResp(200, { ok: true });
    if (url === "/api/v0.1/spaces") {
      return jsonResp(200, { ok: true, result: { spaces: [{ space_id: "sp_a", head_state_id: "sp_a@r0", revisions: 1 }] } });
    }
    if (url === "/api/v0.1/spaces/sp_a") return jsonResp(200, sp);
    if (url === "/api/v0.1/spaces/sp_a/trajectory") return jsonResp(200, { ok: true, result: { trajectory: [] } });
    if (url === "/api/v0.1/bundles/import" && opts.method === "POST") {
      importPostCount += 1;
      return jsonResp(200, { ok: true, result: { root_space_id: "sp_imp", applied_transitions: 3 } });
    }
    throw new Error(`Unexpected fetch: ${url}`);
  };

  const env1 = createFakeEnv(fetchImpl);
  await flushMicrotasks();
  assert.equal(env1.byId.get("import-bundle-input").disabled, true);
  assert.equal(env1.byId.get("import-bundle-label").classList.contains("disabled"), true);

  allowImport = true;
  const env2 = createFakeEnv(fetchImpl);
  await flushMicrotasks();
  assert.equal(env2.byId.get("import-bundle-input").disabled, false);

  const input = env2.byId.get("import-bundle-input");
  input.files = [
    {
      name: "sp_imp.bundle.json",
      async text() {
        return JSON.stringify({
          format: "rrsk-bundle/0.2",
          root_space_id: "sp_imp",
          spaces: { sp_imp: {} },
          transitions: [1, 2, 3],
        });
      },
    },
  ];
  input.dispatch("change");
  await flushMicrotasks();

  // Must open confirmation modal and NOT send POST yet
  assert.equal(env2.byId.get("modal").open, true);
  assert.equal(importPostCount, 0);
  assert.match(env2.byId.get("modal-body").textContent, /sp_imp/);

  const confirmBtn = env2.byId
    .get("modal-body")
    .querySelectorAll("button")
    .find((b) => b.textContent === "Confirmar importação");
  assert.ok(confirmBtn);
  confirmBtn.click();
  await flushMicrotasks();

  assert.equal(importPostCount, 1);
  assert.equal(env2.byId.get("modal").open, false);
});

test("matrix cell with 2 relations opens relation-group listing both in inspector", async () => {
  const sp = makeSpaceState(
    "sp_a",
    "sp_a@r0",
    [
      { id: "id_1", status: "active" },
      { id: "id_2", status: "active" },
    ],
    [
      { id: "rel_1", kind: "alimenta", source_id: "id_1", target_id: "id_2", status: "active" },
      { id: "rel_2", kind: "depende_de", source_id: "id_1", target_id: "id_2", status: "active" },
    ]
  );

  const fetchImpl = async (url) => {
    if (url === "/workbench/info") {
      return jsonResp(200, { ok: true, version: "0.1.0", mode: "read-only", allow_import: false, upstream_url: "http://127.0.0.1:8099" });
    }
    if (url === "/api/health") return jsonResp(200, { ok: true });
    if (url === "/api/v0.1/spaces") {
      return jsonResp(200, { ok: true, result: { spaces: [{ space_id: "sp_a", head_state_id: "sp_a@r0", revisions: 1 }] } });
    }
    if (url === "/api/v0.1/spaces/sp_a") return jsonResp(200, sp);
    if (url === "/api/v0.1/spaces/sp_a/trajectory") return jsonResp(200, { ok: true, result: { trajectory: [] } });
    throw new Error(`Unexpected fetch: ${url}`);
  };

  const { doc, byId } = createFakeEnv(fetchImpl);
  await flushMicrotasks();

  const matrixTab = doc.querySelectorAll(".tab-btn").find((b) => b.dataset.tab === "matrix");
  matrixTab.click();

  const activeCell = byId.get("main-stage").querySelectorAll(".matrix-cell-active")[0];
  assert.ok(activeCell);
  assert.equal(activeCell.textContent, "2");
  activeCell.click();

  const inspectorText = byId.get("inspector-body").textContent;
  assert.match(inspectorText, /rel_1: alimenta/);
  assert.match(inspectorText, /rel_2: depende_de/);
});

test("verifyStore also displays RRS-K load_store 422 INVARIANT_VIOLATION in modal", async () => {
  const spA = makeSpaceState("sp_a", "sp_a@r0", [{ id: "id_1", status: "active" }]);
  const fetchImpl = async (url) => {
    if (url === "/workbench/info") {
      return jsonResp(200, { ok: true, version: "0.1.0", mode: "read-only", allow_import: false, upstream_url: "http://127.0.0.1:8099" });
    }
    if (url === "/api/health") return jsonResp(200, { contract: "rrsk/0.1", ok: true });
    if (url === "/api/v0.1/spaces") {
      return jsonResp(200, { ok: true, result: { spaces: [{ space_id: "sp_a", head_state_id: "sp_a@r0", revisions: 1 }] } });
    }
    if (url === "/api/v0.1/spaces/sp_a") return jsonResp(200, spA);
    if (url === "/api/v0.1/spaces/sp_a/trajectory") return jsonResp(200, { ok: true, result: { trajectory: [] } });
    if (url === "/api/v0.1/verify") {
      return jsonResp(422, {
        contract: "rrsk/0.1",
        ok: false,
        op: "verify",
        error: { code: "INVARIANT_VIOLATION", detail: "", message: "State digest mismatch" },
      });
    }
    if (url === "/api/v0.1/migrations") return jsonResp(200, { ok: true, result: { migrations: [] } });
    throw new Error(`Unexpected fetch: ${url}`);
  };

  const { byId } = createFakeEnv(fetchImpl);
  await flushMicrotasks();

  byId.get("verify-btn").click();
  await flushMicrotasks();

  assert.equal(byId.get("modal").open, true);
  const modalText = byId.get("modal-body").textContent;
  assert.match(modalText, /Violações detectadas/);
  assert.match(modalText, /INVARIANT_VIOLATION/);
  assert.match(modalText, /State digest mismatch/);
});

test("ingest tab renders empty store, inspects proposal provenance with UTF-8 highlight, and authorizes incorporation", async () => {
  const fixtureRaw = fs.readFileSync(
    path.resolve(__dirname, "fixtures/rrsw-ingest-experimental-001.json"),
    "utf8"
  );
  const ops = JSON.parse(fixtureRaw);
  const mat = ops[1].params;
  const idAporte = ops[2].params;

  const stagedProposal = {
    proposal_id: "prop-test-001",
    filename: "rrsw-ingest-experimental-001.json",
    received_at: "2026-12-02T11:35:00Z",
    original_sha256: "9d84e30cb7ae0d509e2a9958bcc6ac0feb72144104aa759a7547f4506dbd0584",
    status: "staged",
    root_space_id: "rrsw_experimento_ingestao_001",
    operation_count: 12,
    conforming: true,
  };
  const analysis = {
    conforming: true,
    errors: [],
    warnings: [],
    operation_count: 12,
    root_space_id: "rrsw_experimento_ingestao_001",
    elaborators: ["ChatGPT"],
    pending_authorization_count: 12,
    materialities: [
      {
        op_index: 1,
        space_id: "rrsw_experimento_ingestao_001",
        id: mat.id,
        kind: mat.kind,
        locator: mat.locator,
        digest: mat.digest,
        digest_verified: true,
        text_utf8: mat.metadata.text_utf8,
        filename: mat.metadata.filename,
        source: mat.metadata.source,
        provenance: mat.provenance,
      },
    ],
    identities: [
      {
        op_index: 2,
        space_id: "rrsw_experimento_ingestao_001",
        id: idAporte.id,
        metadata: idAporte.metadata,
        provenance: {
          ...idAporte.provenance,
          evidence_quote: idAporte.provenance.metadata.evidence_quote,
          utf8_byte_start: 33,
          utf8_byte_end_exclusive: 95,
          quote_verified: true,
        },
      },
    ],
    descriptors: [],
    relations: [],
    contexts: [],
    correspondences: [],
    other_ops: [],
  };

  let incorporated = false;
  let incorporatePayload = null;
  const constitutedState = makeSpaceState("rrsw_experimento_ingestao_001", "rrsw_experimento_ingestao_001@r11", [
    { id: "id_aporte", status: "active" },
  ]);

  const fetchImpl = async (url, opts = {}) => {
    if (url === "/workbench/info") {
      return jsonResp(200, {
        ok: true,
        version: "0.1.0",
        mode: "read+ingest",
        allow_import: false,
        allow_ingest: true,
        ingest_ready: true,
        upstream_url: "http://127.0.0.1:8099",
      });
    }
    if (url === "/api/health") return jsonResp(200, { contract: "rrsk/0.1", ok: true });
    if (url === "/api/v0.1/spaces") {
      return jsonResp(200, {
        ok: true,
        result: {
          spaces: incorporated
            ? [{ space_id: "rrsw_experimento_ingestao_001", head_state_id: "rrsw_experimento_ingestao_001@r11", revisions: 12 }]
            : [],
        },
      });
    }
    if (url === "/workbench/ingest/proposals" && (!opts.method || opts.method === "GET")) {
      return jsonResp(200, {
        ok: true,
        proposals: [{ ...stagedProposal, status: incorporated ? "incorporated" : "staged" }],
      });
    }
    if (url === "/workbench/ingest/proposals" && opts.method === "POST") {
      return jsonResp(201, {
        ok: true,
        proposal: stagedProposal,
        analysis,
        raw_json_preserved: true,
      });
    }
    if (url === "/workbench/ingest/proposals/prop-test-001") {
      return jsonResp(200, {
        ok: true,
        proposal: { ...stagedProposal, status: incorporated ? "incorporated" : "staged" },
        analysis,
        original_json: fixtureRaw,
      });
    }
    if (url === "/workbench/ingest/proposals/prop-test-001/incorporate" && opts.method === "POST") {
      incorporatePayload = JSON.parse(opts.body);
      incorporated = true;
      return jsonResp(200, {
        ok: true,
        proposal_id: "prop-test-001",
        root_space_id: "rrsw_experimento_ingestao_001",
        head_state_id: "rrsw_experimento_ingestao_001@r11",
        applied_transitions: 12,
      });
    }
    if (url === "/api/v0.1/spaces/rrsw_experimento_ingestao_001") {
      return jsonResp(200, constitutedState);
    }
    if (url === "/api/v0.1/spaces/rrsw_experimento_ingestao_001/trajectory") {
      return jsonResp(200, { ok: true, result: { trajectory: [] } });
    }
    throw new Error(`Unexpected fetch: ${url}`);
  };

  const { byId } = createFakeEnv(fetchImpl);
  await flushMicrotasks();

  // Open ingest tab even with 0 spaces in store
  byId.get("open-ingest-tab-btn").click();
  await flushMicrotasks();

  const stageText = byId.get("main-stage").textContent;
  assert.match(stageText, /SHA-256 verificado/);
  assert.match(stageText, /id_aporte/);

  // Click proposed identity to inspect provenance and highlight quote in source text
  const resBtn = byId.get("main-stage").querySelectorAll(".ingest-res-btn")[0];
  assert.ok(resBtn);
  resBtn.click();

  assert.match(byId.get("inspector-body").textContent, /leitura_estruturada_chatgpt/);
  assert.match(byId.get("inspector-body").textContent, /\(pendente\)/);
  const marks = byId.get("main-stage").querySelectorAll("mark");
  assert.equal(marks.length, 1);
  assert.equal(marks[0].textContent, "Precisa haver uma ingestão ou aporte de conteudo de trabalho!");

  // Submit authorization form
  const form = byId.get("main-stage").querySelectorAll("form")[0];
  const inputs = form.querySelectorAll("input");
  inputs[0].value = "Pesquisador Teste";
  inputs[2].checked = true;
  form.dispatch("submit");
  await flushMicrotasks();

  assert.deepEqual(incorporatePayload, {
    authorized_by: "Pesquisador Teste",
    authorization_note: "",
    confirm: true,
  });
  assert.equal(byId.get("active-space-label").textContent, "rrsw_experimento_ingestao_001");
});

test("archive tab displays transcripts, reads UTF-8 bytes, and freezes a new analysis request", async () => {
  const txtA = "Relato Sintético A: Em 2018 a pastagem estava degradada.";
  const shaA = "a".repeat(64);
  let createdReqPayload = null;
  let requestsList = [];

  const fetchImpl = async (url, opts = {}) => {
    if (url === "/workbench/info") {
      return jsonResp(200, {
        ok: true,
        version: "0.1.0",
        mode: "read+ingest",
        allow_ingest: true,
        ingest_ready: true,
        upstream_url: "http://127.0.0.1:8099",
      });
    }
    if (url === "/api/health") return jsonResp(200, { contract: "rrsk/0.1", ok: true });
    if (url === "/api/v0.1/spaces") {
      return jsonResp(200, { ok: true, result: { spaces: [] } });
    }
    if (url === "/workbench/ingest/proposals") {
      return jsonResp(200, { ok: true, proposals: [] });
    }
    if (url === "/workbench/transcripts") {
      return jsonResp(200, {
        ok: true,
        transcripts: [
          {
            record_id: "tr-syn-a",
            space_id: "tr_tr-syn-a",
            state_id: "tr_tr-syn-a@r1",
            original_filename: "relato_sintetico_a.txt",
            sha256: shaA,
            size_bytes: Buffer.byteLength(txtA, "utf8"),
            registered_by: "Pesquisador UI",
            usage_authorization: "authorized_for_analysis",
            analysis_count: 0,
            analyses: [],
          },
        ],
        analyses: [],
      });
    }
    if (url === "/workbench/transcripts/tr-syn-a") {
      return jsonResp(200, {
        ok: true,
        transcript: {
          record_id: "tr-syn-a",
          space_id: "tr_tr-syn-a",
          state_id: "tr_tr-syn-a@r1",
          original_filename: "relato_sintetico_a.txt",
          sha256: shaA,
          size_bytes: Buffer.byteLength(txtA, "utf8"),
          registered_by: "Pesquisador UI",
          usage_authorization: "authorized_for_analysis",
        },
        text_utf8: txtA,
        linked_analyses: [],
      });
    }
    if (url === "/workbench/requests" && (!opts.method || opts.method === "GET")) {
      return jsonResp(200, { ok: true, requests: requestsList });
    }
    if (url === "/workbench/requests" && opts.method === "POST") {
      createdReqPayload = JSON.parse(opts.body);
      const reqObj = {
        request_id: "req-ui-001",
        mode: createdReqPayload.mode,
        status: "prepared",
        objective: createdReqPayload.objective,
        questions: createdReqPayload.questions,
        requested_by: createdReqPayload.requested_by,
        manifest_sha256: "b".repeat(64),
        sources: [{ record_id: "tr-syn-a", sha256: shaA, original_filename: "relato_sintetico_a.txt" }],
        prior_analyses: [],
      };
      requestsList = [reqObj];
      return jsonResp(201, { ok: true, request: reqObj });
    }
    if (url === "/workbench/requests/req-ui-001") {
      return jsonResp(200, { ok: true, request: requestsList[0], responses: [], manifest: {} });
    }
    throw new Error(`Unexpected fetch: ${url}`);
  };

  const { doc, byId } = createFakeEnv(fetchImpl);
  await flushMicrotasks();

  const archiveTab = doc.querySelectorAll(".tab-btn").find((b) => b.dataset.tab === "archive");
  archiveTab.click();
  await flushMicrotasks();

  assert.match(byId.get("main-stage").textContent, /relato_sintetico_a\.txt/);

  // Click "Analisar acervo" button to open composer modal
  const analyzeAllBtn = byId
    .get("main-stage")
    .querySelectorAll("button")
    .find((b) => b.textContent === "Analisar acervo");
  assert.ok(analyzeAllBtn);
  analyzeAllBtn.click();
  assert.equal(byId.get("modal").open, true);

  const freezeBtn = byId
    .get("modal-body")
    .querySelectorAll("button")
    .find((b) => b.textContent === "Congelar solicitação");
  assert.ok(freezeBtn);
  freezeBtn.click();
  await flushMicrotasks();

  assert.equal(createdReqPayload.mode, "collective");
  assert.deepEqual(createdReqPayload.record_ids, ["tr-syn-a"]);
  assert.match(byId.get("main-stage").textContent, /req-ui-001/);
});

test("research tab handles validation errors, authorization, investigation anchors, and follow-up request", async () => {
  const srcText = "Em 2018 a pastagem estava degradada e a água escorria rápido.";
  const quote = "pastagem estava degradada";
  const quoteStart = Buffer.from("Em 2018 a ").length;
  const quoteEnd = quoteStart + Buffer.from(quote).length;

  let incorporated = false;
  let incPayload = null;

  const reqObj = {
    request_id: "req-res-001",
    mode: "individual",
    status: "ready_for_review",
    objective: "Investigar degradação",
    questions: ["O que ocorreu em 2018?"],
    requested_by: "Pesquisador",
    manifest_sha256: "c".repeat(64),
    sources: [{ record_id: "tr-syn-a", sha256: "a".repeat(64), original_filename: "relato_a.txt" }],
    prior_analyses: [],
    history: [],
  };

  const respDetail = {
    response_id: "resp-res-001",
    request_id: "req-res-001",
    filename: "analise_a.json",
    original_sha256: "d".repeat(64),
    valid: true,
    status: "ready_for_review",
    validation: {
      valid: true,
      errors: [],
      warnings: [{ code: "PARTIAL_CONTEXT", path: "$", message: "Aviso experimental" }],
      resolved_analysis: {
        elaborator: { name: "SinteticoAgent", model: "ext" },
        coverage: [{ record_id: "tr-syn-a", status: "analyzed" }],
        assertions: [{ id: "a1", content: "Pastagem degradada em 2018", epistemic_class: "explicit_report" }],
        findings: [],
        open_questions: [],
        limitations: [],
      },
    },
  };

  const invPayload = {
    ok: true,
    space_id: "an_deadbeef01",
    state_id: "an_deadbeef01@r5",
    constituent_states: ["tr_tr-syn-a@r1"],
    primary_sources: [
      { record_id: "tr-syn-a", original_filename: "relato_a.txt", sha256: "a".repeat(64), text_utf8: srcText },
    ],
    assertions: [
      {
        id: "an_a1",
        local_id: "a1",
        kind: "observed_state",
        epistemic_class: "explicit_report",
        content: "Pastagem degradada em 2018",
        temporality: "2018",
        source_record_ids: ["tr-syn-a"],
        anchors: [
          {
            descriptor_id: "ev_1",
            record_id: "tr-syn-a",
            quote,
            utf8_byte_start: String(quoteStart),
            utf8_byte_end_exclusive: String(quoteEnd),
            occurrence: "1",
          },
        ],
      },
    ],
    findings: [],
    open_questions: [],
    limitations: [],
    divergences: [],
    convergences: [],
  };

  const fetchImpl = async (url, opts = {}) => {
    if (url === "/workbench/info") {
      return jsonResp(200, {
        ok: true,
        version: "0.1.0",
        mode: "read+ingest",
        allow_ingest: true,
        ingest_ready: true,
        upstream_url: "http://127.0.0.1:8099",
      });
    }
    if (url === "/api/health") return jsonResp(200, { contract: "rrsk/0.1", ok: true });
    if (url === "/api/v0.1/spaces") {
      return jsonResp(200, {
        ok: true,
        result: { spaces: incorporated ? [{ space_id: "an_deadbeef01", head_state_id: "an_deadbeef01@r5", revisions: 6 }] : [] },
      });
    }
    if (url === "/workbench/ingest/proposals") return jsonResp(200, { ok: true, proposals: [] });
    if (url === "/workbench/transcripts") {
      return jsonResp(200, {
        ok: true,
        transcripts: [{ record_id: "tr-syn-a", original_filename: "relato_a.txt", sha256: "a".repeat(64), usage_authorization: "authorized_for_analysis" }],
        analyses: incorporated ? [{ space_id: "an_deadbeef01", head_state_id: "an_deadbeef01@r5" }] : [],
      });
    }
    if (url === "/workbench/requests") {
      return jsonResp(200, { ok: true, requests: [{ ...reqObj, status: incorporated ? "incorporated" : "ready_for_review", incorporated_space_id: incorporated ? "an_deadbeef01" : "" }] });
    }
    if (url === "/workbench/requests/req-res-001") {
      return jsonResp(200, {
        ok: true,
        request: { ...reqObj, status: incorporated ? "incorporated" : "ready_for_review", incorporated_space_id: incorporated ? "an_deadbeef01" : "" },
        responses: [respDetail],
        manifest: {},
      });
    }
    if (url === "/workbench/requests/req-res-001/responses/resp-res-001/incorporate" && opts.method === "POST") {
      incPayload = JSON.parse(opts.body);
      incorporated = true;
      return jsonResp(200, {
        ok: true,
        incorporated_space_id: "an_deadbeef01",
        head_state_id: "an_deadbeef01@r5",
        applied_transitions: 6,
      });
    }
    if (url === "/workbench/investigate/an_deadbeef01") {
      return jsonResp(200, invPayload);
    }
    throw new Error(`Unexpected fetch: ${url}`);
  };

  const { doc, byId } = createFakeEnv(fetchImpl);
  await flushMicrotasks();

  const resTab = doc.querySelectorAll(".tab-btn").find((b) => b.dataset.tab === "research");
  resTab.click();
  await flushMicrotasks();

  assert.match(byId.get("main-stage").textContent, /resp-res-001/);
  assert.match(byId.get("main-stage").textContent, /PARTIAL_CONTEXT/);

  // Authorize & constitute
  const form = byId.get("main-stage").querySelectorAll("form")[0];
  const inputs = form.querySelectorAll("input");
  inputs[0].value = "Pesquisador Revisor";
  inputs[2].checked = true;
  form.dispatch("submit");
  await flushMicrotasks();

  assert.deepEqual(incPayload, {
    authorized_by: "Pesquisador Revisor",
    authorization_note: "",
    confirm: true,
  });
  assert.match(byId.get("main-stage").textContent, /an_deadbeef01/);
  assert.match(byId.get("main-stage").textContent, /Análise constituída/);
  assert.match(byId.get("inspector-body").textContent, /Inspeção investigativa/);

  // Navigate to Afirmações sub-tab, filter/inspect assertion, and locate UTF-8 evidence quote in inspector
  const assertionsTabBtn = byId
    .get("main-stage")
    .querySelectorAll(".bench-subnav-btn")
    .find((b) => b.textContent.includes("Afirmações"));
  assert.ok(assertionsTabBtn);
  assertionsTabBtn.click();

  const rowBtn = byId.get("main-stage").querySelectorAll(".bench-listrow")[0];
  assert.ok(rowBtn);
  rowBtn.click();

  // Click "⚓ Localizar na transcrição →" in inspector -> highlights exact quote in <mark>
  const anchorBtn = byId
    .get("inspector-body")
    .querySelectorAll(".anchor-chip")
    .find((b) => b.textContent.includes("⚓"));
  assert.ok(anchorBtn);
  anchorBtn.click();
  const marks = byId.get("inspector-body").querySelectorAll("mark");
  assert.equal(marks.length, 1);
  assert.equal(marks[0].textContent, quote);

  // Also test Estrutura técnica sub-tab & Recursos
  const techBtn = byId
    .get("main-stage")
    .querySelectorAll(".bench-subnav-btn")
    .find((b) => b.textContent.includes("Estrutura técnica"));
  assert.ok(techBtn);
  techBtn.click();
  assert.match(byId.get("main-stage").textContent, /Representação estrutural no RRS-K/);

  // Click "Nova investigação a partir desta" -> opens modal pre-selecting an_deadbeef01
  const newBtn = byId
    .get("main-stage")
    .querySelectorAll("button")
    .find((b) => b.textContent === "Nova investigação a partir desta");
  assert.ok(newBtn);
  newBtn.click();
  assert.equal(byId.get("modal").open, true);
  assert.match(byId.get("modal-body").textContent, /an_deadbeef01/);
});

test("auto-opens Bancada Investigativa on boot when analysis space exists and supports sidebar navigation", async () => {
  const trState = makeSpaceState("tr_tr-001", "tr_tr-001@r1", [{ id: "m_1", status: "active" }]);
  const anState = makeSpaceState("an_test01", "an_test01@r10", [
    { id: "r_test_a1", status: "active", metadata: { rrsw_item_type: "assertion", epistemic_class: "explicit_report", local_id: "a1", label: "Transição produtiva" } },
  ]);
  const invPayload = {
    ok: true,
    space_id: "an_test01",
    state_id: "an_test01@r10",
    constituent_states: ["tr_tr-001@r1"],
    metadata: {
      objective: "Realizar uma análise exploratória profunda sobre transformações socioecológicas no relato.",
      elaborator_name: "ChatGPT",
      elaborator_model: "GPT-6.2",
    },
    primary_sources: [
      { record_id: "tr-001", original_filename: "relato.txt", sha256: "a".repeat(64), text_utf8: "Relato de transição produtiva." },
    ],
    assertions: [
      {
        id: "r_test_a1",
        local_id: "a1",
        kind: "process",
        epistemic_class: "explicit_report",
        content: "Transição produtiva em curso",
        source_record_ids: ["tr-001"],
        anchors: [{ descriptor_id: "d1", record_id: "tr-001", quote: "transição produtiva", occurrence: "1" }],
      },
    ],
    findings: [
      {
        id: "r_test_f1",
        local_id: "f1",
        kind: "transformation",
        title: "Reorientação produtiva",
        antecedent_state: "Soja",
        process: "Transição",
        resulting_state: "Leite",
        supported_assertion_ids: ["r_test_a1"],
      },
    ],
    open_questions: [{ id: "r_test_q1", local_id: "q1", question: "Qual a cronologia?" }],
    limitations: [{ id: "r_test_l1", local_id: "l1", description: "Fonte única.", scope: "Cobertura" }],
    relations: [],
  };

  const fetchImpl = async (url) => {
    if (url === "/workbench/info") {
      return jsonResp(200, { ok: true, version: "0.1.0", mode: "read+ingest", allow_ingest: true, ingest_ready: true, upstream_url: "http://127.0.0.1:8099" });
    }
    if (url === "/api/health") return jsonResp(200, { contract: "rrsk/0.1", ok: true });
    if (url === "/api/v0.1/spaces") {
      return jsonResp(200, {
        ok: true,
        result: {
          spaces: [
            { space_id: "tr_tr-001", head_state_id: "tr_tr-001@r1", revisions: 2 },
            { space_id: "an_test01", head_state_id: "an_test01@r10", revisions: 11 },
          ],
        },
      });
    }
    if (url === "/api/v0.1/spaces/tr_tr-001") return jsonResp(200, trState);
    if (url === "/api/v0.1/spaces/an_test01") return jsonResp(200, anState);
    if (url === "/api/v0.1/spaces/an_test01/trajectory") return jsonResp(200, { ok: true, result: { trajectory: [] } });
    if (url === "/workbench/investigate/an_test01") return jsonResp(200, invPayload);
    if (url === "/workbench/ingest/proposals") return jsonResp(200, { ok: true, proposals: [] });
    if (url === "/workbench/transcripts") return jsonResp(200, { ok: true, transcripts: [], analyses: [] });
    if (url === "/workbench/requests") return jsonResp(200, { ok: true, requests: [] });
    throw new Error(`Unexpected fetch: ${url}`);
  };

  const { doc, byId } = createFakeEnv(fetchImpl, { withBenchSidebar: true });
  await flushMicrotasks();

  // Auto-selected an_test01 and opened Bancada Investigativa with concise title
  assert.equal(byId.get("workbench-shell").classList.contains("bancada-mode"), true);
  assert.equal(byId.get("bench-nav-section").hidden, false);
  assert.match(byId.get("main-stage").textContent, /Transformações socioecológicas/);
  assert.doesNotMatch(byId.get("main-stage").textContent, /^Realizar uma análise/);

  // Sidebar navigation renders 8 investigation links without duplicate inline .bench-subnav
  const sideBtns = byId.get("bench-sidebar-nav").querySelectorAll(".bench-subnav-btn");
  assert.equal(sideBtns.length, 8);
  assert.equal(byId.get("main-stage").querySelectorAll(".bench-subnav").length, 0);

  // Switch to Rede via structural sidebar link -> leaves bancada-mode but keeps bench-nav-section visible
  const netBtn = doc.querySelectorAll(".bench-side-btn").find((b) => b.dataset.structTab === "network");
  assert.ok(netBtn);
  netBtn.click();
  assert.equal(byId.get("workbench-shell").classList.contains("bancada-mode"), false);
  assert.equal(byId.get("bench-nav-section").hidden, false);
  assert.match(byId.get("main-stage").textContent, /a1/);

  // Click "Afirmações" directly in #bench-sidebar-nav -> returns immediately to Bancada assertions
  const assertSideBtn = byId
    .get("bench-sidebar-nav")
    .querySelectorAll(".bench-subnav-btn")
    .find((b) => b.textContent.includes("Afirmações"));
  assert.ok(assertSideBtn);
  assertSideBtn.click();
  assert.equal(byId.get("workbench-shell").classList.contains("bancada-mode"), true);
  assert.match(byId.get("main-stage").textContent, /Transição produtiva em curso/);
});

test("renders top-left OS logged badge below Conectado and locks actor fields in os-enforced mode", async () => {
  const osIdentity = {
    uid: 1000,
    username: "maria",
    display_name: "Maria Silva",
    hostname: "estacao01",
    account: "maria@estacao01",
    canonical_actor: "Maria Silva (maria@estacao01)",
    source: "os_process_uid",
  };
  let createdReqPayload = null;

  const fetchImpl = async (url, opts = {}) => {
    if (url === "/workbench/info") {
      return jsonResp(200, {
        ok: true,
        version: "0.1.0",
        mode: "read+ingest",
        allow_ingest: true,
        ingest_ready: true,
        identity_mode: "os-enforced",
        session_auth_required: true,
        os_identity: osIdentity,
        upstream_url: "http://127.0.0.1:8099",
      });
    }
    if (url === "/api/health") return jsonResp(200, { contract: "rrsk/0.1", ok: true });
    if (url === "/api/v0.1/spaces") return jsonResp(200, { ok: true, result: { spaces: [] } });
    if (url === "/workbench/ingest/proposals") return jsonResp(200, { ok: true, proposals: [] });
    if (url === "/workbench/transcripts") {
      return jsonResp(200, {
        ok: true,
        transcripts: [
          {
            record_id: "tr-os-1",
            space_id: "tr_tr-os-1",
            state_id: "tr_tr-os-1@r1",
            original_filename: "relato_os.txt",
            sha256: "e".repeat(64),
            size_bytes: 120,
            registered_by: osIdentity.canonical_actor,
            usage_authorization: "authorized_for_analysis",
          },
        ],
        analyses: [],
      });
    }
    if (url === "/workbench/requests" && (!opts.method || opts.method === "GET")) {
      return jsonResp(200, { ok: true, requests: [] });
    }
    if (url === "/workbench/requests" && opts.method === "POST") {
      createdReqPayload = JSON.parse(opts.body);
      return jsonResp(201, {
        ok: true,
        request: {
          request_id: "req-os-001",
          mode: "collective",
          status: "prepared",
          requested_by: createdReqPayload.requested_by,
          sources: [{ record_id: "tr-os-1" }],
          prior_analyses: [],
        },
      });
    }
    if (url === "/workbench/requests/req-os-001") {
      return jsonResp(200, {
        ok: true,
        request: { request_id: "req-os-001", mode: "collective", status: "prepared", requested_by: osIdentity.canonical_actor, sources: [{ record_id: "tr-os-1" }], prior_analyses: [] },
        responses: [],
        manifest: {},
      });
    }
    throw new Error(`Unexpected fetch: ${url}`);
  };

  const { doc, byId } = createFakeEnv(fetchImpl);
  await flushMicrotasks();

  // Top-left OS logged badge visible directly under Conectado
  assert.equal(byId.get("conn-text").textContent, "Conectado");
  assert.equal(byId.get("os-identity-row").hidden, false);
  assert.equal(byId.get("os-identity-badge").className, "status-pill status-logged");
  assert.equal(byId.get("os-identity-text").textContent, "Logado · maria");
  assert.match(byId.get("os-identity-badge").title, /Maria Silva \(maria@estacao01\)/);

  // Archive registered_by input is pre-filled and locked (readonly)
  const archiveTab = doc.querySelectorAll(".tab-btn").find((b) => b.dataset.tab === "archive");
  archiveTab.click();
  await flushMicrotasks();
  const stageInputs = byId.get("main-stage").querySelectorAll("input");
  const regInput = stageInputs.find((i) => i.value === osIdentity.canonical_actor);
  assert.ok(regInput, "registered_by pre-filled with OS canonical_actor");
  assert.equal(regInput.getAttribute("readonly"), "");

  // Open request composer -> requested_by pre-filled and locked
  const analyzeBtn = byId
    .get("main-stage")
    .querySelectorAll("button")
    .find((b) => b.textContent === "Analisar acervo");
  analyzeBtn.click();
  const modalReqInput = byId
    .get("modal-body")
    .querySelectorAll("input")
    .find((i) => i.value === osIdentity.canonical_actor);
  assert.ok(modalReqInput, "requested_by pre-filled with OS canonical_actor");
  assert.equal(modalReqInput.getAttribute("readonly"), "");

  const freezeBtn = byId
    .get("modal-body")
    .querySelectorAll("button")
    .find((b) => b.textContent === "Congelar solicitação");
  freezeBtn.click();
  await flushMicrotasks();
  assert.equal(createdReqPayload.requested_by, osIdentity.canonical_actor);
});

test("handles 401 SESSION_AUTH_REQUIRED with OS token unlock form", async () => {
  let authed = false;
  const osIdentity = {
    uid: 1000,
    username: "maria",
    hostname: "estacao01",
    account: "maria@estacao01",
    canonical_actor: "maria@estacao01",
  };

  const fetchImpl = async (url, opts = {}) => {
    if (url === "/workbench/session" && (!opts.method || opts.method === "GET")) {
      return jsonResp(200, { ok: true, authenticated: authed, session_required: true, identity_mode: "os-enforced", os_identity: osIdentity });
    }
    if (url === "/workbench/session" && opts.method === "POST") {
      const body = JSON.parse(opts.body);
      if (body.token === "valid-session-token-1234") {
        authed = true;
        return jsonResp(200, { ok: true, authenticated: true, os_identity: osIdentity });
      }
      return jsonResp(401, { ok: false, error: { code: "INVALID_SESSION_TOKEN", message: "Token inválido" } });
    }
    if (!authed) {
      return jsonResp(401, { ok: false, error: { code: "SESSION_AUTH_REQUIRED", message: "Sessão OS requerida" } });
    }
    if (url === "/workbench/info") {
      return jsonResp(200, { ok: true, version: "0.1.0", mode: "read-only", identity_mode: "os-enforced", session_auth_required: true, os_identity: osIdentity, upstream_url: "http://127.0.0.1:8099" });
    }
    if (url === "/api/health") return jsonResp(200, { contract: "rrsk/0.1", ok: true });
    if (url === "/api/v0.1/spaces") return jsonResp(200, { ok: true, result: { spaces: [] } });
    if (url === "/workbench/ingest/proposals") return jsonResp(200, { ok: true, proposals: [] });
    if (url === "/workbench/transcripts") return jsonResp(200, { ok: true, transcripts: [], analyses: [] });
    if (url === "/workbench/requests") return jsonResp(200, { ok: true, requests: [] });
    throw new Error(`Unexpected fetch: ${url}`);
  };

  const { byId } = createFakeEnv(fetchImpl);
  await flushMicrotasks();

  assert.equal(byId.get("os-identity-row").hidden, false);
  assert.equal(byId.get("os-identity-text").textContent, "Não autenticado");
  assert.match(byId.get("main-stage").textContent, /Sessão OS protegida por token/);

  const form = byId.get("main-stage").querySelectorAll("form")[0];
  const tokInput = form.querySelectorAll("input")[0];
  tokInput.value = "valid-session-token-1234";
  form.dispatch("submit");
  await flushMicrotasks();

  assert.equal(authed, true);
  assert.equal(byId.get("conn-text").textContent, "Conectado");
  assert.equal(byId.get("os-identity-text").textContent, "Logado · maria");
});
