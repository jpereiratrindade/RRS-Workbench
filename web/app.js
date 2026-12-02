(() => {
  "use strict";

  const Api = window.RRSWApi;
  const Views = window.RRSWViews;
  const { el, truncate, getIdentityLabel, getDescriptorsFor, getResourceOrigins } = Views;

  const appState = {
    info: null,
    spaces: [],
    activeSpaceId: null,
    activeHeadStateId: null,
    activeState: null,
    trajectory: [],
    activeTab: "network",
    selection: null,
    provenanceCache: new Map(),
    constituentFilterSpace: null,
    constituentFilterIds: null,
    uiState: {
      networkSearch: "",
      showEdgeLabels: false,
      showCorrespondences: true,
      viewport: { x: 0, y: 0, scale: 1 },
      nodePositions: new Map(),
      matrixMode: "relations",
      descriptorDimension: "",
      descriptorStatus: "active",
      descriptorSearch: "",
      compareLeftId: "",
      compareRightId: "",
      compareStates: new Map(),
    },
  };

  const dom = {
    connBadge: document.getElementById("conn-badge"),
    connText: document.getElementById("conn-text"),
    upstreamForm: document.getElementById("upstream-form"),
    upstreamInput: document.getElementById("upstream-input"),
    adapterMode: document.getElementById("adapter-mode"),
    workbenchVersion: document.getElementById("workbench-version"),
    verifyBtn: document.getElementById("verify-btn"),
    refreshBtn: document.getElementById("refresh-btn"),
    spacesList: document.getElementById("spaces-list"),
    exportBundleBtn: document.getElementById("export-bundle-btn"),
    importBundleInput: document.getElementById("import-bundle-input"),
    activeSpaceLabel: document.getElementById("active-space-label"),
    activeStateBadge: document.getElementById("active-state-badge"),
    historicalBadge: document.getElementById("historical-badge"),
    backToHeadBtn: document.getElementById("back-to-head-btn"),
    activeDigest: document.getElementById("active-digest"),
    copyDigestBtn: document.getElementById("copy-digest-btn"),
    stateCounters: document.getElementById("state-counters"),
    constituentsBar: document.getElementById("constituents-bar"),
    constituentsPills: document.getElementById("constituents-pills"),
    tabBtns: Array.from(document.querySelectorAll(".tab-btn")),
    mainStage: document.getElementById("main-stage"),
    revisionBar: document.getElementById("revision-bar"),
    revisionPills: document.getElementById("revision-pills"),
    inspectorBody: document.getElementById("inspector-body"),
    clearSelectionBtn: document.getElementById("clear-selection-btn"),
    notice: document.getElementById("notice"),
    modal: document.getElementById("modal"),
    modalTitle: document.getElementById("modal-title"),
    modalBody: document.getElementById("modal-body"),
    modalCloseBtn: document.getElementById("modal-close-btn"),
  };

  let noticeTimer = null;
  function showNotice(message, isError = false) {
    if (noticeTimer) clearTimeout(noticeTimer);
    dom.notice.textContent = message;
    dom.notice.className = `notice${isError ? " error" : ""}`;
    dom.notice.hidden = false;
    noticeTimer = setTimeout(() => {
      dom.notice.hidden = true;
    }, 4800);
  }

  function setConnectionStatus(ok, label) {
    dom.connBadge.className = `status-pill ${ok ? "status-ok" : "status-err"}`;
    dom.connText.textContent = label;
  }

  function openModal(title, contentNodes) {
    dom.modalTitle.textContent = title;
    dom.modalBody.replaceChildren(...(Array.isArray(contentNodes) ? contentNodes : [contentNodes]));
    dom.modal.showModal();
  }

  function renderSpacesList() {
    dom.spacesList.innerHTML = "";
    if (appState.spaces.length === 0) {
      dom.spacesList.appendChild(
        el("li", { className: "muted-small", textContent: "Nenhum espaço encontrado no store." })
      );
      return;
    }

    for (const sp of appState.spaces) {
      const revTag = sp.head_state_id.includes("@")
        ? sp.head_state_id.split("@").pop()
        : `r${sp.revisions}`;
      const btn = el(
        "button",
        {
          type: "button",
          className: `space-item-btn${sp.space_id === appState.activeSpaceId ? " active" : ""}`,
          onClick: () => selectSpace(sp.space_id),
        },
        [
          el("span", { className: "space-item-name", textContent: sp.space_id }),
          el("span", { className: "space-item-rev", textContent: revTag }),
        ]
      );
      dom.spacesList.appendChild(el("li", {}, btn));
    }
  }

  function renderHeader() {
    const st = appState.activeState;
    if (!st) {
      dom.activeSpaceLabel.textContent = "Nenhum espaço selecionado";
      dom.activeStateBadge.hidden = true;
      dom.historicalBadge.hidden = true;
      dom.backToHeadBtn.hidden = true;
      dom.activeDigest.textContent = "—";
      dom.copyDigestBtn.hidden = true;
      dom.stateCounters.innerHTML = "";
      dom.constituentsBar.hidden = true;
      dom.exportBundleBtn.disabled = true;
      return;
    }

    const isHistorical =
      appState.activeHeadStateId && st.state_id !== appState.activeHeadStateId;

    dom.activeSpaceLabel.textContent = st.space_id;
    dom.activeStateBadge.textContent = st.state_id;
    dom.activeStateBadge.hidden = false;
    dom.historicalBadge.hidden = !isHistorical;
    dom.backToHeadBtn.hidden = !isHistorical;

    dom.activeDigest.textContent = truncate(st.state_digest, 24);
    dom.activeDigest.title = st.state_digest;
    dom.copyDigestBtn.hidden = false;
    dom.exportBundleBtn.disabled = false;

    const counters = [
      ["identidades", (st.identities || []).length],
      ["descritores", (st.descriptors || []).length],
      ["relações", (st.relations || []).length],
      ["correspondências", (st.correspondences || []).length],
      ["materialidades", (st.materialities || []).length],
      ["contextos", (st.contexts || []).length],
    ];
    dom.stateCounters.replaceChildren(
      ...counters.map(([label, count]) =>
        el("span", { className: "counter-chip" }, [el("strong", { textContent: String(count) }), ` ${label}`])
      )
    );

    const constituentStates = st.constituent_states || [];
    if (constituentStates.length > 0) {
      const originSpaces = constituentStates.map((cs) => cs.split("@")[0]);
      const pills = [
        el("button", {
          type: "button",
          className: `constituent-pill${appState.constituentFilterSpace === null ? " active" : ""}`,
          textContent: "Todos os constituintes",
          onClick: () => setConstituentFilter(null),
        }),
        ...originSpaces.map((originSpaceId, idx) =>
          el("button", {
            type: "button",
            className: `constituent-pill${
              appState.constituentFilterSpace === originSpaceId ? " active" : ""
            }`,
            textContent: `${originSpaceId} (${constituentStates[idx]})`,
            onClick: () => setConstituentFilter(originSpaceId),
          })
        ),
      ];
      dom.constituentsPills.replaceChildren(...pills);
      dom.constituentsBar.hidden = false;
    } else {
      dom.constituentsBar.hidden = true;
    }
  }

  function renderRevisionBar() {
    if (!appState.activeState || appState.trajectory.length === 0) {
      dom.revisionBar.hidden = true;
      return;
    }

    dom.revisionBar.hidden = false;
    dom.revisionPills.replaceChildren(
      ...appState.trajectory.map((item) =>
        el("button", {
          type: "button",
          className: `rev-pill${item.state_id === appState.activeState.state_id ? " active" : ""}`,
          textContent: `r${item.revision}`,
          title: `${item.state_id} · ${item.operation}`,
          onClick: () => loadStateById(item.state_id),
        })
      )
    );
  }

  function selectResource(sel) {
    appState.selection = sel;
    renderStage();
    renderInspector();
  }

  function renderActiveTabButtons() {
    for (const btn of dom.tabBtns) {
      btn.classList.toggle("active", btn.dataset.tab === appState.activeTab);
    }
  }

  function renderStage() {
    renderActiveTabButtons();

    if (!appState.activeState) {
      dom.mainStage.replaceChildren(
        el("div", { className: "empty-stage" }, [
          el("h2", { textContent: "Nenhum espaço carregado" }),
          el("p", {
            textContent: "Conecte-se a uma instância do RRS-K e escolha um espaço na barra lateral.",
          }),
        ])
      );
      return;
    }

    const ctx = {
      state: appState.activeState,
      spaces: appState.spaces,
      trajectory: appState.trajectory,
      uiState: appState.uiState,
      selection: appState.selection,
      constituentFilterIds: appState.constituentFilterIds,
      onSelect: (sel) => selectResource(sel),
      onSelectRevision: (stateId) => loadStateById(stateId),
      onSelectCompare: (leftId, rightId) => ensureCompareStates(leftId, rightId),
    };

    if (appState.activeTab === "network") {
      Views.renderNetworkView(dom.mainStage, ctx);
    } else if (appState.activeTab === "matrix") {
      Views.renderMatrixView(dom.mainStage, ctx);
    } else if (appState.activeTab === "descriptors") {
      Views.renderDescriptorsView(dom.mainStage, ctx);
    } else if (appState.activeTab === "trajectory") {
      Views.renderTrajectoryView(dom.mainStage, ctx);
    } else if (appState.activeTab === "compare") {
      Views.renderCompareView(dom.mainStage, ctx);
    }
  }

  function renderProvenanceSection(stateId, resourceId, container) {
    const cacheKey = `${stateId}::${resourceId}`;
    const card = el("div", { className: "inspector-card" }, [
      el("h4", { textContent: "Proveniência & Fundamentações" }),
    ]);

    const buildBody = (trace) => {
      const prov = trace.provenance || {};
      const kv = el("div", { className: "kv-grid" }, [
        el("span", { className: "kv-key", textContent: "Tipo" }),
        el("span", { className: "mono", textContent: trace.kind || "—" }),
        el("span", { className: "kv-key", textContent: "Método" }),
        el("span", { className: "mono", textContent: prov.method || "—" }),
        el("span", { className: "kv-key", textContent: "Elaborado por" }),
        el("span", { textContent: prov.elaborated_by || "—" }),
        el("span", { className: "kv-key", textContent: "Autorizado por" }),
        el("span", { textContent: prov.authorized_by || "—" }),
        el("span", { className: "kv-key", textContent: "Timestamp" }),
        el("span", { className: "mono", textContent: prov.timestamp || "—" }),
      ]);
      if (prov.rationale_ref) {
        kv.appendChild(el("span", { className: "kv-key", textContent: "Justificativa" }));
        kv.appendChild(el("span", { textContent: prov.rationale_ref }));
      }
      card.appendChild(kv);

      const origins = trace.origins || [];
      if (origins.length > 0) {
        card.appendChild(
          el("div", {}, [
            el("span", { className: "kv-key", textContent: "Origens:" }),
            " ",
            ...origins.map((o) =>
              el("span", { className: "tag mono", textContent: `${o.space_id} (${o.state_id})` })
            ),
          ])
        );
      }

      const mats = trace.resolved_materialities || [];
      card.appendChild(el("strong", { textContent: `Materialidades resolvidas (${mats.length})` }));
      if (mats.length === 0) {
        card.appendChild(el("p", { className: "muted-small", textContent: "Nenhuma materialidade direta." }));
      } else {
        card.appendChild(
          el(
            "ul",
            { className: "inspector-list" },
            mats.map((m) =>
              el("li", {}, [
                el("button", {
                  type: "button",
                  className: "link-btn mono",
                  textContent: m.id,
                  onClick: () => selectResource({ type: "materiality", id: m.id, data: m }),
                }),
                el("div", { className: "muted-small", textContent: `${m.kind} · ${m.locator}` }),
              ])
            )
          )
        );
      }
    };

    if (appState.provenanceCache.has(cacheKey)) {
      buildBody(appState.provenanceCache.get(cacheKey));
      container.appendChild(card);
      return;
    }

    const loading = el("p", { className: "muted-small", textContent: "Consultando proveniência no RRS-K…" });
    card.appendChild(loading);
    container.appendChild(card);

    Api.traceProvenance(stateId, resourceId)
      .then((trace) => {
        appState.provenanceCache.set(cacheKey, trace);
        loading.remove();
        buildBody(trace);
      })
      .catch((err) => {
        loading.textContent = `Erro ao consultar proveniência: ${err.message}`;
      });
  }

  function renderInspector() {
    const st = appState.activeState;
    const sel = appState.selection;
    dom.clearSelectionBtn.hidden = !sel;

    if (!st) {
      dom.inspectorBody.replaceChildren(
        el("p", { className: "muted", textContent: "Nenhum estado ativo para inspeção." })
      );
      return;
    }

    if (!sel) {
      const tr = st.transition || {};
      const stateCard = el("div", { className: "inspector-card" }, [
        el("h3", { textContent: st.state_id }),
        el("div", { className: "kv-grid" }, [
          el("span", { className: "kv-key", textContent: "Espaço" }),
          el("span", { className: "mono", textContent: st.space_id }),
          el("span", { className: "kv-key", textContent: "Revisão" }),
          el("span", { className: "mono", textContent: `r${st.revision}` }),
          el("span", { className: "kv-key", textContent: "Operação" }),
          el("span", { className: "mono", textContent: `${tr.operation || "—"} (seq #${tr.sequence ?? "—"})` }),
          el("span", { className: "kv-key", textContent: "Recurso afetado" }),
          el("span", { className: "mono", textContent: tr.affected_resource_id || "—" }),
          el("span", { className: "kv-key", textContent: "Pais" }),
          el("span", { className: "mono", textContent: (st.parent_state_ids || []).join(", ") || "—" }),
        ]),
      ]);

      const matsCard = el("div", { className: "inspector-card" }, [
        el("h4", { textContent: `Materialidades do estado (${(st.materialities || []).length})` }),
        el(
          "ul",
          { className: "inspector-list" },
          (st.materialities || []).map((m) =>
            el("li", {}, [
              el("button", {
                type: "button",
                className: "link-btn mono",
                textContent: m.id,
                onClick: () => selectResource({ type: "materiality", id: m.id, data: m }),
              }),
              el("div", { className: "muted-small", textContent: `${m.kind} · ${m.locator}` }),
            ])
          )
        ),
      ]);

      dom.inspectorBody.replaceChildren(stateCard, matsCard);
      return;
    }

    const cards = [];

    if (sel.type === "identity") {
      const ident = sel.data;
      const descs = getDescriptorsFor(st, ident.id);
      const outRels = (st.relations || []).filter((r) => r.source_id === ident.id);
      const inRels = (st.relations || []).filter((r) => r.target_id === ident.id);
      const corrs = (st.correspondences || []).filter(
        (c) => c.left_resource_id === ident.id || c.right_resource_id === ident.id
      );

      cards.push(
        el("div", { className: "inspector-card" }, [
          el("span", { className: "tag mono", textContent: `identidade · ${ident.id}` }),
          el("h3", { textContent: getIdentityLabel(st, ident.id) }),
          el("div", { className: "kv-grid" }, [
            el("span", { className: "kv-key", textContent: "Status" }),
            el("span", { className: "mono", textContent: ident.status }),
            el("span", { className: "kv-key", textContent: "Contexto" }),
            el("span", { className: "mono", textContent: ident.context_id || "—" }),
            el("span", { className: "kv-key", textContent: "Origens" }),
            el("span", { className: "mono", textContent: getResourceOrigins(st, ident.id).join(", ") }),
          ]),
        ])
      );

      cards.push(
        el("div", { className: "inspector-card" }, [
          el("h4", { textContent: `Descritores (${descs.length})` }),
          descs.length === 0
            ? el("p", { className: "muted-small", textContent: "Sem descritores." })
            : el(
                "ul",
                { className: "inspector-list" },
                descs.map((d) =>
                  el("li", {}, [
                    el("div", {}, [
                      el("strong", { className: "mono", textContent: d.dimension }),
                      " · ",
                      el("button", {
                        type: "button",
                        className: "link-btn mono",
                        textContent: d.id,
                        onClick: () => selectResource({ type: "descriptor", id: d.id, data: d }),
                      }),
                    ]),
                    el("div", { textContent: d.value }),
                    el("div", {
                      className: "muted-small mono",
                      textContent: `status: ${d.status}${d.supersedes ? ` · supersedes: ${d.supersedes}` : ""}`,
                    }),
                  ])
                )
              ),
        ])
      );

      cards.push(
        el("div", { className: "inspector-card" }, [
          el("h4", { textContent: `Relações (${outRels.length + inRels.length})` }),
          outRels.length + inRels.length === 0
            ? el("p", { className: "muted-small", textContent: "Nenhuma relação." })
            : el("ul", { className: "inspector-list" }, [
                ...outRels.map((r) =>
                  el("li", {}, [
                    el("button", {
                      type: "button",
                      className: "link-btn mono",
                      textContent: `→ ${r.target_id}`,
                      onClick: () => {
                        const target = (st.identities || []).find((i) => i.id === r.target_id);
                        if (target) selectResource({ type: "identity", id: target.id, data: target });
                      },
                    }),
                    el("div", { className: "muted-small", textContent: `${r.id}: ${r.kind}` }),
                  ])
                ),
                ...inRels.map((r) =>
                  el("li", {}, [
                    el("button", {
                      type: "button",
                      className: "link-btn mono",
                      textContent: `← ${r.source_id}`,
                      onClick: () => {
                        const src = (st.identities || []).find((i) => i.id === r.source_id);
                        if (src) selectResource({ type: "identity", id: src.id, data: src });
                      },
                    }),
                    el("div", { className: "muted-small", textContent: `${r.id}: ${r.kind}` }),
                  ])
                ),
              ]),
        ])
      );

      if (corrs.length > 0) {
        cards.push(
          el("div", { className: "inspector-card" }, [
            el("h4", { textContent: `Correspondências (${corrs.length})` }),
            el(
              "ul",
              { className: "inspector-list" },
              corrs.map((c) => {
                const otherId =
                  c.left_resource_id === ident.id ? c.right_resource_id : c.left_resource_id;
                return el("li", {}, [
                  el("button", {
                    type: "button",
                    className: "link-btn mono",
                    textContent: `↔ ${otherId}`,
                    onClick: () => selectResource({ type: "correspondence", id: c.id, data: c }),
                  }),
                  el("div", { className: "muted-small", textContent: `${c.id}: ${c.kind}` }),
                ]);
              })
            ),
          ])
        );
      }

      dom.inspectorBody.replaceChildren(...cards);
      renderProvenanceSection(st.state_id, ident.id, dom.inspectorBody);
      return;
    }

    if (sel.type === "relation") {
      const r = sel.data;
      cards.push(
        el("div", { className: "inspector-card" }, [
          el("span", { className: "tag mono", textContent: `relação · ${r.id}` }),
          el("h3", { textContent: r.kind }),
          el("div", { className: "kv-grid" }, [
            el("span", { className: "kv-key", textContent: "Origem" }),
            el("button", {
              type: "button",
              className: "link-btn mono",
              textContent: r.source_id,
              onClick: () => {
                const src = (st.identities || []).find((i) => i.id === r.source_id);
                if (src) selectResource({ type: "identity", id: src.id, data: src });
              },
            }),
            el("span", { className: "kv-key", textContent: "Destino" }),
            el("button", {
              type: "button",
              className: "link-btn mono",
              textContent: r.target_id,
              onClick: () => {
                const tgt = (st.identities || []).find((i) => i.id === r.target_id);
                if (tgt) selectResource({ type: "identity", id: tgt.id, data: tgt });
              },
            }),
            el("span", { className: "kv-key", textContent: "Status" }),
            el("span", { className: "mono", textContent: r.status }),
            el("span", { className: "kv-key", textContent: "Supersedes" }),
            el("span", { className: "mono", textContent: r.supersedes || "—" }),
          ]),
        ])
      );
      dom.inspectorBody.replaceChildren(...cards);
      renderProvenanceSection(st.state_id, r.id, dom.inspectorBody);
      return;
    }

    if (sel.type === "correspondence") {
      const c = sel.data;
      cards.push(
        el("div", { className: "inspector-card" }, [
          el("span", { className: "tag mono", textContent: `correspondência · ${c.id}` }),
          el("h3", { textContent: c.kind }),
          el("div", { className: "kv-grid" }, [
            el("span", { className: "kv-key", textContent: "Esquerda" }),
            el("button", {
              type: "button",
              className: "link-btn mono",
              textContent: `${c.left_resource_id} (${c.left_state_id})`,
              onClick: () => {
                const left = (st.identities || []).find((i) => i.id === c.left_resource_id);
                if (left) selectResource({ type: "identity", id: left.id, data: left });
              },
            }),
            el("span", { className: "kv-key", textContent: "Direita" }),
            el("button", {
              type: "button",
              className: "link-btn mono",
              textContent: `${c.right_resource_id} (${c.right_state_id})`,
              onClick: () => {
                const right = (st.identities || []).find((i) => i.id === c.right_resource_id);
                if (right) selectResource({ type: "identity", id: right.id, data: right });
              },
            }),
            el("span", { className: "kv-key", textContent: "Status" }),
            el("span", { className: "mono", textContent: c.status }),
          ]),
        ])
      );
      dom.inspectorBody.replaceChildren(...cards);
      renderProvenanceSection(st.state_id, c.id, dom.inspectorBody);
      return;
    }

    if (sel.type === "descriptor") {
      const d = sel.data;
      cards.push(
        el("div", { className: "inspector-card" }, [
          el("span", { className: "tag mono", textContent: `descritor · ${d.id}` }),
          el("h3", { textContent: d.dimension }),
          el("p", { textContent: d.value }),
          el("div", { className: "kv-grid" }, [
            el("span", { className: "kv-key", textContent: "Alvo" }),
            el("button", {
              type: "button",
              className: "link-btn mono",
              textContent: d.target_id,
              onClick: () => {
                const tgt = (st.identities || []).find((i) => i.id === d.target_id);
                if (tgt) selectResource({ type: "identity", id: tgt.id, data: tgt });
              },
            }),
            el("span", { className: "kv-key", textContent: "Status" }),
            el("span", { className: "mono", textContent: d.status }),
            el("span", { className: "kv-key", textContent: "Supersedes" }),
            el("span", { className: "mono", textContent: d.supersedes || "—" }),
          ]),
        ])
      );
      dom.inspectorBody.replaceChildren(...cards);
      renderProvenanceSection(st.state_id, d.id, dom.inspectorBody);
      return;
    }

    if (sel.type === "materiality") {
      const m = sel.data;
      const refs = [];
      for (const ident of st.identities || []) {
        if ((ident.provenance?.materiality_ids || []).includes(m.id)) {
          refs.push({ type: "identity", id: ident.id, data: ident });
        }
      }
      for (const rel of st.relations || []) {
        if ((rel.provenance?.materiality_ids || []).includes(m.id)) {
          refs.push({ type: "relation", id: rel.id, data: rel });
        }
      }

      cards.push(
        el("div", { className: "inspector-card" }, [
          el("span", { className: "tag mono", textContent: `materialidade · ${m.id}` }),
          el("h3", { textContent: m.kind }),
          el("div", { className: "kv-grid" }, [
            el("span", { className: "kv-key", textContent: "Locator" }),
            el("span", { className: "mono", textContent: m.locator }),
            el("span", { className: "kv-key", textContent: "Digest" }),
            el("span", { className: "mono", textContent: m.digest }),
          ]),
        ]),
        el("div", { className: "inspector-card" }, [
          el("h4", { textContent: `Referenciada por (${refs.length})` }),
          refs.length === 0
            ? el("p", { className: "muted-small", textContent: "Sem referências diretas neste recorte." })
            : el(
                "ul",
                { className: "inspector-list" },
                refs.map((ref) =>
                  el("li", {}, [
                    el("button", {
                      type: "button",
                      className: "link-btn mono",
                      textContent: `${ref.type}: ${ref.id}`,
                      onClick: () => selectResource(ref),
                    }),
                  ])
                )
              ),
        ])
      );
      dom.inspectorBody.replaceChildren(...cards);
      return;
    }

    if (sel.type === "shared-materialities") {
      const { left, right, materialityIds } = sel.data;
      const mats = (st.materialities || []).filter((m) => materialityIds.includes(m.id));
      cards.push(
        el("div", { className: "inspector-card" }, [
          el("h3", { textContent: `${left.id} ↔ ${right.id}` }),
          el("p", {
            className: "muted-small",
            textContent: "Materialidades compartilhadas na proveniência direta:",
          }),
          el(
            "ul",
            { className: "inspector-list" },
            mats.map((m) =>
              el("li", {}, [
                el("button", {
                  type: "button",
                  className: "link-btn mono",
                  textContent: m.id,
                  onClick: () => selectResource({ type: "materiality", id: m.id, data: m }),
                }),
                el("div", { className: "muted-small", textContent: `${m.kind} · ${m.locator}` }),
              ])
            )
          ),
        ])
      );
      dom.inspectorBody.replaceChildren(...cards);
    }
  }

  async function setConstituentFilter(originSpaceId) {
    appState.constituentFilterSpace = originSpaceId;
    if (!originSpaceId || !appState.activeState) {
      appState.constituentFilterIds = null;
      renderHeader();
      renderStage();
      return;
    }
    try {
      const res = await Api.projectConstituent(appState.activeState.state_id, originSpaceId);
      appState.constituentFilterIds = new Set(res.resource_ids || []);
      renderHeader();
      renderStage();
    } catch (err) {
      showNotice(`Falha ao projetar constituinte ${originSpaceId}: ${err.message}`, true);
    }
  }

  async function ensureCompareStates(leftId, rightId) {
    appState.uiState.compareLeftId = leftId;
    appState.uiState.compareRightId = rightId;
    renderStage();
    try {
      const fetches = [];
      for (const id of [leftId, rightId]) {
        if (id && !appState.uiState.compareStates.has(id)) {
          fetches.push(
            Api.getState(id).then((st) => {
              appState.uiState.compareStates.set(id, st);
            })
          );
        }
      }
      await Promise.all(fetches);
      if (appState.activeTab === "compare") {
        renderStage();
      }
    } catch (err) {
      showNotice(`Erro ao carregar estado para comparação: ${err.message}`, true);
    }
  }

  async function loadStateById(stateId) {
    try {
      const st = await Api.getState(stateId);
      appState.activeState = st;
      appState.selection = null;
      appState.constituentFilterSpace = null;
      appState.constituentFilterIds = null;
      renderHeader();
      renderRevisionBar();
      renderStage();
      renderInspector();
    } catch (err) {
      showNotice(`Erro ao carregar estado ${stateId}: ${err.message}`, true);
    }
  }

  async function selectSpace(spaceId) {
    appState.activeSpaceId = spaceId;
    const sp = appState.spaces.find((s) => s.space_id === spaceId);
    appState.activeHeadStateId = sp ? sp.head_state_id : null;
    appState.selection = null;
    appState.constituentFilterSpace = null;
    appState.constituentFilterIds = null;
    appState.uiState.descriptorDimension = "";
    renderSpacesList();

    try {
      const [st, trajRes] = await Promise.all([
        Api.getSpaceState(spaceId),
        Api.getTrajectory(spaceId),
      ]);
      appState.activeState = st;
      appState.trajectory = trajRes.trajectory || [];
      renderHeader();
      renderRevisionBar();
      renderStage();
      renderInspector();
    } catch (err) {
      showNotice(`Erro ao abrir espaço ${spaceId}: ${err.message}`, true);
    }
  }

  async function refreshSpacesAndHealth() {
    try {
      const [info, health] = await Promise.all([Api.getWorkbenchInfo(), Api.getHealth()]);
      appState.info = info;
      dom.upstreamInput.value = info.upstream_url;
      dom.adapterMode.textContent = `modo: ${info.mode}`;
      dom.workbenchVersion.textContent = `RRS-W v${info.version}`;
      setConnectionStatus(Boolean(health.ok), health.ok ? "Conectado" : "Instável");

      const spacesRes = await Api.listSpaces();
      appState.spaces = spacesRes.spaces || [];
      renderSpacesList();

      if (appState.spaces.length > 0) {
        const targetSpace = appState.spaces.some((s) => s.space_id === appState.activeSpaceId)
          ? appState.activeSpaceId
          : appState.spaces[0].space_id;
        await selectSpace(targetSpace);
      } else {
        appState.activeSpaceId = null;
        appState.activeState = null;
        appState.trajectory = [];
        renderHeader();
        renderRevisionBar();
        renderStage();
        renderInspector();
      }
    } catch (err) {
      setConnectionStatus(false, "Desconectado");
      showNotice(`Não foi possível conectar ao RRS-K: ${err.message}`, true);
    }
  }

  // Event bindings
  dom.upstreamForm.addEventListener("submit", async (ev) => {
    ev.preventDefault();
    const url = dom.upstreamInput.value.trim();
    if (!url) return;
    try {
      await Api.setUpstream(url);
      appState.provenanceCache.clear();
      appState.uiState.compareStates.clear();
      appState.uiState.nodePositions.clear();
      showNotice(`Conectado ao upstream ${url}`);
      await refreshSpacesAndHealth();
    } catch (err) {
      showNotice(`Falha ao trocar upstream: ${err.message}`, true);
    }
  });

  dom.refreshBtn.addEventListener("click", () => refreshSpacesAndHealth());

  dom.verifyBtn.addEventListener("click", async () => {
    try {
      const [verifyRes, migRes] = await Promise.all([Api.verifyStore(), Api.listMigrations()]);
      const summary = verifyRes.invariants?.summary || {};
      const rows = Object.entries(summary).map(([k, v]) =>
        el("span", { className: `tag ${v ? "tag-b" : "tag-a"}`, textContent: `${k}: ${v ? "OK" : "FALHA"}` })
      );
      openModal("Verificação do Store (RRS-K)", [
        el("div", { className: "kv-grid" }, [
          el("span", { className: "kv-key", textContent: "Status geral" }),
          el("strong", { textContent: verifyRes.ok ? "Íntegro (OK)" : "Violações detectadas" }),
          el("span", { className: "kv-key", textContent: "Store format" }),
          el("span", { className: "mono", textContent: verifyRes.store_format || "—" }),
          el("span", { className: "kv-key", textContent: "Digest scheme" }),
          el("span", { className: "mono", textContent: verifyRes.digest_scheme || "—" }),
          el("span", { className: "kv-key", textContent: "Replay" }),
          el("span", {
            className: "mono",
            textContent: `${verifyRes.replay?.deterministic_replay_ok ? "OK" : "FALHA"} (${
              verifyRes.replay?.transitions_replayed ?? 0
            } transições)`,
          }),
          el("span", { className: "kv-key", textContent: "Migrações" }),
          el("span", { className: "mono", textContent: String((migRes.migrations || []).length) }),
        ]),
        el("div", { className: "pill-list" }, rows),
        el("p", { className: "muted-small", textContent: verifyRes.verification_scope || "" }),
        el("pre", { className: "pre-box", textContent: JSON.stringify(verifyRes, null, 2) }),
      ]);
    } catch (err) {
      showNotice(`Erro ao verificar store: ${err.message}`, true);
    }
  });

  dom.exportBundleBtn.addEventListener("click", async () => {
    if (!appState.activeSpaceId) return;
    try {
      const bundle = await Api.exportSpaceBundle(appState.activeSpaceId);
      const blob = new Blob([JSON.stringify(bundle, null, 2)], { type: "application/json" });
      const url = URL.createObjectURL(blob);
      const a = document.createElement("a");
      a.href = url;
      a.download = `${appState.activeSpaceId}.bundle.json`;
      document.body.appendChild(a);
      a.click();
      a.remove();
      URL.revokeObjectURL(url);
      showNotice(`SpaceBundle exportado: ${appState.activeSpaceId}.bundle.json`);
    } catch (err) {
      showNotice(`Erro ao exportar SpaceBundle: ${err.message}`, true);
    }
  });

  dom.importBundleInput.addEventListener("change", async () => {
    const file = dom.importBundleInput.files?.[0];
    dom.importBundleInput.value = "";
    if (!file) return;
    try {
      const text = await file.text();
      const parsed = JSON.parse(text);
      const bundle = parsed.result && parsed.result.format ? parsed.result : parsed;
      const res = await Api.importSpaceBundle(bundle);
      showNotice(
        `SpaceBundle importado: ${res.root_space_id} (${res.applied_transitions} transições aplicadas)`
      );
      await refreshSpacesAndHealth();
    } catch (err) {
      openModal("Resultado da Importação de SpaceBundle", [
        el("p", {
          textContent: `O RRS-K rejeitou a importação (${err.code || err.status || "erro"}):`,
        }),
        el("pre", { className: "pre-box", textContent: err.message }),
      ]);
    }
  });

  dom.backToHeadBtn.addEventListener("click", () => {
    if (appState.activeHeadStateId) {
      loadStateById(appState.activeHeadStateId);
    }
  });

  dom.copyDigestBtn.addEventListener("click", async () => {
    if (!appState.activeState?.state_digest) return;
    try {
      await navigator.clipboard.writeText(appState.activeState.state_digest);
      showNotice("Digest SHA-256 copiado para a área de transferência.");
    } catch {
      showNotice(`Digest: ${appState.activeState.state_digest}`);
    }
  });

  dom.clearSelectionBtn.addEventListener("click", () => selectResource(null));

  dom.tabBtns.forEach((btn) => {
    btn.addEventListener("click", () => {
      appState.activeTab = btn.dataset.tab;
      if (appState.activeTab === "compare") {
        const leftId =
          appState.uiState.compareLeftId ||
          appState.spaces[0]?.head_state_id ||
          appState.activeState?.state_id ||
          "";
        const rightId =
          appState.uiState.compareRightId ||
          appState.spaces[1]?.head_state_id ||
          appState.spaces[0]?.head_state_id ||
          "";
        ensureCompareStates(leftId, rightId);
      } else {
        renderStage();
      }
    });
  });

  dom.modalCloseBtn.addEventListener("click", () => dom.modal.close());
  dom.modal.addEventListener("click", (ev) => {
    if (ev.target === dom.modal) dom.modal.close();
  });

  refreshSpacesAndHealth();
})();

