(() => {
  "use strict";

  const ORIGIN_PALETTE = [
    "#1a7dc4",
    "#14805e",
    "#b86b11",
    "#087f8c",
    "#6b4fa1",
    "#a84a64",
  ];

  function getDefaultActor(info) {
    return info?.os_identity?.canonical_actor || "";
  }

  function isIdentityEnforced(info) {
    return info?.identity_mode === "os-enforced" && Boolean(getDefaultActor(info));
  }

  function el(tag, attrs = {}, children = []) {
    const node = document.createElement(tag);
    for (const [k, v] of Object.entries(attrs)) {
      if (v === null || v === undefined || v === false) continue;
      if (k === "className") {
        node.className = v;
      } else if (k === "textContent") {
        node.textContent = v;
      } else if (k.startsWith("on") && typeof v === "function") {
        node.addEventListener(k.slice(2).toLowerCase(), v);
      } else if (k === "dataset" && typeof v === "object") {
        for (const [dk, dv] of Object.entries(v)) {
          node.dataset[dk] = dv;
        }
      } else if (v === true) {
        node.setAttribute(k, "");
      } else {
        node.setAttribute(k, String(v));
      }
    }
    for (const child of Array.isArray(children) ? children : [children]) {
      if (child === null || child === undefined) continue;
      node.appendChild(typeof child === "string" ? document.createTextNode(child) : child);
    }
    return node;
  }

  function svgEl(tag, attrs = {}) {
    const node = document.createElementNS("http://www.w3.org/2000/svg", tag);
    for (const [k, v] of Object.entries(attrs)) {
      if (v !== null && v !== undefined) {
        node.setAttribute(k, String(v));
      }
    }
    return node;
  }

  function truncate(text, maxLen = 42) {
    if (!text) return "";
    return text.length <= maxLen ? text : `${text.slice(0, maxLen - 1)}…`;
  }

  function getDescriptorsFor(state, targetId) {
    return (state.descriptors || []).filter((d) => d.target_id === targetId);
  }

  function getIdentityLabel(state, identityId) {
    const active = getDescriptorsFor(state, identityId).filter((d) => d.status === "active");
    const preferredDims = ["denominacao", "titulo", "nome", "label"];
    for (const dim of preferredDims) {
      const hit = active.find((d) => d.dimension === dim && d.value);
      if (hit) return truncate(hit.value, 44);
    }
    const identObj = (state.identities || []).find((i) => i.id === identityId);
    const metaLabel = identObj?.metadata?.label || identObj?.metadata?.title;
    if (metaLabel) {
      return truncate(metaLabel, 44);
    }
    if (active.length > 0 && active[0].value) {
      return truncate(active[0].value, 44);
    }
    return identityId;
  }

  function getResourceOrigins(state, resourceId) {
    const originsMap = state.origins || {};
    const list = originsMap[resourceId];
    if (Array.isArray(list) && list.length > 0) {
      return list.map((o) => o.space_id);
    }
    return [state.space_id];
  }

  function getPrimaryOrigin(state, resourceId) {
    const origins = getResourceOrigins(state, resourceId);
    return origins[0] || state.space_id;
  }

  function buildOriginColorMap(state) {
    const seen = new Set();
    for (const id of state.identities || []) {
      seen.add(getPrimaryOrigin(state, id.id));
    }
    if (seen.size === 0 && state.space_id) {
      seen.add(state.space_id);
    }
    const sorted = Array.from(seen).sort();
    const map = new Map();
    sorted.forEach((origin, idx) => {
      map.set(origin, ORIGIN_PALETTE[idx % ORIGIN_PALETTE.length]);
    });
    return map;
  }

  function computeNetworkLayout(state, width, height, originColors) {
    const identities = [...(state.identities || [])].sort((a, b) => a.id.localeCompare(b.id));
    const n = identities.length;
    const cx = width / 2;
    const cy = height / 2;
    const origins = Array.from(originColors.keys());
    const pos = new Map();

    identities.forEach((ident, idx) => {
      const origin = getPrimaryOrigin(state, ident.id);
      const oIdx = Math.max(0, origins.indexOf(origin));
      const clusterAngle = (2 * Math.PI * oIdx) / Math.max(1, origins.length);
      const clusterRadius = origins.length > 1 ? Math.min(width, height) * 0.2 : 0;
      const localAngle = (2 * Math.PI * idx) / Math.max(1, n);
      const localRadius = Math.min(width, height) * 0.26;
      pos.set(ident.id, {
        x: cx + clusterRadius * Math.cos(clusterAngle) + localRadius * Math.cos(localAngle),
        y: cy + clusterRadius * Math.sin(clusterAngle) + localRadius * Math.sin(localAngle),
        vx: 0,
        vy: 0,
      });
    });

    const links = [];
    for (const r of state.relations || []) {
      if (pos.has(r.source_id) && pos.has(r.target_id)) {
        links.push({ a: r.source_id, b: r.target_id, ideal: 185 });
      }
    }
    for (const c of state.correspondences || []) {
      if (pos.has(c.left_resource_id) && pos.has(c.right_resource_id)) {
        links.push({ a: c.left_resource_id, b: c.right_resource_id, ideal: 205 });
      }
    }

    const iterations = n <= 60 ? 110 : n <= 180 ? 45 : 0;
    for (let step = 0; step < iterations; step += 1) {
      for (let i = 0; i < n; i += 1) {
        for (let j = i + 1; j < n; j += 1) {
          const p1 = pos.get(identities[i].id);
          const p2 = pos.get(identities[j].id);
          let dx = p2.x - p1.x;
          let dy = p2.y - p1.y;
          let dist = Math.hypot(dx, dy);
          if (dist < 1) {
            dx = 1;
            dy = 0.5;
            dist = Math.hypot(dx, dy);
          }
          const rep = 9500 / (dist * dist);
          const fx = (dx / dist) * rep;
          const fy = (dy / dist) * rep;
          p1.vx -= fx;
          p1.vy -= fy;
          p2.vx += fx;
          p2.vy += fy;
        }
      }

      for (const link of links) {
        const p1 = pos.get(link.a);
        const p2 = pos.get(link.b);
        const dx = p2.x - p1.x;
        const dy = p2.y - p1.y;
        const dist = Math.max(1, Math.hypot(dx, dy));
        const force = (dist - link.ideal) * 0.045;
        const fx = (dx / dist) * force;
        const fy = (dy / dist) * force;
        p1.vx += fx;
        p1.vy += fy;
        p2.vx -= fx;
        p2.vy -= fy;
      }

      for (const ident of identities) {
        const p = pos.get(ident.id);
        p.vx += (cx - p.x) * 0.012;
        p.vy += (cy - p.y) * 0.012;
        p.x = Math.max(85, Math.min(width - 85, p.x + p.vx * 0.55));
        p.y = Math.max(65, Math.min(height - 65, p.y + p.vy * 0.55));
        p.vx *= 0.6;
        p.vy *= 0.6;
      }
    }

    return pos;
  }

  function renderNetworkView(container, ctx) {
    const {
      state,
      uiState,
      selection,
      constituentFilterIds,
      onSelect,
    } = ctx;

    const shell = el("div", { className: "network-shell" });

    const searchInput = el("input", {
      type: "search",
      className: "search-input",
      placeholder: "Filtrar nós ou relações…",
      value: uiState.networkSearch,
    });
    const labelsToggle = el("input", {
      type: "checkbox",
      checked: uiState.showEdgeLabels,
    });
    const corrToggle = el("input", {
      type: "checkbox",
      checked: uiState.showCorrespondences,
    });
    const hasMetaNodes = (state.identities || []).some(
      (i) => i.metadata?.rrsw_item_type === "open_question" || i.metadata?.rrsw_item_type === "limitation"
    );
    const hideMetaToggle = hasMetaNodes
      ? el("input", {
          type: "checkbox",
          checked: Boolean(uiState.hideMetaNodes),
        })
      : null;

    const zoomOutBtn = el("button", { type: "button", className: "btn btn-ghost btn-xs", textContent: "−" });
    const zoomResetBtn = el("button", { type: "button", className: "btn btn-ghost btn-xs", textContent: "100%" });
    const zoomInBtn = el("button", { type: "button", className: "btn btn-ghost btn-xs", textContent: "+" });

    const toolbarItems = [
      searchInput,
      el("label", { className: "toggle-label" }, [labelsToggle, "Rótulos de arestas"]),
      el("label", { className: "toggle-label" }, [corrToggle, "Correspondências"]),
    ];
    if (hideMetaToggle) {
      toolbarItems.push(el("label", { className: "toggle-label" }, [hideMetaToggle, "Ocultar questões/limitações"]));
    }

    const toolbar = el("div", { className: "view-toolbar" }, [
      el("div", { className: "toolbar-group" }, toolbarItems),
      el("div", { className: "toolbar-group" }, [zoomOutBtn, zoomResetBtn, zoomInBtn]),
    ]);

    const svgWrap = el("div", { className: "svg-wrap" });
    const width = 1120;
    const height = 680;
    const svg = svgEl("svg", {
      class: "network-svg",
      viewBox: `0 0 ${width} ${height}`,
      role: "img",
      "aria-label": `Grafo relacional de ${state.state_id}`,
    });

    const defs = svgEl("defs");
    const marker = svgEl("marker", {
      id: "arrow-rel",
      viewBox: "0 0 10 10",
      refX: "23",
      refY: "5",
      markerWidth: "6",
      markerHeight: "6",
      orient: "auto-start-reverse",
    });
    marker.appendChild(svgEl("path", { d: "M 0 1 L 10 5 L 0 9 z", fill: "#6f869c" }));
    defs.appendChild(marker);
    svg.appendChild(defs);

    const originColors = buildOriginColorMap(state);
    if (!uiState.nodePositions.has(state.state_id)) {
      uiState.nodePositions.set(
        state.state_id,
        computeNetworkLayout(state, width, height, originColors)
      );
    }
    const positions = uiState.nodePositions.get(state.state_id);

    const viewport = svgEl("g");
    svg.appendChild(viewport);

    function applyTransform() {
      const { x, y, scale } = uiState.viewport;
      viewport.setAttribute("transform", `translate(${x} ${y}) scale(${scale})`);
    }
    applyTransform();

    const edgeLayer = svgEl("g");
    const nodeLayer = svgEl("g");
    viewport.appendChild(edgeLayer);
    viewport.appendChild(nodeLayer);

    const identityById = new Map((state.identities || []).map((x) => [x.id, x]));
    const labelCache = new Map();
    for (const ident of state.identities || []) {
      labelCache.set(ident.id, getIdentityLabel(state, ident.id));
    }

    function matchesSearch(ident, query) {
      if (!query) return true;
      const label = (labelCache.get(ident.id) || "").toLowerCase();
      return ident.id.toLowerCase().includes(query) || label.includes(query);
    }

    function isHighlightedId(id, query) {
      if (constituentFilterIds && !constituentFilterIds.has(id)) {
        return false;
      }
      if (!query) return true;
      const ident = identityById.get(id);
      return ident ? matchesSearch(ident, query) : id.toLowerCase().includes(query);
    }

    function isHiddenNode(ident) {
      if (!uiState.hideMetaNodes || !ident?.metadata?.rrsw_item_type) return false;
      const t = ident.metadata.rrsw_item_type;
      return t === "open_question" || t === "limitation";
    }

    function getNodeVisual(ident) {
      const origin = getPrimaryOrigin(state, ident.id);
      const roleColors = window.RRSWProjection?.ROLE_COLORS || {};
      const itemType = ident.metadata?.rrsw_item_type;
      const epClass = ident.metadata?.epistemic_class;
      let color = originColors.get(origin) || "#17685d";
      let radius = 17;
      if (itemType === "finding") {
        color = roleColors.finding || "#087f8c";
        radius = 21;
      } else if (itemType === "open_question") {
        color = roleColors.open_question || "#6b4fa1";
        radius = 13;
      } else if (itemType === "limitation") {
        color = roleColors.limitation || "#5d707a";
        radius = 13;
      } else if (itemType === "assertion") {
        color = roleColors[epClass] || roleColors.explicit_report || color;
        radius = 17;
      }
      return { color, radius };
    }

    const edgeRefs = [];

    function renderEdges() {
      const query = uiState.networkSearch.trim().toLowerCase();
      edgeLayer.innerHTML = "";
      edgeRefs.length = 0;

      for (const rel of state.relations || []) {
        const srcIdent = identityById.get(rel.source_id);
        const tgtIdent = identityById.get(rel.target_id);
        if ((srcIdent && isHiddenNode(srcIdent)) || (tgtIdent && isHiddenNode(tgtIdent))) continue;
        const p1 = positions.get(rel.source_id);
        const p2 = positions.get(rel.target_id);
        if (!p1 || !p2) continue;

        const isSel = selection && selection.type === "relation" && selection.id === rel.id;
        const dim =
          (constituentFilterIds && !constituentFilterIds.has(rel.id) &&
            !(constituentFilterIds.has(rel.source_id) && constituentFilterIds.has(rel.target_id))) ||
          (query &&
            !rel.kind.toLowerCase().includes(query) &&
            !rel.id.toLowerCase().includes(query) &&
            !isHighlightedId(rel.source_id, query) &&
            !isHighlightedId(rel.target_id, query));

        const isInferredEdge = rel.kind === "supported_by" || rel.metadata?.relation_origin === "inferred";
        const line = svgEl("line", {
          x1: p1.x,
          y1: p1.y,
          x2: p2.x,
          y2: p2.y,
          class: `edge-line${isSel ? " selected" : ""}${dim ? " dimmed" : ""}`,
          "stroke-dasharray": isInferredEdge ? "4 4" : undefined,
          "marker-end": "url(#arrow-rel)",
        });
        line.addEventListener("click", (ev) => {
          ev.stopPropagation();
          onSelect({ type: "relation", id: rel.id, data: rel });
        });
        edgeLayer.appendChild(line);

        let textEl = null;
        if (uiState.showEdgeLabels && !dim) {
          textEl = svgEl("text", {
            x: (p1.x + p2.x) / 2,
            y: (p1.y + p2.y) / 2 - 5,
            "text-anchor": "middle",
            class: "edge-label",
          });
          textEl.textContent = truncate(rel.kind, 26);
          edgeLayer.appendChild(textEl);
        }

        edgeRefs.push({
          source: rel.source_id,
          target: rel.target_id,
          line,
          textEl,
          yOffset: -5,
        });
      }

      if (uiState.showCorrespondences) {
        for (const corr of state.correspondences || []) {
          const p1 = positions.get(corr.left_resource_id);
          const p2 = positions.get(corr.right_resource_id);
          if (!p1 || !p2) continue;

          const isSel =
            selection && selection.type === "correspondence" && selection.id === corr.id;
          const dim =
            query &&
            !corr.kind.toLowerCase().includes(query) &&
            !isHighlightedId(corr.left_resource_id, query) &&
            !isHighlightedId(corr.right_resource_id, query);

          const line = svgEl("line", {
            x1: p1.x,
            y1: p1.y,
            x2: p2.x,
            y2: p2.y,
            class: `edge-line corr-line${isSel ? " selected" : ""}${dim ? " dimmed" : ""}`,
          });
          line.addEventListener("click", (ev) => {
            ev.stopPropagation();
            onSelect({ type: "correspondence", id: corr.id, data: corr });
          });
          edgeLayer.appendChild(line);

          let textEl = null;
          if (uiState.showEdgeLabels && !dim) {
            textEl = svgEl("text", {
              x: (p1.x + p2.x) / 2,
              y: (p1.y + p2.y) / 2 + 12,
              "text-anchor": "middle",
              class: "edge-label",
            });
            textEl.textContent = truncate(corr.kind, 26);
            edgeLayer.appendChild(textEl);
          }

          edgeRefs.push({
            source: corr.left_resource_id,
            target: corr.right_resource_id,
            line,
            textEl,
            yOffset: 12,
          });
        }
      }
    }

    function updateEdgeCoords() {
      for (const ref of edgeRefs) {
        const p1 = positions.get(ref.source);
        const p2 = positions.get(ref.target);
        if (!p1 || !p2) continue;
        ref.line.setAttribute("x1", p1.x);
        ref.line.setAttribute("y1", p1.y);
        ref.line.setAttribute("x2", p2.x);
        ref.line.setAttribute("y2", p2.y);
        if (ref.textEl) {
          ref.textEl.setAttribute("x", (p1.x + p2.x) / 2);
          ref.textEl.setAttribute("y", (p1.y + p2.y) / 2 + ref.yOffset);
        }
      }
    }

    function renderNodes() {
      const query = uiState.networkSearch.trim().toLowerCase();
      nodeLayer.innerHTML = "";
      for (const ident of state.identities || []) {
        if (isHiddenNode(ident)) continue;
        const p = positions.get(ident.id);
        if (!p) continue;
        const { color, radius } = getNodeVisual(ident);
        const isSel = selection && selection.type === "identity" && selection.id === ident.id;
        const dim = !isHighlightedId(ident.id, query);

        const g = svgEl("g", {
          transform: `translate(${p.x} ${p.y})`,
          class: `node-group${isSel ? " selected" : ""}${dim ? " dimmed" : ""}`,
        });

        const circle = svgEl("circle", {
          r: radius,
          fill: color,
          class: "node-circle",
        });
        const idText = svgEl("text", {
          y: radius + 13,
          "text-anchor": "middle",
          class: "node-id",
        });
        const isSemanticNode = Boolean(ident.metadata?.rrsw_item_type);
        idText.textContent = isSemanticNode && ident.metadata?.local_id ? ident.metadata.local_id : ident.id;

        const capText = svgEl("text", {
          y: radius + 26,
          "text-anchor": "middle",
          class: "node-caption",
        });
        const rawCaption = labelCache.get(ident.id) || ident.id;
        const cleanCaption = isSemanticNode ? rawCaption.replace(/^\[[^\]]+\]\s*/, "") : rawCaption;
        capText.textContent = truncate(cleanCaption, 26);

        g.appendChild(circle);
        g.appendChild(idText);
        g.appendChild(capText);

        let dragged = false;
        g.addEventListener("pointerdown", (ev) => {
          ev.stopPropagation();
          dragged = false;
          const startX = ev.clientX;
          const startY = ev.clientY;
          const origX = p.x;
          const origY = p.y;

          const onMove = (moveEv) => {
            const dx = (moveEv.clientX - startX) / uiState.viewport.scale;
            const dy = (moveEv.clientY - startY) / uiState.viewport.scale;
            if (Math.hypot(dx, dy) > 3) dragged = true;
            p.x = origX + dx;
            p.y = origY + dy;
            g.setAttribute("transform", `translate(${p.x} ${p.y})`);
            updateEdgeCoords();
          };
          const onUp = () => {
            window.removeEventListener("pointermove", onMove);
            window.removeEventListener("pointerup", onUp);
            if (!dragged) {
              onSelect({ type: "identity", id: ident.id, data: ident });
            }
          };
          window.addEventListener("pointermove", onMove);
          window.addEventListener("pointerup", onUp);
        });

        nodeLayer.appendChild(g);
      }
    }

    renderEdges();
    renderNodes();

    // Pan & Zoom
    svg.addEventListener("pointerdown", (ev) => {
      if (ev.target !== svg) return;
      svg.classList.add("panning");
      const startX = ev.clientX;
      const startY = ev.clientY;
      const origVx = uiState.viewport.x;
      const origVy = uiState.viewport.y;

      const onMove = (moveEv) => {
        uiState.viewport.x = origVx + (moveEv.clientX - startX);
        uiState.viewport.y = origVy + (moveEv.clientY - startY);
        applyTransform();
      };
      const onUp = () => {
        svg.classList.remove("panning");
        window.removeEventListener("pointermove", onMove);
        window.removeEventListener("pointerup", onUp);
      };
      window.addEventListener("pointermove", onMove);
      window.addEventListener("pointerup", onUp);
    });

    svg.addEventListener(
      "wheel",
      (ev) => {
        ev.preventDefault();
        const factor = ev.deltaY < 0 ? 1.12 : 0.89;
        uiState.viewport.scale = Math.max(0.35, Math.min(2.6, uiState.viewport.scale * factor));
        applyTransform();
      },
      { passive: false }
    );

    zoomInBtn.addEventListener("click", () => {
      uiState.viewport.scale = Math.min(2.6, uiState.viewport.scale * 1.18);
      applyTransform();
    });
    zoomOutBtn.addEventListener("click", () => {
      uiState.viewport.scale = Math.max(0.35, uiState.viewport.scale * 0.85);
      applyTransform();
    });
    zoomResetBtn.addEventListener("click", () => {
      uiState.viewport = { x: 0, y: 0, scale: 1 };
      applyTransform();
    });

    searchInput.addEventListener("input", () => {
      uiState.networkSearch = searchInput.value;
      renderEdges();
      renderNodes();
    });
    labelsToggle.addEventListener("change", () => {
      uiState.showEdgeLabels = labelsToggle.checked;
      renderEdges();
    });
    corrToggle.addEventListener("change", () => {
      uiState.showCorrespondences = corrToggle.checked;
      renderEdges();
    });
    if (hideMetaToggle) {
      hideMetaToggle.addEventListener("change", () => {
        uiState.hideMetaNodes = hideMetaToggle.checked;
        renderEdges();
        renderNodes();
      });
    }

    const legend = el("div", { className: "network-legend" });
    if (hasMetaNodes && window.RRSWProjection?.ROLE_COLORS) {
      const rc = window.RRSWProjection.ROLE_COLORS;
      for (const [label, col] of [
        ["Relato explícito", rc.explicit_report],
        ["Percepção", rc.narrator_perception],
        ["Inferência", rc.analytical_inference],
        ["Hipótese", rc.hypothesis],
        ["Divergência", rc.divergence],
        ["Achado", rc.finding],
        ["Questão", rc.open_question],
        ["Limitação", rc.limitation],
      ]) {
        legend.appendChild(
          el("span", { className: "legend-item" }, [
            el("span", { className: "legend-swatch", style: `background:${col}` }),
            label,
          ])
        );
      }
    } else {
      for (const [origin, color] of originColors.entries()) {
        legend.appendChild(
          el("span", { className: "legend-item" }, [
            el("span", { className: "legend-swatch", style: `background:${color}` }),
            origin,
          ])
        );
      }
    }
    if ((state.correspondences || []).length > 0) {
      legend.appendChild(
        el("span", { className: "legend-item" }, ["--- correspondência"])
      );
    }

    svgWrap.appendChild(svg);
    svgWrap.appendChild(legend);
    shell.appendChild(toolbar);
    shell.appendChild(svgWrap);
    container.replaceChildren(shell);
  }

  function renderMatrixView(container, ctx) {
    const { state, uiState, constituentFilterIds, onSelect } = ctx;

    const panel = el("div", { className: "card-panel" });
    const modeSelect = el("select", { className: "search-input" }, [
      el("option", { value: "relations", textContent: "Relações direcionadas" }),
      el("option", { value: "correspondences", textContent: "Correspondências entre espaços" }),
      el("option", { value: "materialities", textContent: "Materialidades compartilhadas" }),
    ]);
    modeSelect.value = uiState.matrixMode;

    const filterInput = el("input", {
      type: "search",
      className: "search-input",
      placeholder: "Filtrar identidades na matriz…",
      value: uiState.matrixSearch || "",
    });
    const infoSpan = el("span", {
      className: "muted-small",
      textContent: "Passe o mouse para alinhar linha/coluna; clique em uma célula para inspecionar.",
    });

    panel.appendChild(
      el("div", { className: "view-toolbar" }, [
        el("div", { className: "toolbar-group" }, [
          el("strong", { textContent: "Modo da matriz:" }),
          modeSelect,
          filterInput,
        ]),
        infoSpan,
      ])
    );

    const matrixScroll = el("div", { className: "matrix-scroll" });
    panel.appendChild(matrixScroll);

    // Pre-index relations, correspondences, and materialities in O(E + V)
    const relMap = new Map();
    for (const r of state.relations || []) {
      const k = `${r.source_id}\0${r.target_id}`;
      let arr = relMap.get(k);
      if (!arr) {
        arr = [];
        relMap.set(k, arr);
      }
      arr.push(r);
    }

    const corrMap = new Map();
    for (const c of state.correspondences || []) {
      const a = c.left_resource_id <= c.right_resource_id ? c.left_resource_id : c.right_resource_id;
      const b = c.left_resource_id <= c.right_resource_id ? c.right_resource_id : c.left_resource_id;
      const k = `${a}\0${b}`;
      let arr = corrMap.get(k);
      if (!arr) {
        arr = [];
        corrMap.set(k, arr);
      }
      arr.push(c);
    }

    const matSets = new Map();
    const baseIdentities = [...(state.identities || [])]
      .filter((id) => !constituentFilterIds || constituentFilterIds.has(id.id))
      .sort((a, b) => {
        const oa = getPrimaryOrigin(state, a.id);
        const ob = getPrimaryOrigin(state, b.id);
        if (oa !== ob) return oa.localeCompare(ob);
        return a.id.localeCompare(b.id);
      });

    for (const ident of baseIdentities) {
      matSets.set(ident.id, new Set((ident.provenance && ident.provenance.materiality_ids) || []));
    }

    function renderTable() {
      const q = (uiState.matrixSearch || "").trim().toLowerCase();
      const identities = q
        ? baseIdentities.filter((id) => {
            const label = getIdentityLabel(state, id.id).toLowerCase();
            return id.id.toLowerCase().includes(q) || label.includes(q);
          })
        : baseIdentities;

      if (identities.length > 100) {
        infoSpan.textContent = `Exibindo ${identities.length}×${identities.length} células — use o filtro acima para recortar.`;
      } else {
        infoSpan.textContent =
          "Passe o mouse para alinhar linha/coluna; clique em uma célula para inspecionar.";
      }

      if (identities.length === 0) {
        matrixScroll.replaceChildren(
          el("p", { className: "muted", textContent: "Sem identidades neste recorte." })
        );
        return;
      }

      const table = el("table", { className: "matrix-table" });
      const theadRow = el("tr", {}, [el("th", { textContent: "Origem \\ Destino" })]);
      identities.forEach((colId) => {
        theadRow.appendChild(
          el("th", {
            textContent: colId.id,
            title: `${colId.id} · ${getIdentityLabel(state, colId.id)}`,
          })
        );
      });
      table.appendChild(el("thead", {}, theadRow));

      const tbody = el("tbody");
      let hoveredRow = null;
      let hoveredColIdx = -1;

      function clearHover() {
        if (hoveredRow) {
          hoveredRow.classList.remove("matrix-row-hover");
          hoveredRow = null;
        }
        if (hoveredColIdx >= 0) {
          for (const row of tbody.rows) {
            if (row.cells[hoveredColIdx]) {
              row.cells[hoveredColIdx].classList.remove("matrix-col-hover");
            }
          }
          hoveredColIdx = -1;
        }
      }

      tbody.addEventListener("mouseover", (ev) => {
        const td = ev.target && ev.target.closest ? ev.target.closest("td") : null;
        if (!td || !tbody.contains(td)) return;
        const tr = td.parentElement;
        const colIdx = td.cellIndex;
        if (tr === hoveredRow && colIdx === hoveredColIdx) return;
        clearHover();
        hoveredRow = tr;
        hoveredColIdx = colIdx;
        tr.classList.add("matrix-row-hover");
        for (const row of tbody.rows) {
          if (row.cells[colIdx]) row.cells[colIdx].classList.add("matrix-col-hover");
        }
      });
      tbody.addEventListener("mouseleave", clearHover);

      identities.forEach((rowId) => {
        const tr = el("tr");
        tr.appendChild(
          el("th", {
            textContent: `${rowId.id} (${getPrimaryOrigin(state, rowId.id)})`,
            title: getIdentityLabel(state, rowId.id),
          })
        );

        identities.forEach((colId) => {
          const td = el("td");
          if (uiState.matrixMode === "relations") {
            const hits = relMap.get(`${rowId.id}\0${colId.id}`) || [];
            if (hits.length > 0) {
              td.className = "matrix-cell-active";
              td.textContent = String(hits.length);
              td.title = hits.map((h) => `${h.id}: ${h.kind}`).join("\n");
              td.addEventListener("click", () => {
                if (hits.length === 1) {
                  onSelect({ type: "relation", id: hits[0].id, data: hits[0] });
                } else {
                  onSelect({
                    type: "relation-group",
                    id: `${rowId.id}→${colId.id}`,
                    data: { source: rowId, target: colId, items: hits },
                  });
                }
              });
            } else {
              td.textContent = "·";
            }
          } else if (uiState.matrixMode === "correspondences") {
            const a = rowId.id <= colId.id ? rowId.id : colId.id;
            const b = rowId.id <= colId.id ? colId.id : rowId.id;
            const hits = corrMap.get(`${a}\0${b}`) || [];
            if (hits.length > 0) {
              td.className = "matrix-cell-corr";
              td.textContent = String(hits.length);
              td.title = hits.map((h) => `${h.id}: ${h.kind}`).join("\n");
              td.addEventListener("click", () => {
                if (hits.length === 1) {
                  onSelect({ type: "correspondence", id: hits[0].id, data: hits[0] });
                } else {
                  onSelect({
                    type: "correspondence-group",
                    id: `${rowId.id}↔${colId.id}`,
                    data: { source: rowId, target: colId, items: hits },
                  });
                }
              });
            } else {
              td.textContent = "·";
            }
          } else {
            if (rowId.id === colId.id) {
              td.textContent = "—";
            } else {
              const mA = matSets.get(rowId.id);
              const mB = matSets.get(colId.id);
              const shared = [];
              if (mA && mB) {
                for (const m of mB) {
                  if (mA.has(m)) shared.push(m);
                }
              }
              if (shared.length > 0) {
                td.className = "matrix-cell-shared";
                td.textContent = String(shared.length);
                td.title = `Materialidades compartilhadas: ${shared.join(", ")}`;
                td.addEventListener("click", () =>
                  onSelect({
                    type: "shared-materialities",
                    id: `${rowId.id}↔${colId.id}`,
                    data: { left: rowId, right: colId, materialityIds: shared },
                  })
                );
              } else {
                td.textContent = "·";
              }
            }
          }
          tr.appendChild(td);
        });

        tbody.appendChild(tr);
      });

      table.appendChild(tbody);
      matrixScroll.replaceChildren(table);
    }

    modeSelect.addEventListener("change", () => {
      uiState.matrixMode = modeSelect.value;
      renderTable();
    });
    filterInput.addEventListener("input", () => {
      uiState.matrixSearch = filterInput.value;
      renderTable();
    });

    renderTable();
    container.replaceChildren(panel);
  }

  function renderDescriptorsView(container, ctx) {
    const { state, uiState, constituentFilterIds, onSelect } = ctx;
    const panel = el("div", { className: "card-panel" });

    const projectedRows = [...(state.descriptors || [])];
    const ANALYTICAL_META_KEYS = [
      "rrsw_item_type",
      "epistemic_class",
      "assertion_kind",
      "finding_kind",
      "content",
      "temporality",
      "antecedent_state",
      "process",
      "resulting_state",
      "conditions",
      "triggers",
      "mechanisms",
      "alternative_explanations",
      "support_summary",
      "gaps",
      "question",
      "rationale",
      "related_ids",
      "description",
      "scope",
      "notes",
      "subjects",
      "objects",
      "source_record_ids",
    ];
    for (const ident of state.identities || []) {
      const m = ident.metadata;
      if (!m || typeof m !== "object") continue;
      for (const key of ANALYTICAL_META_KEYS) {
        const val = m[key];
        if (typeof val === "string" && val.trim().length > 0) {
          projectedRows.push({
            id: `${ident.id}::${key}`,
            target_id: ident.id,
            dimension: key,
            value: val,
            status: "metadado",
            supersedes: null,
            _isProjectedMeta: true,
          });
        }
      }
    }

    const dimensions = Array.from(
      new Set(projectedRows.map((d) => d.dimension))
    ).sort();

    const dimSelect = el("select", { className: "search-input" }, [
      el("option", { value: "", textContent: "Todas as dimensões" }),
      ...dimensions.map((dim) => el("option", { value: dim, textContent: dim })),
    ]);
    dimSelect.value = uiState.descriptorDimension;

    const statusSelect = el("select", { className: "search-input" }, [
      el("option", { value: "active", textContent: "Ativos + metadados" }),
      el("option", { value: "all", textContent: "Todos os status" }),
    ]);
    statusSelect.value = uiState.descriptorStatus;

    const queryInput = el("input", {
      type: "search",
      className: "search-input",
      placeholder: "Buscar por valor, alvo ou ID…",
      value: uiState.descriptorSearch,
    });

    const countSpan = el("span", { className: "muted-small", textContent: "0 descritor(es)" });

    panel.appendChild(
      el("div", { className: "view-toolbar" }, [
        el("div", { className: "toolbar-group" }, [dimSelect, statusSelect, queryInput]),
        countSpan,
      ])
    );

    const tbody = el("tbody");
    const identityById = new Map((state.identities || []).map((i) => [i.id, i]));

    function renderRows() {
      const q = uiState.descriptorSearch.trim().toLowerCase();
      const filtered = projectedRows.filter((d) => {
        if (constituentFilterIds && !constituentFilterIds.has(d.id) && !constituentFilterIds.has(d.target_id)) {
          return false;
        }
        if (uiState.descriptorDimension && d.dimension !== uiState.descriptorDimension) {
          return false;
        }
        if (uiState.descriptorStatus === "active" && d.status !== "active" && d.status !== "metadado") {
          return false;
        }
        if (q) {
          const hay = `${d.id} ${d.target_id} ${d.dimension} ${d.value}`.toLowerCase();
          if (!hay.includes(q)) return false;
        }
        return true;
      });

      countSpan.textContent = `${filtered.length} descritor(es)`;
      const rows = [];
      for (const d of filtered) {
        const targetBtn = el("button", {
          type: "button",
          className: "link-btn mono",
          textContent: d.target_id,
          onClick: () => {
            const ident = identityById.get(d.target_id);
            if (ident) {
              onSelect({ type: "identity", id: ident.id, data: ident });
            } else {
              onSelect({ type: "descriptor", id: d.id, data: d });
            }
          },
        });
        const idBtn = el("button", {
          type: "button",
          className: "link-btn mono",
          textContent: d.id,
          onClick: () => onSelect({ type: "descriptor", id: d.id, data: d }),
        });

        rows.push(
          el("tr", {}, [
            el("td", {}, idBtn),
            el("td", {}, targetBtn),
            el("td", { className: "mono", textContent: d.dimension }),
            el("td", { textContent: d.value }),
            el("td", { className: "mono", textContent: d.status }),
            el("td", { className: "mono", textContent: d.supersedes || "—" }),
            el("td", { className: "mono", textContent: getPrimaryOrigin(state, d.id) }),
          ])
        );
      }
      tbody.replaceChildren(...rows);
    }

    dimSelect.addEventListener("change", () => {
      uiState.descriptorDimension = dimSelect.value;
      renderRows();
    });
    statusSelect.addEventListener("change", () => {
      uiState.descriptorStatus = statusSelect.value;
      renderRows();
    });
    queryInput.addEventListener("input", () => {
      uiState.descriptorSearch = queryInput.value;
      renderRows();
    });

    const table = el("table", { className: "data-table" }, [
      el(
        "thead",
        {},
        el("tr", {}, [
          el("th", { textContent: "ID" }),
          el("th", { textContent: "Alvo" }),
          el("th", { textContent: "Dimensão" }),
          el("th", { textContent: "Valor" }),
          el("th", { textContent: "Status" }),
          el("th", { textContent: "Supersedes" }),
          el("th", { textContent: "Origem" }),
        ])
      ),
      tbody,
    ]);

    renderRows();
    panel.appendChild(el("div", { className: "data-table-wrap" }, table));
    container.replaceChildren(panel);
  }

  function renderTrajectoryView(container, ctx) {
    const { state, trajectory, onSelectRevision } = ctx;
    const panel = el("div", { className: "card-panel" });

    panel.appendChild(
      el("div", { className: "view-toolbar" }, [
        el("strong", { textContent: `Trajetória de ${state.space_id}` }),
        el("span", {
          className: "muted-small",
          textContent: `${trajectory.length} estado(s) constituído(s). Clique para recuperar um estado.`,
        }),
      ])
    );

    const list = el("div", { className: "trajectory-list" });
    for (const item of trajectory) {
      const isActive = item.state_id === state.state_id;
      const btn = el(
        "button",
        {
          type: "button",
          className: `trajectory-item${isActive ? " active" : ""}`,
          onClick: () => onSelectRevision(item.state_id),
        },
        [
          el("div", {}, [
            el("strong", { className: "mono", textContent: item.state_id }),
            " · ",
            el("span", { textContent: item.operation }),
          ]),
          el("div", { className: "muted-small mono" }, [
            `seq #${item.transition_seq} · ${truncate(item.state_digest, 18)}`,
          ]),
        ]
      );
      list.appendChild(btn);
    }

    panel.appendChild(list);
    container.replaceChildren(panel);
  }

  function renderCompareView(container, ctx) {
    const { state, spaces, trajectory, uiState, onSelectCompare } = ctx;
    const panel = el("div", { className: "card-panel" });

    const seenOptionValues = new Set();
    const options = [];
    for (const sp of spaces) {
      if (!seenOptionValues.has(sp.head_state_id)) {
        seenOptionValues.add(sp.head_state_id);
        options.push({
          value: sp.head_state_id,
          label: `${sp.space_id} (${sp.head_state_id})`,
        });
      }
    }
    for (const item of trajectory || []) {
      if (!seenOptionValues.has(item.state_id)) {
        seenOptionValues.add(item.state_id);
        options.push({
          value: item.state_id,
          label: `${item.state_id} (${item.operation})`,
        });
      }
    }
    if (state && !seenOptionValues.has(state.state_id)) {
      options.unshift({ value: state.state_id, label: `${state.state_id} (ativo)` });
    }

    const selectA = el(
      "select",
      { className: "search-input" },
      options.map((o) => el("option", { value: o.value, textContent: o.label }))
    );
    const selectB = el(
      "select",
      { className: "search-input" },
      options.map((o) => el("option", { value: o.value, textContent: o.label }))
    );
    selectA.value = uiState.compareLeftId || options[0]?.value || "";
    selectB.value = uiState.compareRightId || options[1]?.value || options[0]?.value || "";

    selectA.addEventListener("change", () =>
      onSelectCompare(selectA.value, selectB.value)
    );
    selectB.addEventListener("change", () =>
      onSelectCompare(selectA.value, selectB.value)
    );

    panel.appendChild(
      el("div", { className: "view-toolbar" }, [
        el("div", { className: "toolbar-group" }, [
          el("strong", { textContent: "Estado A:" }),
          selectA,
          el("strong", { textContent: "Estado B:" }),
          selectB,
        ]),
      ])
    );

    const stA = uiState.compareStates.get(selectA.value);
    const stB = uiState.compareStates.get(selectB.value);

    if (!stA || !stB) {
      panel.appendChild(
        el("div", { className: "compare-grid" }, [
          el("p", { className: "muted", textContent: "Carregando estados para comparação…" }),
        ])
      );
      container.replaceChildren(panel);
      return;
    }

    const summaryCard = (label, st) =>
      el("div", { className: "compare-box" }, [
        el("h4", { className: "mono", textContent: `${label}: ${st.state_id}` }),
        el("p", { className: "muted-small", textContent: `Digest: ${truncate(st.state_digest, 24)}` }),
        el("div", { className: "pill-list" }, [
          el("span", { className: "tag", textContent: `${(st.identities || []).length} identidades` }),
          el("span", { className: "tag", textContent: `${(st.descriptors || []).length} descritores` }),
          el("span", { className: "tag", textContent: `${(st.relations || []).length} relações` }),
          el("span", { className: "tag", textContent: `${(st.materialities || []).length} materialidades` }),
          el("span", { className: "tag", textContent: `${(st.correspondences || []).length} correspondências` }),
        ]),
      ]);

    panel.appendChild(el("div", { className: "compare-grid" }, [summaryCard("A", stA), summaryCard("B", stB)]));

    const idsA = new Set((stA.identities || []).map((i) => i.id));
    const idsB = new Set((stB.identities || []).map((i) => i.id));
    const commonIds = Array.from(idsA).filter((id) => idsB.has(id)).sort();
    const onlyA = Array.from(idsA).filter((id) => !idsB.has(id)).sort();
    const onlyB = Array.from(idsB).filter((id) => !idsA.has(id)).sort();

    const matDigA = new Map((stA.materialities || []).map((m) => [m.digest, m]));
    const sharedMatDigests = (stB.materialities || [])
      .filter((m) => matDigA.has(m.digest))
      .map((m) => `${matDigA.get(m.digest).id} = ${m.id}`);

    const dimsA = new Set((stA.descriptors || []).map((d) => d.dimension));
    const dimsB = new Set((stB.descriptors || []).map((d) => d.dimension));
    const commonDims = Array.from(dimsA).filter((d) => dimsB.has(d)).sort();

    const corrs = [...(stA.correspondences || []), ...(stB.correspondences || [])];
    const uniqueCorrs = Array.from(new Map(corrs.map((c) => [c.id, c])).values());

    const makeSection = (title, items, tagClass) =>
      el("div", { className: "compare-section" }, [
        el("h4", { textContent: `${title} (${items.length})` }),
        items.length === 0
          ? el("p", { className: "muted-small", textContent: "Nenhum." })
          : el(
              "div",
              { className: "pill-list" },
              items.map((txt) => el("span", { className: `tag ${tagClass}`, textContent: txt }))
            ),
      ]);

    panel.appendChild(makeSection("Identidades comuns", commonIds, "tag-shared"));
    panel.appendChild(makeSection(`Exclusivas de ${stA.state_id}`, onlyA, "tag-a"));
    panel.appendChild(makeSection(`Exclusivas de ${stB.state_id}`, onlyB, "tag-b"));
    panel.appendChild(makeSection("Materialidades com mesmo digest SHA-256", sharedMatDigests, "tag-shared"));
    panel.appendChild(makeSection("Dimensões de descritores em comum", commonDims, ""));
    panel.appendChild(
      makeSection(
        "Correspondências explícitas registradas",
        uniqueCorrs.map((c) => `${c.id}: ${c.left_resource_id} ↔ ${c.right_resource_id} (${c.kind})`),
        "tag-shared"
      )
    );

    container.replaceChildren(panel);
  }

  function renderSourceTextWithHighlight(text, byteStart, byteEnd) {
    if (
      typeof byteStart !== "number" ||
      typeof byteEnd !== "number" ||
      byteStart < 0 ||
      byteEnd <= byteStart ||
      typeof TextEncoder !== "function" ||
      typeof TextDecoder !== "function"
    ) {
      return el("pre", { className: "source-text-box", textContent: text });
    }
    const bytes = new TextEncoder().encode(text);
    if (byteEnd > bytes.length) {
      return el("pre", { className: "source-text-box", textContent: text });
    }
    const dec = new TextDecoder();
    return el("pre", { className: "source-text-box" }, [
      dec.decode(bytes.slice(0, byteStart)),
      el("mark", {
        className: "source-highlight",
        textContent: dec.decode(bytes.slice(byteStart, byteEnd)),
      }),
      dec.decode(bytes.slice(byteEnd)),
    ]);
  }

  function renderIngestView(container, ctx) {
    const {
      info,
      proposals,
      activeProposalDetail,
      selection,
      onSelectProposal,
      onRequestUploadProposal,
      onSelect,
      onIncorporate,
      onOpenSpace,
    } = ctx;

    const queueCard = el("div", { className: "ingest-card" }, [
      el("div", { className: "block-header" }, [
        el("h4", { textContent: "Propostas preservadas" }),
        el("button", {
          type: "button",
          className: "btn btn-sm",
          textContent: "Receber…",
          onClick: () => onRequestUploadProposal(),
        }),
      ]),
      el("p", {
        className: "muted-small",
        textContent:
          "Sequências de operações rrsk/0.1 preservadas integralmente antes da autorização humana.",
      }),
    ]);

    if (!proposals || proposals.length === 0) {
      queueCard.appendChild(
        el("p", { className: "muted-small", textContent: "Nenhuma proposta recebida ainda." })
      );
    } else {
      const activeId = activeProposalDetail?.proposal?.proposal_id;
      queueCard.appendChild(
        el(
          "ul",
          { className: "proposal-queue" },
          proposals.map((p) => {
            const statusLabel =
              p.status === "incorporated"
                ? "incorporada"
                : p.status === "failed"
                  ? "falhou"
                  : "pendente";
            return el(
              "li",
              {},
              el(
                "button",
                {
                  type: "button",
                  className: `proposal-item-btn${p.proposal_id === activeId ? " active" : ""}`,
                  onClick: () => onSelectProposal(p.proposal_id),
                },
                [
                  el("strong", { className: "mono", textContent: p.filename || p.proposal_id }),
                  el("span", {
                    className: "muted-small mono",
                    textContent: `${p.root_space_id || "—"} · ${p.operation_count} ops · ${statusLabel}`,
                  }),
                ]
              )
            );
          })
        )
      );
    }

    const detailColumn = el("div", { className: "ingest-layout" });

    if (!activeProposalDetail) {
      detailColumn.appendChild(
        el("div", { className: "ingest-card" }, [
          el("h3", { textContent: "Recepção de elaborações externas (rrsk/0.1)" }),
          el("p", {
            className: "muted",
            textContent:
              "Carregue um arquivo JSON com operações nativas elaboradas externamente a partir de relatos transcritos. O arquivo original é preservado sem alteração, examinado quanto à conformidade estrutural e incorporado atomicamente somente após autorização explícita.",
          }),
        ])
      );
      container.replaceChildren(el("div", { className: "ingest-grid" }, [queueCard, detailColumn]));
      return;
    }

    const { proposal, analysis } = activeProposalDetail;
    const errors = analysis.errors || [];
    const warnings = analysis.warnings || [];
    const selectedItem = selection && selection.type === "proposal-item" ? selection.data : null;

    // 1) Header & structural conformity
    const statusBadgeClass =
      proposal.status === "incorporated"
        ? "tag-b"
        : proposal.status === "failed"
          ? "tag-err"
          : "tag-shared";
    const confBadgeClass = analysis.conforming ? "tag-b" : "tag-err";

    const headerCard = el("div", { className: "ingest-card" }, [
      el("div", { className: "block-header" }, [
        el("h3", { textContent: proposal.filename || proposal.proposal_id }),
        el("div", { className: "pill-list" }, [
          el("span", {
            className: `tag ${confBadgeClass}`,
            textContent: analysis.conforming ? "Conforme (rrsk/0.1)" : "Inconforme",
          }),
          el("span", {
            className: `tag ${statusBadgeClass}`,
            textContent: `Estado: ${proposal.status}`,
          }),
        ]),
      ]),
      el("div", { className: "kv-grid" }, [
        el("span", { className: "kv-key", textContent: "ID da proposta" }),
        el("span", { className: "mono", textContent: proposal.proposal_id }),
        el("span", { className: "kv-key", textContent: "SHA-256 original" }),
        el("span", { className: "mono", textContent: proposal.original_sha256 || "—" }),
        el("span", { className: "kv-key", textContent: "Espaço alvo" }),
        el("span", { className: "mono", textContent: analysis.root_space_id || "—" }),
        el("span", { className: "kv-key", textContent: "Elaborado por" }),
        el("span", {
          textContent: (analysis.elaborators || []).join(", ") || "—",
        }),
        el("span", { className: "kv-key", textContent: "Operações" }),
        el("span", {
          className: "mono",
          textContent: `${analysis.operation_count} (${analysis.pending_authorization_count} sem authorized_by)`,
        }),
      ]),
    ]);

    if (errors.length > 0) {
      headerCard.appendChild(
        el(
          "ul",
          { className: "violation-list" },
          errors.map((e) =>
            el("li", {}, [
              el("strong", { className: "mono", textContent: `${e.code} (op #${e.op_index})` }),
              `: ${e.message}`,
            ])
          )
        )
      );
    }
    if (warnings.length > 0) {
      headerCard.appendChild(
        el(
          "div",
          { className: "pill-list" },
          warnings.map((w) =>
            el("span", {
              className: "tag tag-shared",
              textContent: `${w.code} (op #${w.op_index}): ${w.message}`,
            })
          )
        )
      );
    }
    detailColumn.appendChild(headerCard);

    // 2) Original Materiality
    const mats = analysis.materialities || [];
    const matCard = el("div", { className: "ingest-card" }, [
      el("h4", { textContent: `Materialidade original (${mats.length})` }),
    ]);
    if (mats.length === 0) {
      matCard.appendChild(
        el("p", {
          className: "muted-small",
          textContent: "Nenhuma operação register_materiality declarada nesta proposta.",
        })
      );
    } else {
      for (const m of mats) {
        const isSelectedMat = selectedItem && selectedItem.id === m.id;
        const digestTag =
          m.digest_verified === true
            ? el("span", { className: "tag tag-b", textContent: "SHA-256 verificado" })
            : m.digest_verified === false
              ? el("span", { className: "tag tag-err", textContent: "SHA-256 divergente" })
              : null;

        matCard.appendChild(
          el("div", { className: "pill-list" }, [
            el("button", {
              type: "button",
              className: `link-btn mono`,
              textContent: `${m.id} (${m.kind})`,
              onClick: () =>
                onSelect({
                  type: "proposal-item",
                  id: m.id,
                  data: { kindLabel: "materialidade proposta", ...m },
                }),
            }),
            digestTag,
            m.source ? el("span", { className: "tag", textContent: m.source }) : null,
            m.filename ? el("span", { className: "tag mono", textContent: m.filename }) : null,
          ])
        );

        if (m.text_utf8) {
          let hlStart = null;
          let hlEnd = null;
          if (
            selectedItem &&
            selectedItem.provenance &&
            (selectedItem.provenance.materiality_ids || []).includes(m.id) &&
            typeof selectedItem.provenance.utf8_byte_start === "number" &&
            typeof selectedItem.provenance.utf8_byte_end_exclusive === "number"
          ) {
            hlStart = selectedItem.provenance.utf8_byte_start;
            hlEnd = selectedItem.provenance.utf8_byte_end_exclusive;
          }
          matCard.appendChild(renderSourceTextWithHighlight(m.text_utf8, hlStart, hlEnd));
        }
        void isSelectedMat;
      }
    }
    detailColumn.appendChild(matCard);

    // 3) Proposed resources (Identities, Descriptors, Relations, Other ops)
    const renderItemGroup = (title, items, kindLabel, formatMain, formatSub) => {
      const card = el("div", { className: "ingest-card" }, [
        el("h4", { textContent: `${title} (${items.length})` }),
      ]);
      if (items.length === 0) {
        card.appendChild(el("p", { className: "muted-small", textContent: "Nenhum item." }));
        return card;
      }
      card.appendChild(
        el(
          "ul",
          { className: "ingest-resource-list" },
          items.map((it) => {
            const isSel = selectedItem && selectedItem.op_index === it.op_index;
            const quoteBadge =
              it.provenance?.quote_verified === true
                ? " · trecho UTF-8 OK"
                : it.provenance?.quote_verified === false
                  ? " · trecho divergente"
                  : "";
            return el(
              "li",
              {},
              el(
                "button",
                {
                  type: "button",
                  className: `ingest-res-btn${isSel ? " selected" : ""}`,
                  onClick: () =>
                    onSelect({
                      type: "proposal-item",
                      id: it.id || `op-${it.op_index}`,
                      data: { kindLabel, ...it },
                    }),
                },
                [
                  el("strong", { className: "mono", textContent: formatMain(it) }),
                  el("span", {
                    className: "muted-small",
                    textContent: `${formatSub(it)}${quoteBadge}`,
                  }),
                ]
              )
            );
          })
        )
      );
      return card;
    };

    detailColumn.appendChild(
      renderItemGroup(
        "Identidades propostas",
        analysis.identities || [],
        "identidade proposta",
        (it) => it.id,
        (it) => it.provenance?.evidence_quote || it.metadata?.epistemic_nature || "Clique para inspecionar fundamentação"
      )
    );
    detailColumn.appendChild(
      renderItemGroup(
        "Descritores propostos",
        analysis.descriptors || [],
        "descritor proposto",
        (it) => `${it.id} · ${it.target_id} [${it.dimension}]`,
        (it) => it.value
      )
    );
    detailColumn.appendChild(
      renderItemGroup(
        "Relações propostas",
        analysis.relations || [],
        "relação proposta",
        (it) => `${it.id}: ${it.source_id} → (${it.kind}) → ${it.target_id}`,
        (it) => it.provenance?.evidence_quote || it.metadata?.epistemic_nature || "Clique para inspecionar fundamentação"
      )
    );

    const extraOps = [
      ...(analysis.contexts || []),
      ...(analysis.correspondences || []),
      ...(analysis.other_ops || []),
    ];
    if (extraOps.length > 0) {
      detailColumn.appendChild(
        renderItemGroup(
          "Demais operações estruturais",
          extraOps,
          "operação estrutural",
          (it) => `${it.op || it.kind || "op"} · ${it.space_id}${it.id ? ` (${it.id})` : ""}`,
          (it) => it.metadata?.label || it.metadata?.purpose || `op #${it.op_index}`
        )
      );
    }

    // 4) Authorization & Atomic Incorporation
    const authCard = el("div", { className: "ingest-card" }, [
      el("h4", { textContent: "Autorização explícita e incorporação ao RRS-K" }),
    ]);

    if (proposal.status === "incorporated") {
      authCard.appendChild(
        el("div", { className: "kv-grid" }, [
          el("span", { className: "kv-key", textContent: "Autorizado por" }),
          el("span", { textContent: proposal.authorized_by || "—" }),
          el("span", { className: "kv-key", textContent: "Autorizado em" }),
          el("span", { className: "mono", textContent: proposal.authorized_at || "—" }),
          el("span", { className: "kv-key", textContent: "Head constituído" }),
          el("span", { className: "mono", textContent: proposal.head_state_id || "—" }),
          el("span", { className: "kv-key", textContent: "Transições" }),
          el("span", { className: "mono", textContent: String(proposal.applied_transitions ?? 0) }),
          el("span", { className: "kv-key", textContent: "Digest" }),
          el("span", { className: "mono", textContent: proposal.state_digest || "—" }),
        ])
      );
      if (proposal.root_space_id) {
        authCard.appendChild(
          el("button", {
            type: "button",
            className: "btn btn-sm",
            textContent: `Explorar espaço '${proposal.root_space_id}'`,
            onClick: () => onOpenSpace(proposal.root_space_id),
          })
        );
      }
    } else {
      const canIncorporate = Boolean(info?.allow_ingest && info?.ingest_ready && analysis.conforming);
      if (!info?.allow_ingest) {
        authCard.appendChild(
          el("p", {
            className: "muted-small",
            textContent:
              "Incorporação desabilitada neste processo (modo atual sem --allow-ingest ou --allow-mutations). A revisão e preservação permanecem disponíveis.",
          })
        );
      } else if (!info?.ingest_ready) {
        authCard.appendChild(
          el("p", {
            className: "muted-small",
            textContent:
              "Binário 'rrsk' não disponível para staging atômico com 'rrsk exec' (configure --rrsk-bin).",
          })
        );
      }

      if (proposal.last_error) {
        authCard.appendChild(
          el("ul", { className: "violation-list" }, [
            el("li", {}, `Última tentativa não incorporada (sem mutação parcial no store): ${proposal.last_error}`),
          ])
        );
      }

      const defaultActor = getDefaultActor(info);
      const enforced = isIdentityEnforced(info);
      const authByInput = el("input", {
        type: "text",
        placeholder: "Nome ou identificador de quem autoriza",
        value: defaultActor,
        readonly: enforced,
        className: enforced ? "input-locked" : "",
        required: true,
      });
      const authNoteInput = el("input", {
        type: "text",
        placeholder: "Nota ou justificativa da autorização (opcional)",
      });
      const confirmCheck = el("input", { type: "checkbox" });
      const submitBtn = el("button", {
        type: "submit",
        className: "btn btn-sm",
        textContent: "Autorizar e incorporar ao RRS-K",
        disabled: !canIncorporate,
      });

      const form = el(
        "form",
        {
          className: "auth-form",
          onSubmit: (ev) => {
            ev.preventDefault();
            if (!canIncorporate) return;
            const authBy = authByInput.value.trim();
            if (!authBy || !confirmCheck.checked) return;
            submitBtn.disabled = true;
            onIncorporate(proposal.proposal_id, {
              authorized_by: authBy,
              authorization_note: authNoteInput.value.trim(),
              confirm: true,
            }).finally(() => {
              submitBtn.disabled = !canIncorporate;
            });
          },
        },
        [
          el("p", {
            className: "muted-small",
            textContent:
              "A elaboração original (elaborated_by, método, citações e arquivo original.json) será preservada integralmente; somente a proveniência de autorização será preenchida antes da execução atômica via rrsk exec + SpaceBundle.",
          }),
          el("label", {
            className: "kv-key",
            textContent: enforced ? "Autorizado por (Login do OS)" : "Autorizado por (obrigatório)",
          }),
          authByInput,
          el("label", { className: "kv-key", textContent: "Nota de autorização (opcional)" }),
          authNoteInput,
          el("label", { className: "auth-checkbox" }, [
            confirmCheck,
            `Confirmo a autorização para constituir '${analysis.root_space_id || "—"}' no RRS-K (${info?.upstream_url || "—"}).`,
          ]),
          el("div", { className: "modal-actions" }, [submitBtn]),
        ]
      );
      authCard.appendChild(form);
    }

    detailColumn.appendChild(authCard);
    container.replaceChildren(el("div", { className: "ingest-grid" }, [queueCard, detailColumn]));
  }

  function renderArchiveView(container, ctx) {
    const {
      info,
      transcripts,
      analyses,
      activeTranscriptDetail,
      uiState,
      onUploadTranscripts,
      onSelectTranscript,
      onOpenRequestComposer,
      onLoadInvestigation,
    } = ctx;

    const layout = el("div", { className: "ingest-layout" });
    const canConstitute = Boolean(info?.allow_ingest && info?.ingest_ready);

    // 1) Primary transcript registration card
    const fileInput = el("input", {
      type: "file",
      accept: ".txt,text/plain",
      multiple: true,
    });
    const defaultActor = getDefaultActor(info);
    const enforced = isIdentityEnforced(info);
    const regByInput = el("input", {
      type: "text",
      placeholder: enforced ? "Agente responsável (Login do OS)" : "Agente responsável (obrigatório)",
      value: enforced ? defaultActor : uiState.archiveRegisteredBy || defaultActor || "",
      readonly: enforced,
      className: enforced ? "input-locked" : "",
      required: true,
    });
    const projectInput = el("input", {
      type: "text",
      placeholder: "Projeto (opcional)",
    });
    const contextInput = el("input", {
      type: "text",
      placeholder: "Contexto / origem (opcional)",
    });
    const periodInput = el("input", {
      type: "text",
      placeholder: "Período ou data do relato (opcional)",
    });
    const authorInput = el("input", {
      type: "text",
      placeholder: "Autoria declarada / anônima (opcional)",
    });
    const authSelect = el("select", {}, [
      el("option", { value: "authorized_for_analysis", textContent: "Autorizada para análise externa" }),
      el("option", { value: "restricted_no_external", textContent: "Restrita (não exportar externamente)" }),
    ]);
    const dupCheck = el("input", { type: "checkbox" });
    const dupJustInput = el("input", {
      type: "text",
      placeholder: "Justificativa para ocorrência de aquisição distinta (se hash repetido)",
    });
    const uploadBtn = el("button", {
      type: "submit",
      className: "btn btn-sm",
      textContent: "Registrar transcrição(ões) no RRS-K",
      disabled: !canConstitute,
    });

    const uploadCard = el("div", { className: "ingest-card" }, [
      el("div", { className: "block-header" }, [
        el("h3", { textContent: "Acervo de transcrições primárias (.txt UTF-8)" }),
        el("span", {
          className: "tag mono",
          textContent: `${(transcripts || []).length} registro(s) no RRS-K`,
        }),
      ]),
      el("p", {
        className: "muted-small",
        textContent:
          "Cada arquivo é registrado individualmente em estado primário próprio sem alteração de ortografia, pontuação ou finais de linha. Registro não equivale a endosso factual.",
      }),
      el(
        "form",
        {
          className: "auth-form",
          onSubmit: (ev) => {
            ev.preventDefault();
            if (!canConstitute) return;
            const files = Array.from(fileInput.files || []);
            const regBy = regByInput.value.trim();
            if (files.length === 0 || !regBy) return;
            uiState.archiveRegisteredBy = regBy;
            uploadBtn.disabled = true;
            onUploadTranscripts(files, {
              registered_by: regBy,
              allow_duplicate_acquisition: dupCheck.checked,
              duplicate_justification: dupJustInput.value.trim(),
              metadata: {
                project: projectInput.value.trim() || "desconhecido",
                context_label: contextInput.value.trim() || "desconhecido",
                period_or_date: periodInput.value.trim() || "desconhecido",
                declared_author: authorInput.value.trim() || "desconhecido",
                usage_authorization: authSelect.value,
                metadata_epistemic_mode: "informado_no_registro",
              },
            }).finally(() => {
              fileInput.value = "";
              uploadBtn.disabled = !canConstitute;
            });
          },
        },
        [
          el("div", { className: "archive-form-grid" }, [
            fileInput,
            regByInput,
            projectInput,
            contextInput,
            periodInput,
            authorInput,
            authSelect,
          ]),
          el("label", { className: "auth-checkbox" }, [
            dupCheck,
            "Permitir ocorrência de aquisição distinta se o SHA-256 já existir no acervo",
          ]),
          dupJustInput,
          el("div", { className: "modal-actions" }, [uploadBtn]),
        ]
      ),
    ]);
    layout.appendChild(uploadCard);

    // 2) Catalog table + selection actions
    const catalogCard = el("div", { className: "ingest-card" });
    const searchInput = el("input", {
      type: "search",
      className: "search-input",
      placeholder: "Filtrar acervo por nome, ID, hash ou contexto…",
      value: uiState.archiveSearch || "",
    });
    const analyzeOneBtn = el("button", {
      type: "button",
      className: "btn btn-sm",
      textContent: "Analisar individualmente",
    });
    const analyzeSelBtn = el("button", {
      type: "button",
      className: "btn btn-sm",
      textContent: "Analisar seleção",
    });
    const analyzeAllBtn = el("button", {
      type: "button",
      className: "btn btn-ghost btn-sm",
      textContent: "Analisar acervo",
    });

    function syncActionButtons() {
      const selCount = uiState.selectedRecordIds.size;
      analyzeOneBtn.disabled = selCount !== 1;
      analyzeSelBtn.disabled = selCount < 1;
      analyzeAllBtn.disabled = (transcripts || []).length === 0;
    }

    catalogCard.appendChild(
      el("div", { className: "view-toolbar" }, [
        el("div", { className: "toolbar-group" }, [searchInput]),
        el("div", { className: "toolbar-group" }, [analyzeOneBtn, analyzeSelBtn, analyzeAllBtn]),
      ])
    );

    const tbody = el("tbody");
    function renderRows() {
      const q = (uiState.archiveSearch || "").trim().toLowerCase();
      const filtered = (transcripts || []).filter((t) => {
        if (!q) return true;
        const hay = `${t.record_id} ${t.original_filename} ${t.sha256} ${t.context_label} ${t.project}`.toLowerCase();
        return hay.includes(q);
      });

      const rows = [];
      for (const t of filtered) {
        const cb = el("input", {
          type: "checkbox",
          checked: uiState.selectedRecordIds.has(t.record_id),
          onChange: () => {
            if (cb.checked) uiState.selectedRecordIds.add(t.record_id);
            else uiState.selectedRecordIds.delete(t.record_id);
            syncActionButtons();
          },
        });
        const readBtn = el("button", {
          type: "button",
          className: "link-btn mono",
          textContent: t.original_filename || t.record_id,
          onClick: () => onSelectTranscript(t.record_id),
        });
        rows.push(
          el("tr", {}, [
            el("td", {}, cb),
            el("td", {}, readBtn),
            el("td", { className: "mono", textContent: t.record_id }),
            el("td", { className: "mono", textContent: truncate(t.sha256, 14) }),
            el("td", { textContent: `${t.context_label || "—"} (${t.project || "—"})` }),
            el("td", { className: "mono", textContent: truncate(t.registered_at || "—", 19) }),
            el("td", {
              className: "mono",
              textContent:
                (t.analysis_count || 0) > 0
                  ? `${t.analysis_count} análise(s)`
                  : "sem análises",
            }),
          ])
        );
      }
      if (rows.length === 0) {
        rows.push(
          el("tr", {}, [
            el("td", {
              colspan: "7",
              className: "muted-small",
              textContent: "Nenhuma transcrição encontrada.",
            }),
          ])
        );
      }
      tbody.replaceChildren(...rows);
      syncActionButtons();
    }

    searchInput.addEventListener("input", () => {
      uiState.archiveSearch = searchInput.value;
      renderRows();
    });
    analyzeOneBtn.addEventListener("click", () => {
      const ids = Array.from(uiState.selectedRecordIds);
      if (ids.length === 1) onOpenRequestComposer("individual", ids, analyses || []);
    });
    analyzeSelBtn.addEventListener("click", () => {
      const ids = Array.from(uiState.selectedRecordIds);
      if (ids.length >= 1) onOpenRequestComposer("collective", ids, analyses || []);
    });
    analyzeAllBtn.addEventListener("click", () => {
      const ids = (transcripts || [])
        .filter((t) => t.usage_authorization !== "restricted_no_external")
        .map((t) => t.record_id);
      if (ids.length >= 1) onOpenRequestComposer("collective", ids, analyses || []);
    });

    const table = el("table", { className: "data-table" }, [
      el(
        "thead",
        {},
        el("tr", {}, [
          el("th", { textContent: "Sel." }),
          el("th", { textContent: "Arquivo" }),
          el("th", { textContent: "ID" }),
          el("th", { textContent: "SHA-256" }),
          el("th", { textContent: "Contexto / Projeto" }),
          el("th", { textContent: "Registro" }),
          el("th", { textContent: "Análises" }),
        ])
      ),
      tbody,
    ]);
    renderRows();
    catalogCard.appendChild(el("div", { className: "data-table-wrap" }, table));
    layout.appendChild(catalogCard);

    // 3) Full transcript reader (exact UTF-8 bytes)
    if (activeTranscriptDetail && activeTranscriptDetail.transcript) {
      const tr = activeTranscriptDetail.transcript;
      const readerCard = el("div", { className: "ingest-card" }, [
        el("div", { className: "block-header" }, [
          el("h4", { textContent: `Leitura integral: ${tr.original_filename || tr.record_id}` }),
          el("span", { className: "tag mono", textContent: `${tr.space_id} · ${tr.size_bytes} bytes` }),
        ]),
        el("div", { className: "kv-grid" }, [
          el("span", { className: "kv-key", textContent: "SHA-256 exato" }),
          el("span", { className: "mono", textContent: tr.sha256 }),
          el("span", { className: "kv-key", textContent: "Autorização" }),
          el("span", { className: "mono", textContent: tr.usage_authorization || "authorized_for_analysis" }),
          el("span", { className: "kv-key", textContent: "Registrado por" }),
          el("span", { textContent: tr.registered_by || "—" }),
          el("span", { className: "kv-key", textContent: "Estado RRS-K" }),
          el("span", { className: "mono", textContent: tr.state_id || "—" }),
        ]),
        el("pre", { className: "source-text-box", textContent: activeTranscriptDetail.text_utf8 || "" }),
      ]);
      const linked = activeTranscriptDetail.linked_analyses || [];
      if (linked.length > 0) {
        readerCard.appendChild(
          el("div", { className: "pill-list" }, [
            el("span", { className: "kv-key", textContent: "Análises vinculadas:" }),
            ...linked.map((a) =>
              el("button", {
                type: "button",
                className: "anchor-chip",
                textContent: `${a.space_id} (${a.mode || "analysis"})`,
                onClick: () => onLoadInvestigation(a.space_id),
              })
            ),
          ])
        );
      }
      layout.appendChild(readerCard);
    }

    container.replaceChildren(layout);
  }

  function renderResearchView(container, ctx) {
    const {
      info,
      requests,
      activeRequestDetail,
      activeInvestigation,
      uiState,
      onSelectRequest,
      onExportRequestZip,
      onCancelRequest,
      onSubmitResponse,
      onRejectResponse,
      onIncorporateResponse,
      onLoadInvestigation,
      onNewRequestFromAnalysis,
      onOpenSpace,
      onSelect,
      onInspectSelect,
    } = ctx;

    if (activeInvestigation && activeInvestigation.ok && uiState.researchSubtab !== "requests") {
      renderInvestigativeBenchView(container, ctx);
      return;
    }

    const queueCard = el("div", { className: "ingest-card" }, [
      el("h4", { textContent: `Solicitações (${(requests || []).length})` }),
      el("p", {
        className: "muted-small",
        textContent: "Pedidos congelados, pacotes ZIP exportados e retornos versionados rrsw-analysis/0.1.",
      }),
    ]);

    if (activeInvestigation && activeInvestigation.ok) {
      queueCard.appendChild(
        el("button", {
          type: "button",
          className: "btn btn-sm",
          textContent: "← Voltar à Bancada Investigativa",
          onClick: () => {
            uiState.researchSubtab = "overview";
            onInspectSelect?.(uiState.investigateSelectedId, true);
          },
        })
      );
    }

    if (!requests || requests.length === 0) {
      queueCard.appendChild(
        el("p", {
          className: "muted-small",
          textContent: "Nenhuma solicitação criada ainda. Selecione transcrições na aba Acervo.",
        })
      );
    } else {
      const activeId = activeRequestDetail?.request?.request_id;
      queueCard.appendChild(
        el(
          "ul",
          { className: "proposal-queue" },
          requests.map((r) =>
            el(
              "li",
              {},
              el(
                "button",
                {
                  type: "button",
                  className: `proposal-item-btn${r.request_id === activeId ? " active" : ""}`,
                  onClick: () => onSelectRequest(r.request_id),
                },
                [
                  el("strong", { className: "mono", textContent: r.request_id }),
                  el("span", {
                    className: "muted-small mono",
                    textContent: `${r.mode} · ${(r.sources || []).length} fonte(s) · ${r.status}`,
                  }),
                ]
              )
            )
          )
        )
      );
    }

    const detailCol = el("div", { className: "ingest-layout" });

    if (activeRequestDetail && activeRequestDetail.request) {
      const req = activeRequestDetail.request;
      const responses = activeRequestDetail.responses || [];
      const canConstitute = Boolean(info?.allow_ingest && info?.ingest_ready);

      const reqCard = el("div", { className: "ingest-card" }, [
        el("div", { className: "block-header" }, [
          el("h3", { textContent: req.title || req.request_id }),
          el("span", { className: "tag tag-shared mono", textContent: req.status }),
        ]),
        el("div", { className: "kv-grid" }, [
          el("span", { className: "kv-key", textContent: "Request ID" }),
          el("span", { className: "mono", textContent: req.request_id }),
          el("span", { className: "kv-key", textContent: "Modo" }),
          el("span", { className: "mono", textContent: req.mode }),
          el("span", { className: "kv-key", textContent: "Manifest SHA-256" }),
          el("span", { className: "mono", textContent: req.manifest_sha256 || "—" }),
          el("span", { className: "kv-key", textContent: "Objetivo" }),
          el("span", { textContent: req.objective || "—" }),
          req.disclosure_restrictions
            ? el("span", { className: "kv-key", textContent: "Restrições" })
            : null,
          req.disclosure_restrictions ? el("span", { textContent: req.disclosure_restrictions }) : null,
        ]),
        el("div", { className: "pill-list" }, [
          el("button", {
            type: "button",
            className: "btn btn-sm",
            textContent: `Baixar pacote ZIP (RRS_REQUEST_${req.request_id}.zip)`,
            onClick: () => onExportRequestZip(req.request_id),
          }),
          req.status !== "incorporated" && req.status !== "cancelled"
            ? el("button", {
                type: "button",
                className: "btn btn-ghost btn-sm",
                textContent: "Cancelar pedido",
                onClick: () => onCancelRequest(req.request_id),
              })
            : null,
          req.incorporated_space_id
            ? el("button", {
                type: "button",
                className: "btn btn-secondary btn-sm",
                textContent: `Explorar '${req.incorporated_space_id}'`,
                onClick: () => onLoadInvestigation(req.incorporated_space_id),
              })
            : null,
        ]),
      ]);

      if (req.status !== "cancelled") {
        const respInput = el("input", {
          type: "file",
          accept: ".json,application/json",
          hidden: true,
        });
        respInput.addEventListener("change", async () => {
          const f = respInput.files?.[0];
          respInput.value = "";
          if (!f) return;
          const txt = await f.text();
          onSubmitResponse(req.request_id, f.name, txt);
        });
        reqCard.appendChild(
          el("label", { className: "btn btn-secondary btn-sm file-btn" }, [
            "Receber retorno JSON (rrsw-analysis/0.1)…",
            respInput,
          ])
        );
      }

      detailCol.appendChild(reqCard);

      // Show received response versions & human review
      for (const resp of responses) {
        const val = resp.validation || {};
        const errors = val.errors || [];
        const warnings = val.warnings || [];
        const resolved = val.resolved_analysis || {};
        const respCard = el("div", { className: "ingest-card" }, [
          el("div", { className: "block-header" }, [
            el("h4", { className: "mono", textContent: `Resposta: ${resp.response_id}` }),
            el("div", { className: "pill-list" }, [
              el("span", {
                className: `tag ${resp.valid ? "tag-b" : "tag-err"}`,
                textContent: resp.valid ? "Válida" : "Inválida",
              }),
              el("span", { className: "tag mono", textContent: resp.status }),
            ]),
          ]),
          el("div", { className: "kv-grid" }, [
            el("span", { className: "kv-key", textContent: "Arquivo" }),
            el("span", { className: "mono", textContent: `${resp.filename} (${resp.original_sha256})` }),
            el("span", { className: "kv-key", textContent: "Elaborador" }),
            el("span", {
              textContent: `${resolved.elaborator?.name || "—"} (${resolved.elaborator?.model || "—"})`,
            }),
          ]),
        ]);

        if (errors.length > 0) {
          respCard.appendChild(
            el(
              "ul",
              { className: "violation-list" },
              errors.map((e) =>
                el("li", {}, [
                  el("strong", { className: "mono", textContent: `${e.code} (${e.path})` }),
                  `: ${e.message}`,
                ])
              )
            )
          );
        }
        if (warnings.length > 0) {
          respCard.appendChild(
            el(
              "div",
              { className: "pill-list" },
              warnings.map((w) =>
                el("span", { className: "tag tag-shared", textContent: `${w.code}: ${w.message}` })
              )
            )
          );
        }

        if (resp.valid) {
          const covList = resolved.coverage || [];
          respCard.appendChild(
            el("div", { className: "pill-list" }, [
              el("span", { className: "kv-key", textContent: "Cobertura:" }),
              ...covList.map((c) =>
                el("span", {
                  className: `tag ${c.status === "analyzed" ? "tag-b" : "tag-shared"}`,
                  textContent: `${c.record_id}: ${c.status}${c.reason ? ` (${c.reason})` : ""}`,
                })
              ),
            ])
          );

          const asserts = resolved.assertions || [];
          const findings = resolved.findings || [];
          const oqs = resolved.open_questions || [];
          respCard.appendChild(
            el("p", {
              className: "muted-small",
              textContent: `${asserts.length} afirmação(ões) · ${findings.length} achado(s) candidato(s) · ${oqs.length} questão(ões) em aberto · ${(resolved.limitations || []).length} limitação(ões)`,
            })
          );

          if (resp.status === "ready_for_review" || resp.status === "incorporation_failed") {
            const defaultActor = getDefaultActor(info);
            const enforced = isIdentityEnforced(info);
            const authByInput = el("input", {
              type: "text",
              placeholder: "Autorizado por (nome/identificador humano)",
              value: defaultActor,
              readonly: enforced,
              className: enforced ? "input-locked" : "",
              required: true,
            });
            const noteInput = el("input", {
              type: "text",
              placeholder: "Nota da autorização (opcional)",
            });
            const confirmCb = el("input", { type: "checkbox" });
            const incBtn = el("button", {
              type: "submit",
              className: "btn btn-sm",
              textContent: "Autorizar e constituir no RRS-K",
              disabled: !canConstitute,
            });
            const rejectBtn = el("button", {
              type: "button",
              className: "btn btn-ghost btn-sm",
              textContent: "Rejeitar / Pedir revisão",
              onClick: () => onRejectResponse(req.request_id, resp.response_id),
            });

            respCard.appendChild(
              el(
                "form",
                {
                  className: "auth-form",
                  onSubmit: (ev) => {
                    ev.preventDefault();
                    if (!canConstitute) return;
                    const authBy = authByInput.value.trim();
                    if (!authBy || !confirmCb.checked) return;
                    incBtn.disabled = true;
                    onIncorporateResponse(req.request_id, resp.response_id, {
                      authorized_by: authBy,
                      authorization_note: noteInput.value.trim(),
                      confirm: true,
                    }).finally(() => {
                      incBtn.disabled = !canConstitute;
                    });
                  },
                },
                [
                  el("label", {
                    className: "kv-key",
                    textContent: enforced
                      ? "Autorizado por (Login do OS · distinto de validação científica)"
                      : "Autorizado por (distinto de validação científica)",
                  }),
                  authByInput,
                  noteInput,
                  el("label", { className: "auth-checkbox" }, [
                    confirmCb,
                    `Confirmo a autorização explícita da resposta '${resp.response_id}' para constituição atômica no RRS-K.`,
                  ]),
                  el("div", { className: "modal-actions" }, [rejectBtn, incBtn]),
                ]
              )
            );
          } else if (resp.status === "incorporated") {
            respCard.appendChild(
              el("div", { className: "pill-list" }, [
                el("span", {
                  className: "tag tag-b mono",
                  textContent: `Constituído em ${resp.incorporated_space_id} (${resp.head_state_id})`,
                }),
                el("button", {
                  type: "button",
                  className: "btn btn-sm",
                  textContent: "Explorar investigação",
                  onClick: () => onLoadInvestigation(resp.incorporated_space_id),
                }),
              ])
            );
          }
        }

        detailCol.appendChild(respCard);
      }
    }

    if (detailCol.children.length === 0) {
      detailCol.appendChild(
        el("div", { className: "ingest-card" }, [
          el("h3", { textContent: "Investigações e Solicitações" }),
          el("p", {
            className: "muted",
            textContent:
              "Selecione uma solicitação ao lado para exportar ZIP, receber e revisar o retorno rrsw-analysis/0.1 ou explorar uma análise já constituída no RRS-K.",
          }),
        ])
      );
    }

    container.replaceChildren(el("div", { className: "ingest-grid" }, [queueCard, detailCol]));
  }

  function renderBenchSidebarNav(container, kickerEl, ctx) {
    const P = window.RRSWProjection;
    const { activeInvestigation, activeTab, uiState, onSelectSubtab } = ctx || {};
    if (!container) return;
    if (!activeInvestigation || !activeInvestigation.ok) {
      container.replaceChildren();
      return;
    }
    const model = P.buildInvestigationModel(activeInvestigation);
    if (kickerEl) {
      kickerEl.textContent = `INVESTIGAÇÃO · ${model.spaceId}`;
    }
    const isBenchActive =
      activeTab === "research" && uiState?.researchSubtab !== "requests";
    const activeSubtab = uiState?.researchSubtab || "overview";

    const navItems = [
      ["overview", "Bancada", ""],
      ["findings", "Achados", String(model.findings.length)],
      ["assertions", "Afirmações", String(model.assertions.length)],
      ["relations", "Relações", String(model.analyticalRelations.length)],
      ["questions", "Questões", String(model.openQuestions.length)],
      ["limitations", "Limitações", String(model.limitations.length)],
      ["source", model.primarySources.length === 1 ? "Fonte original" : "Fontes originais", String(model.primarySources.length)],
      ["technical", "Estrutura técnica", ""],
    ];

    container.replaceChildren(
      ...navItems.map(([id, label, count]) =>
        el(
          "button",
          {
            type: "button",
            className: `bench-side-btn bench-subnav-btn${isBenchActive && activeSubtab === id ? " active" : ""}`,
            onClick: () => onSelectSubtab?.(id),
          },
          [
            el("span", { textContent: label }),
            count ? el("span", { className: "side-count", textContent: count }) : null,
          ]
        )
      )
    );
  }

  function renderInvestigativeBenchView(container, ctx) {
    const P = window.RRSWProjection;
    const {
      activeInvestigation,
      requests,
      uiState,
      sidebarNavContainer,
      sidebarNavKicker,
      onNewRequestFromAnalysis,
      onOpenSpace,
      onInspectSelect,
    } = ctx;

    const model = P.buildInvestigationModel(activeInvestigation);
    const subtab = uiState.researchSubtab || "overview";
    const selectedId = uiState.investigateSelectedId || model.findings[0]?.id || model.assertions[0]?.id || "";
    uiState.investigateSelectedId = selectedId;

    const wrap = el("div");

    const switchSubtab = (nextTab) => {
      uiState.researchSubtab = nextTab;
      uiState.investigateQuery = "";
      onInspectSelect?.(uiState.investigateSelectedId, true);
    };

    const selectItem = (id) => {
      const resolved = model.byId.get(id);
      const canonicalId = resolved?.id || id;
      uiState.investigateSelectedId = canonicalId;
      uiState.investigateAnchor = null;
      wrap.querySelectorAll?.("[data-item-id]")?.forEach?.((node) => {
        node.classList?.toggle?.("selected", node.dataset.itemId === canonicalId);
      });
      onInspectSelect?.(canonicalId, false);
    };

    // Header
    wrap.appendChild(
      el("div", { className: "bench-top" }, [
        el("div", {}, [
          el("div", { className: "bench-kicker", textContent: `Laboratório / Investigações / ${model.spaceId}` }),
          el("h1", { className: "bench-title", textContent: model.title }),
          el("div", { className: "muted-small", textContent: model.subtitle }),
        ]),
        el("div", { className: "bench-top-actions" }, [
          el("span", { className: "bench-pill", textContent: "Análise constituída" }),
          el("button", {
            type: "button",
            className: "bench-secondary-btn",
            textContent: "Nova investigação a partir desta",
            onClick: () => onNewRequestFromAnalysis(activeInvestigation),
          }),
        ]),
      ])
    );

    // 4 KPI Stats
    wrap.appendChild(
      el("div", { className: "bench-stats" }, [
        el("div", { className: "bench-stat" }, [
          el("b", { textContent: String(model.assertions.length) }),
          "Afirmações",
        ]),
        el("div", { className: "bench-stat" }, [
          el("b", { textContent: String(model.findings.length) }),
          "Achados candidatos",
        ]),
        el("div", { className: "bench-stat" }, [
          el("b", { textContent: String(model.openQuestions.length) }),
          "Questões abertas",
        ]),
        el("div", { className: "bench-stat" }, [
          el("b", { textContent: String(model.primarySources.length) }),
          model.primarySources.length === 1 ? "Fonte primária" : "Fontes primárias",
        ]),
      ])
    );

    if (sidebarNavContainer) {
      renderBenchSidebarNav(sidebarNavContainer, sidebarNavKicker, {
        activeInvestigation,
        activeTab: "research",
        uiState,
        onSelectSubtab: switchSubtab,
      });
    } else {
      // Fallback sub-navigation bar when rendered standalone (e.g., headless tests without sidebar nav)
      const navItems = [
        ["overview", "Bancada", ""],
        ["findings", "Achados", String(model.findings.length)],
        ["assertions", "Afirmações", String(model.assertions.length)],
        ["relations", "Relações", String(model.analyticalRelations.length)],
        ["questions", "Questões", String(model.openQuestions.length)],
        ["limitations", "Limitações", String(model.limitations.length)],
        ["source", model.primarySources.length === 1 ? "Fonte original" : "Fontes originais", String(model.primarySources.length)],
        ["technical", "Estrutura técnica", ""],
        ["requests", "Solicitações", String((requests || []).length)],
      ];

      wrap.appendChild(
        el(
          "div",
          { className: "bench-subnav" },
          navItems.map(([id, label, count]) =>
            el(
              "button",
              {
                type: "button",
                className: `bench-subnav-btn${subtab === id ? " active" : ""}`,
                onClick: () => switchSubtab(id),
              },
              [
                label,
                count ? el("span", { className: "muted-small", style: subtab === id ? "color:#dceeed" : "", textContent: count }) : null,
              ]
            )
          )
        )
      );
    }

    const body = el("div");
    wrap.appendChild(body);

    const makeLinkBtn = (id, text) =>
      el("button", {
        type: "button",
        className: "bench-link",
        textContent: text,
        onClick: () => selectItem(id),
      });

    const makeListRow = (item) =>
      el(
        "button",
        {
          type: "button",
          className: `bench-listrow${selectedId === item.id ? " selected" : ""}`,
          dataset: { itemId: item.id },
          onClick: () => selectItem(item.id),
        },
        [
          el("div", {
            className: "bench-meta",
            textContent: `${item.local_id || item.id} · ${P.kindLabel(item)}`,
          }),
          el("div", { textContent: P.itemTitle(item) }),
        ]
      );

    const makeFindingCard = (f) => {
      const supCount = (f.supported_assertion_ids || []).length;
      return el(
        "article",
        {
          className: `bench-card selectable${selectedId === f.id ? " selected" : ""}`,
          dataset: { itemId: f.id },
          tabIndex: 0,
          onClick: () => selectItem(f.id),
          onKeydown: (ev) => {
            if (ev.key === "Enter") selectItem(f.id);
          },
        },
        [
          el("span", {
            className: `bench-pill${P.isAmberKind(f) ? " amber" : ""}`,
            textContent: P.kindLabel(f),
          }),
          el("h3", { textContent: f.title }),
          el("div", { className: "bench-steps" }, [
            el("div", { className: "bench-step" }, [el("b", { textContent: "Antecedente" }), f.antecedent_state || "—"]),
            el("div", { className: "bench-arr", textContent: "→" }),
            el("div", { className: "bench-step" }, [el("b", { textContent: "Processo" }), f.process || "—"]),
            el("div", { className: "bench-arr", textContent: "→" }),
            el("div", { className: "bench-step" }, [el("b", { textContent: "Estado resultante" }), f.resulting_state || "—"]),
          ]),
          f.support_summary ? el("p", { className: "muted-small", textContent: f.support_summary }) : null,
          el("div", { className: "bench-finding-foot" }, [
            el("span", { className: "muted-small", textContent: `${supCount} afirmações de suporte` }),
            el("span", { className: "bench-link", textContent: "Inspecionar evidências →" }),
          ]),
        ]
      );
    };

    if (subtab === "overview") {
      body.appendChild(el("div", { className: "bench-note", textContent: model.epistemicNote }));
      body.appendChild(el("h2", { textContent: "Achados em elaboração" }));
      if (model.findings.length === 0) {
        body.appendChild(
          el("p", {
            className: "muted",
            textContent: "Nenhum achado (transformação/Eureka) foi constituído para esta análise; consulte afirmações e questões abertas.",
          })
        );
      } else {
        for (const f of model.findings) {
          body.appendChild(makeFindingCard(f));
        }
      }

      if (model.timelineGroups.length > 0) {
        body.appendChild(el("h2", { textContent: "Temporalidade do relato" }));
        const tlCard = el("div", { className: "bench-card bench-timeline" });
        for (const grp of model.timelineGroups) {
          tlCard.appendChild(el("strong", { textContent: grp.label }));
          const p = el("p");
          grp.items.forEach((it, idx) => {
            if (idx > 0) p.appendChild(document.createTextNode(" · "));
            p.appendChild(makeLinkBtn(it.id, it.label));
          });
          tlCard.appendChild(p);
        }
        body.appendChild(tlCard);
      }

      if (model.openQuestions.length > 0) {
        body.appendChild(el("h2", { textContent: "Questões para a próxima investigação" }));
        for (const q of model.openQuestions.slice(0, 5)) {
          body.appendChild(makeListRow(q));
        }
        body.appendChild(
          el("button", {
            type: "button",
            className: "bench-link",
            textContent: `Ver todas as ${model.openQuestions.length} questões →`,
            onClick: () => switchSubtab("questions"),
          })
        );
      }
    } else if (subtab === "findings") {
      body.appendChild(el("h2", { textContent: "Transformações e candidatos a Eureka" }));
      if (model.findings.length === 0) {
        body.appendChild(el("p", { className: "muted", textContent: "Nenhum achado constituído." }));
      } else {
        for (const f of model.findings) body.appendChild(makeFindingCard(f));
      }
    } else if (subtab === "relations") {
      body.appendChild(el("h2", { textContent: "Relações analíticas" }));
      body.appendChild(
        el("p", { className: "muted-small", textContent: "As setas indicam orientação registrada no conhecimento, não causalidade comprovada." })
      );
      if (model.analyticalRelations.length === 0) {
        body.appendChild(el("p", { className: "muted", textContent: "Nenhuma relação analítica registrada." }));
      } else {
        for (const r of model.analyticalRelations) {
          const srcItem = model.byId.get(r.source_id);
          const tgtItem = model.byId.get(r.target_id);
          body.appendChild(
            el("div", { className: `bench-card${selectedId === r.id ? " selected" : ""}`, dataset: { itemId: r.id } }, [
              el("div", { className: "bench-rel" }, [
                el("button", {
                  type: "button",
                  className: "bench-listrow",
                  textContent: P.itemTitle(srcItem) !== "—" ? P.itemTitle(srcItem) : r.source_id,
                  onClick: () => selectItem(srcItem?.id || r.source_id),
                }),
                el("div", { className: "bench-rel-edge" }, [
                  String(r.kind || "").replaceAll("_", " "),
                  el("br"),
                  r.origin === "explicit" ? "────→" : "┄┄┄→",
                ]),
                el("button", {
                  type: "button",
                  className: "bench-listrow",
                  textContent: P.itemTitle(tgtItem) !== "—" ? P.itemTitle(tgtItem) : r.target_id,
                  onClick: () => selectItem(tgtItem?.id || r.target_id),
                }),
              ]),
              el("span", { className: "bench-pill", textContent: P.kindLabel(r) }),
              r.notes ? el("p", { textContent: r.notes }) : null,
              makeLinkBtn(r.id, "Inspecionar relação e evidências →"),
            ])
          );
        }
      }
      if (model.findings.length > 0) {
        body.appendChild(el("h2", { textContent: "Relações de suporte aos achados" }));
        for (const f of model.findings) {
          const links = el("p");
          (f.supported_assertion_ids || []).forEach((aid, idx) => {
            if (idx > 0) links.appendChild(document.createTextNode(" · "));
            const aObj = model.byId.get(aid);
            links.appendChild(
              makeLinkBtn(aObj?.id || aid, `${aObj?.local_id || aid} · ${P.kindLabel(aObj)}`)
            );
          });
          body.appendChild(el("div", { className: "bench-card" }, [el("strong", { textContent: f.title }), links]));
        }
      }
    } else if (subtab === "source") {
      body.appendChild(el("h2", { textContent: "Materialidade primária" }));
      const activeRec =
        uiState.investigateAnchor?.record_id || model.primarySources[0]?.record_id || "";
      const activeSrc = model.sourceByRecordId.get(activeRec) || model.primarySources[0];
      if (!activeSrc) {
        body.appendChild(el("p", { className: "muted", textContent: "Nenhuma fonte primária recuperada." }));
      } else {
        const srcCard = el("div", { className: "bench-card" });
        if (model.primarySources.length > 1) {
          srcCard.appendChild(
            el(
              "div",
              { className: "source-tabs" },
              model.primarySources.map((ps) =>
                el("button", {
                  type: "button",
                  className: `constituent-pill${ps.record_id === activeSrc.record_id ? " active" : ""}`,
                  textContent: ps.original_filename || ps.record_id,
                  onClick: () => {
                    uiState.investigateAnchor = { record_id: ps.record_id };
                    onInspectSelect?.(uiState.investigateSelectedId, true);
                  },
                })
              )
            )
          );
        }
        srcCard.appendChild(
          el("div", {
            className: "bench-meta",
            textContent: `${activeSrc.original_filename || activeSrc.record_id} · ${activeSrc.record_id} · texto original UTF-8`,
          })
        );
        const hl =
          uiState.investigateAnchor && uiState.investigateAnchor.record_id === activeSrc.record_id
            ? uiState.investigateAnchor
            : null;
        srcCard.appendChild(P.renderMarkedText(el, activeSrc.text_utf8 || "", hl));
        const shaDetails = el("details", {}, [
          el("summary", { textContent: "SHA-256 exato" }),
          el("div", { className: "mono muted-small", style: "overflow-wrap:anywhere;margin-top:6px", textContent: activeSrc.sha256 || "—" }),
        ]);
        srcCard.appendChild(shaDetails);
        body.appendChild(srcCard);
      }
    } else if (subtab === "technical") {
      body.appendChild(el("h2", { className: "bench-h2", textContent: "Representação estrutural no RRS-K" }));
      const rc = model.resourceCounts;
      const techCard = el("div", { className: "bench-card" }, [
        el("h3", { textContent: `Espaço ${model.stateId || model.spaceId}` }),
        model.metadata?.objective
          ? el("p", {
              className: "muted-small",
              textContent: `Objetivo registrado da solicitação: ${model.metadata.objective}`,
            })
          : null,
        el("p", {
          textContent: `${rc.identities} identidades · ${rc.descriptors} descritores (âncoras de evidência verificadas em bytes UTF-8) · ${rc.relations} relações (${rc.analyticalRelations} analíticas + ${rc.supportRelations} de suporte) · ${rc.materialities} materialidades · ${rc.contexts} contexto(s).`,
        }),
        el("p", {
          className: "muted-small",
          textContent: `Cobertura total de âncoras indexadas: ${model.anchorStats.total} (${model.anchorStats.assertions} nas afirmações + ${model.anchorStats.relations} nas relações analíticas).`,
        }),
        el("div", { className: "toolbar-group" }, [
          el("button", {
            type: "button",
            className: "btn btn-sm",
            textContent: "Abrir na Rede",
            onClick: () => onOpenSpace(model.spaceId, "network"),
          }),
          el("button", {
            type: "button",
            className: "btn btn-secondary btn-sm",
            textContent: "Abrir na Matriz",
            onClick: () => onOpenSpace(model.spaceId, "matrix"),
          }),
          el("button", {
            type: "button",
            className: "btn btn-secondary btn-sm",
            textContent: "Abrir em Descritores",
            onClick: () => onOpenSpace(model.spaceId, "descriptors"),
          }),
          el("button", {
            type: "button",
            className: "btn btn-ghost btn-sm",
            textContent: "Abrir na Trajetória",
            onClick: () => onOpenSpace(model.spaceId, "trajectory"),
          }),
        ]),
        el("details", {}, [
          el("summary", { textContent: "Proveniência do envelope e digest do estado" }),
          el("pre", {
            className: "pre-box",
            style: "margin-top:8px",
            textContent: JSON.stringify(
              {
                space_id: model.spaceId,
                state_id: model.stateId,
                state_digest: model.stateDigest,
                constituent_states: model.constituentStates,
                metadata: model.metadata,
              },
              null,
              2
            ),
          }),
        ]),
      ]);
      body.appendChild(techCard);
    } else {
      // assertions, questions, limitations
      const titleMap = {
        assertions: "Afirmações",
        questions: "Questões abertas",
        limitations: "Limitações",
      };
      body.appendChild(el("h2", { textContent: titleMap[subtab] || subtab }));

      const searchInput = el("input", {
        type: "search",
        placeholder: "Pesquisar no conteúdo…",
      });
      searchInput.value = uiState.investigateQuery || "";

      const epiSelect =
        subtab === "assertions"
          ? el("select", {}, [
              el("option", { value: "", textContent: "Todas as classes epistêmicas" }),
              ...Object.entries(P.EPISTEMIC_CLASSES).map(([k, v]) => el("option", { value: k, textContent: v })),
            ])
          : null;
      if (epiSelect) epiSelect.value = uiState.investigateEpiFilter || "";

      const srcSelect =
        subtab === "assertions" && model.primarySources.length > 1
          ? el("select", {}, [
              el("option", { value: "", textContent: "Todas as fontes" }),
              ...model.primarySources.map((ps) =>
                el("option", { value: ps.record_id, textContent: ps.original_filename || ps.record_id })
              ),
            ])
          : null;
      if (srcSelect) srcSelect.value = uiState.investigateSourceFilter || "";

      const listContainer = el("div");
      const baseList =
        subtab === "questions"
          ? model.openQuestions
          : subtab === "limitations"
          ? model.limitations
          : model.assertions;

      const renderFilteredList = () => {
        const q = (uiState.investigateQuery || "").trim().toLowerCase();
        const ef = subtab === "assertions" ? uiState.investigateEpiFilter || "" : "";
        const sf = subtab === "assertions" ? uiState.investigateSourceFilter || "" : "";
        const filtered = baseList.filter((item) => {
          if (ef && item.epistemic_class !== ef) return false;
          if (sf && !(item.source_record_ids || []).includes(sf)) return false;
          if (q && !JSON.stringify(item).toLowerCase().includes(q)) return false;
          return true;
        });
        listContainer.replaceChildren(
          ...(filtered.length > 0
            ? filtered.map(makeListRow)
            : [el("p", { className: "muted", textContent: "Nenhum resultado para o filtro atual." })])
        );
      };

      searchInput.addEventListener("input", () => {
        uiState.investigateQuery = searchInput.value;
        renderFilteredList();
      });
      if (epiSelect) {
        epiSelect.addEventListener("change", () => {
          uiState.investigateEpiFilter = epiSelect.value;
          renderFilteredList();
        });
      }
      if (srcSelect) {
        srcSelect.addEventListener("change", () => {
          uiState.investigateSourceFilter = srcSelect.value;
          renderFilteredList();
        });
      }

      const tb = el("div", { className: "bench-toolbar" }, [searchInput]);
      if (epiSelect) tb.appendChild(epiSelect);
      if (srcSelect) tb.appendChild(srcSelect);
      body.appendChild(tb);
      renderFilteredList();
      body.appendChild(listContainer);
    }

    wrap.appendChild(
      el("div", {
        className: "bench-footer",
        textContent:
          "As sínteses, classificações visuais e agrupamentos acima são projeções de trabalho intelectual sobre os recursos constituídos e verificados no RRS-K.",
      })
    );

    container.replaceChildren(wrap);
  }

  function renderInvestigativeInspector(container, ctx) {
    const P = window.RRSWProjection;
    const { activeInvestigation, uiState, onInspectSelect } = ctx;
    if (!activeInvestigation || !activeInvestigation.ok) {
      container.replaceChildren(el("p", { className: "muted", textContent: "Nenhuma investigação ativa." }));
      return;
    }

    const model = P.buildInvestigationModel(activeInvestigation);
    const selected =
      model.byId.get(uiState.investigateSelectedId) || model.findings[0] || model.assertions[0];
    if (!selected) {
      container.replaceChildren(el("p", { className: "muted", textContent: "Selecione um achado, afirmação ou relação." }));
      return;
    }
    uiState.investigateSelectedId = selected.id;

    const nodes = [
      el("div", {
        className: "bench-kicker",
        textContent: `Inspeção investigativa · ${selected.local_id || selected.id}`,
      }),
      el("h2", { style: "margin:8px 0 10px;font-size:17px;color:var(--navy)", textContent: P.itemTitle(selected) }),
      el("span", {
        className: `bench-pill${P.isAmberKind(selected) ? " amber" : ""}`,
        textContent: P.kindLabel(selected),
      }),
    ];

    if (selected.support_summary) {
      nodes.push(el("p", { textContent: selected.support_summary }));
    }

    const fieldLabels = [
      ["conditions", "Condicionantes"],
      ["triggers", "Desencadeadores"],
      ["mechanisms", "Mecanismos"],
      ["alternative_explanations", "Explicações alternativas"],
      ["gaps", "Lacunas"],
      ["notes", "Observações"],
      ["temporality", "Temporalidade"],
      ["rationale", "Justificativa"],
      ["scope", "Escopo"],
    ];
    for (const [k, label] of fieldLabels) {
      if (selected[k]) {
        nodes.push(el("h4", { className: "inspect-field-title", textContent: label }));
        nodes.push(el("p", { style: "margin:2px 0 8px", textContent: selected[k] }));
      }
    }
    if (Array.isArray(selected.subjects) && selected.subjects.length > 0) {
      nodes.push(el("h4", { className: "inspect-field-title", textContent: "Sujeitos" }));
      nodes.push(el("p", { style: "margin:2px 0 8px", textContent: selected.subjects.join(", ") }));
    }
    if (Array.isArray(selected.objects) && selected.objects.length > 0) {
      nodes.push(el("h4", { className: "inspect-field-title", textContent: "Objetos" }));
      nodes.push(el("p", { style: "margin:2px 0 8px", textContent: selected.objects.join(", ") }));
    }

    const makeNavBtn = (targetId, label) =>
      el("button", {
        type: "button",
        className: "bench-link",
        textContent: label,
        onClick: () => {
          uiState.investigateAnchor = null;
          onInspectSelect?.(targetId, true);
        },
      });

    if (Array.isArray(selected.supported_assertion_ids) && selected.supported_assertion_ids.length > 0) {
      nodes.push(el("h4", { className: "inspect-field-title", textContent: "Afirmações de suporte" }));
      for (const sid of selected.supported_assertion_ids) {
        const aObj = model.byId.get(sid);
        nodes.push(
          el("div", { style: "margin:4px 0 8px" }, [
            makeNavBtn(aObj?.id || sid, P.itemTitle(aObj) !== "—" ? P.itemTitle(aObj) : sid),
            el("div", { className: "bench-meta", textContent: `${aObj?.local_id || sid} · ${P.kindLabel(aObj)}` }),
          ])
        );
      }
    }

    if (Array.isArray(selected.related_ids) && selected.related_ids.length > 0) {
      nodes.push(el("h4", { className: "inspect-field-title", textContent: "Recursos relacionados" }));
      for (const rid of selected.related_ids) {
        const rObj = model.byId.get(rid);
        nodes.push(
          el("div", { style: "margin:3px 0" }, [
            makeNavBtn(rObj?.id || rid, `${rObj?.local_id || rid} · ${P.itemTitle(rObj)}`),
          ])
        );
      }
    }

    if (selected.source_id && selected.target_id) {
      const sObj = model.byId.get(selected.source_id);
      const tObj = model.byId.get(selected.target_id);
      nodes.push(el("h4", { className: "inspect-field-title", textContent: "Extremos da relação" }));
      nodes.push(
        el("div", {}, [
          makeNavBtn(sObj?.id || selected.source_id, P.itemTitle(sObj) !== "—" ? P.itemTitle(sObj) : selected.source_id),
          el("div", { className: "bench-meta", textContent: `→ ${selected.kind}` }),
          makeNavBtn(tObj?.id || selected.target_id, P.itemTitle(tObj) !== "—" ? P.itemTitle(tObj) : selected.target_id),
        ])
      );
    }

    const sourceInspectBox = el("div", { id: "source-inspect" });
    const renderSourceLocate = (anchor) => {
      uiState.investigateAnchor = anchor;
      const src = model.sourceByRecordId.get(anchor.record_id) || model.primarySources[0];
      if (!src) return;
      const markedNode = P.renderMarkedText(el, src.text_utf8 || "", anchor);
      sourceInspectBox.replaceChildren(
        el("div", { className: "bench-hr" }),
        el("h4", {
          className: "inspect-field-title",
          textContent: `Transcrição integral · trecho localizado (${src.original_filename || src.record_id})`,
        }),
        markedNode
      );
      const hitEl = markedNode.querySelector?.("mark") || sourceInspectBox.querySelector?.("mark");
      hitEl?.scrollIntoView?.({ block: "center", behavior: "smooth" });
    };

    const makeQuoteBox = (anc) =>
      el("div", { className: "bench-quote" }, [
        `“${anc.quote}”`,
        el("div", {}, [
          el("button", {
            type: "button",
            className: "bench-link anchor-chip",
            textContent: `⚓ Localizar na transcrição →`,
            onClick: () => renderSourceLocate(anc),
          }),
        ]),
      ]);

    const isFinding = selected._itemType === "finding" || Array.isArray(selected.supported_assertion_ids);
    nodes.push(
      el("h4", {
        className: "inspect-field-title",
        textContent: isFinding ? "Evidências por afirmação de suporte" : "Evidências",
      })
    );

    if (isFinding && (selected.supported_assertion_ids || []).length > 0) {
      for (const sid of selected.supported_assertion_ids) {
        const aObj = model.byId.get(sid);
        if (!aObj) continue;
        nodes.push(
          el("div", {
            className: "bench-meta",
            textContent: `${aObj.local_id || aObj.id} · ${P.kindLabel(aObj)}`,
          })
        );
        for (const anc of aObj.anchors || []) {
          nodes.push(makeQuoteBox(anc));
        }
      }
    } else if ((selected.anchors || []).length > 0) {
      for (const anc of selected.anchors) {
        nodes.push(makeQuoteBox(anc));
      }
    } else {
      nodes.push(
        el("p", {
          className: "muted-small",
          textContent: "Sem citação direta neste recurso; consultar afirmações vinculadas quando disponíveis.",
        })
      );
    }

    if (uiState.investigateAnchor && uiState.investigateAnchor.quote) {
      renderSourceLocate(uiState.investigateAnchor);
    }
    nodes.push(sourceInspectBox);
    container.replaceChildren(...nodes);
  }

  window.RRSWViews = {
    el,
    truncate,
    getIdentityLabel,
    getDescriptorsFor,
    getResourceOrigins,
    getPrimaryOrigin,
    renderNetworkView,
    renderMatrixView,
    renderDescriptorsView,
    renderTrajectoryView,
    renderCompareView,
    renderIngestView,
    renderArchiveView,
    renderResearchView,
    renderBenchSidebarNav,
    renderInvestigativeInspector,
  };
})();
