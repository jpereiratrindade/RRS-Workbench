import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const webDir = path.resolve(__dirname, "../web");

const apiSrc = fs.readFileSync(path.join(webDir, "api.js"), "utf8");
const viewsSrc = fs.readFileSync(path.join(webDir, "views.js"), "utf8");
const appSrc = fs.readFileSync(path.join(webDir, "app.js"), "utf8");

function createFakeEnv(fetchImpl) {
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
  makeEl("span", "active-space-label");
  makeEl("span", "active-state-badge");
  makeEl("span", "historical-badge");
  makeEl("button", "back-to-head-btn");
  makeEl("code", "active-digest");
  makeEl("button", "copy-digest-btn");
  makeEl("div", "state-counters");
  makeEl("div", "constituents-bar");
  makeEl("div", "constituents-pills");
  for (const tab of ["network", "matrix", "descriptors", "trajectory", "compare"]) {
    const b = doc.createElement("button");
    b.className = "tab-btn";
    b.dataset.tab = tab;
    root.appendChild(b);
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
