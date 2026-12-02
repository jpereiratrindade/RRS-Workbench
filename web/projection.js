(() => {
  "use strict";

  // Camada de Projeção Investigativa (somente leitura)
  // Projeta recursos constituídos no RRS-K para leitura e trabalho intelectual
  // sem alterar estados, identidades ou materialidades do kernel.

  const EPISTEMIC_CLASSES = {
    explicit_report: "Relato explícito",
    narrator_perception: "Percepção do narrador",
    analytical_inference: "Inferência analítica",
    hypothesis: "Hipótese",
    divergence: "Divergência",
  };

  const ROLE_COLORS = {
    explicit_report: "#17685d",
    narrator_perception: "#285363",
    analytical_inference: "#1a7dc4",
    hypothesis: "#946317",
    divergence: "#b43b3b",
    finding: "#087f8c",
    open_question: "#6b4fa1",
    limitation: "#5d707a",
  };

  function itemTitle(item) {
    if (!item) return "—";
    return (
      item.title ||
      item.content ||
      item.question ||
      item.description ||
      item.kind ||
      item.local_id ||
      item.id ||
      "—"
    );
  }

  function kindLabel(item) {
    if (!item) return "";
    if (item.epistemic_class && EPISTEMIC_CLASSES[item.epistemic_class]) {
      return EPISTEMIC_CLASSES[item.epistemic_class];
    }
    if (item.epistemic_class === "open_question" || Object.prototype.hasOwnProperty.call(item, "question")) {
      return "Questão aberta";
    }
    if (Object.prototype.hasOwnProperty.call(item, "description")) {
      return "Limitação";
    }
    if (item.kind === "transformation") return "Transformação relatada";
    if (item.kind === "eureka") return "Eureka candidato";
    if (item.kind === "actr_candidate") return "Candidato ACTR";
    if (item.kind === "hypothesis") return "Hipótese em elaboração";
    if (item.origin) {
      return item.origin === "explicit" ? "Relação explícita" : "Relação inferida";
    }
    return item.kind || "Recurso";
  }

  function isAmberKind(item) {
    if (!item) return false;
    return (
      item.kind === "eureka" ||
      item.kind === "actr_candidate" ||
      item.kind === "hypothesis" ||
      item.epistemic_class === "hypothesis" ||
      item.epistemic_class === "divergence"
    );
  }

  function truncateClean(text, maxLen = 64) {
    const s = String(text || "").trim().replace(/\s+/g, " ");
    if (!s || s.length <= maxLen) return s;
    const cut = s.slice(0, maxLen - 1);
    const space = cut.lastIndexOf(" ");
    return `${(space > 24 ? cut.slice(0, space) : cut).trim()}…`;
  }

  function deriveInvestigationTitle(meta, objective, findings, spaceId) {
    const explicit = (meta.title || "").trim();
    if (explicit) return explicit;
    const obj = (objective || "").trim();
    const startsInstructional = /^(Realizar|Elaborar|Executar|Proceder|Analisar)\s+/i.test(obj);
    if (obj && obj.length <= 68 && !startsInstructional) {
      return obj;
    }
    if (/socioecol[oó]gic/i.test(obj)) {
      return "Transformações socioecológicas";
    }
    if ((findings || []).some((f) => f.kind === "transformation")) {
      return "Transformações em investigação";
    }
    if ((findings || []).length > 0) {
      return truncateClean(findings[0].title, 64);
    }
    return `Investigação ${spaceId}`;
  }

  function buildEpistemicNote(inv, findings) {
    const srcCount = (inv.primary_sources || []).length;
    const fCount = findings.length;
    const eurekaCount = findings.filter((f) => f.kind === "eureka" || f.kind === "actr_candidate").length;
    const parts = [];
    parts.push(
      srcCount === 1
        ? "Uma fonte primária preservada no RRS-K."
        : `${srcCount} fontes primárias preservadas no RRS-K.`
    );
    if (fCount === 0) {
      parts.push("Nenhum achado causal ou Eureka constituído nesta etapa.");
    } else if (eurekaCount > 0) {
      parts.push("Nenhum Eureka confirmado; causalidade e recorrência não demonstradas.");
    }
    return parts.join(" ");
  }

  function buildTimelineGroups(assertions, openQuestions) {
    const byTemp = new Map();
    for (const a of assertions) {
      const label = (a.temporality || "").trim();
      if (!label) continue;
      if (!byTemp.has(label)) {
        byTemp.set(label, []);
      }
      byTemp.get(label).push({
        id: a.id,
        label: truncateClean(itemTitle(a), 64),
      });
    }
    const groups = Array.from(byTemp.entries()).map(([label, items]) => ({
      label,
      items: items.slice(0, 5),
    }));
    const futureQuestions = (openQuestions || []).slice(0, 2);
    if (groups.length > 0 && futureQuestions.length > 0) {
      groups.push({
        label: "Questões e desdobramentos em aberto",
        items: futureQuestions.map((q) => ({ id: q.id, label: truncateClean(itemTitle(q), 64) })),
      });
    }
    return groups;
  }

  function buildInvestigationModel(inv) {
    const assertions = inv.assertions || [];
    const findings = inv.findings || [];
    const allRelations = inv.relations || [];
    const analyticalRelations = allRelations.filter((r) => r.kind !== "supported_by");
    const supportRelations = allRelations.filter((r) => r.kind === "supported_by");
    const openQuestions = inv.open_questions || [];
    const limitations = inv.limitations || [];
    const primarySources = inv.primary_sources || [];

    const byId = new Map();
    const indexItem = (it, type) => {
      const normalized = { ...it, _itemType: type };
      if (normalized.id) byId.set(normalized.id, normalized);
      if (normalized.local_id) byId.set(normalized.local_id, normalized);
      return normalized;
    };

    const normAssertions = assertions.map((a) => indexItem(a, "assertion"));
    const normFindings = findings.map((f) => indexItem(f, "finding"));
    const normRelations = analyticalRelations.map((r) => indexItem(r, "relation"));
    const normQuestions = openQuestions.map((q) => indexItem(q, "open_question"));
    const normLimitations = limitations.map((l) => indexItem(l, "limitation"));

    const sourceByRecordId = new Map();
    for (const ps of primarySources) {
      sourceByRecordId.set(ps.record_id, ps);
    }

    const meta = inv.metadata || {};
    const objective = (meta.objective || "").trim();
    const srcLabel =
      primarySources.length === 1
        ? `uma fonte (${primarySources[0].original_filename || primarySources[0].record_id})`
        : `${primarySources.length} fontes primárias`;
    const firstContext = primarySources.find((p) => p.context_label && p.context_label !== "desconhecido")?.context_label;
    const title = deriveInvestigationTitle(meta, objective, normFindings, inv.space_id);
    const elaboratorStr = meta.elaborator_name
      ? meta.elaborator_model
        ? `${meta.elaborator_name} (${meta.elaborator_model})`
        : meta.elaborator_name
      : null;
    const subtitleParts = [
      firstContext || null,
      srcLabel,
      elaboratorStr,
      inv.space_id,
    ].filter(Boolean);

    const rcounts = inv.resource_counts || {};
    const assertionAnchors =
      typeof rcounts.assertion_anchors === "number"
        ? rcounts.assertion_anchors
        : normAssertions.reduce((acc, a) => acc + (a.anchors || []).length, 0);
    const relationAnchors =
      typeof rcounts.relation_anchors === "number"
        ? rcounts.relation_anchors
        : normRelations.reduce((acc, r) => acc + (r.anchors || []).length, 0);
    const totalAnchors =
      typeof rcounts.total_anchors === "number"
        ? rcounts.total_anchors
        : assertionAnchors + relationAnchors;

    return {
      spaceId: inv.space_id,
      stateId: inv.state_id,
      stateDigest: inv.state_digest || "",
      constituentStates: inv.constituent_states || [],
      metadata: meta,
      title,
      subtitle: subtitleParts.join(" · "),
      epistemicNote: buildEpistemicNote(inv, normFindings),
      assertions: normAssertions,
      findings: normFindings,
      analyticalRelations: normRelations,
      supportRelations,
      openQuestions: normQuestions,
      limitations: normLimitations,
      primarySources,
      sourceByRecordId,
      byId,
      timelineGroups: buildTimelineGroups(normAssertions, normQuestions),
      anchorStats: {
        assertions: assertionAnchors,
        relations: relationAnchors,
        total: totalAnchors,
      },
      resourceCounts: {
        identities: rcounts.identities ?? normAssertions.length + normFindings.length + normQuestions.length + normLimitations.length,
        descriptors: rcounts.descriptors ?? totalAnchors,
        relations: rcounts.relations ?? allRelations.length,
        analyticalRelations: rcounts.analytical_relations ?? normRelations.length,
        supportRelations: rcounts.support_relations ?? supportRelations.length,
        materialities: rcounts.materialities ?? primarySources.length + 1,
        contexts: rcounts.contexts ?? 1,
      },
    };
  }

  function renderMarkedText(elFn, text, anchor) {
    const raw = text || "";
    if (!anchor) {
      return elFn("div", { className: "bench-source", textContent: raw });
    }
    const bstart = Number(anchor.utf8_byte_start);
    const bend = Number(anchor.utf8_byte_end_exclusive);

    if (
      Number.isInteger(bstart) &&
      Number.isInteger(bend) &&
      bstart >= 0 &&
      bend > bstart &&
      typeof TextEncoder === "function" &&
      typeof TextDecoder === "function"
    ) {
      const bytes = new TextEncoder().encode(raw);
      if (bend <= bytes.length) {
        const dec = new TextDecoder("utf-8", { fatal: false });
        return elFn("div", { className: "bench-source" }, [
          dec.decode(bytes.slice(0, bstart)),
          elFn("mark", { id: "hit", className: "source-highlight", textContent: dec.decode(bytes.slice(bstart, bend)) }),
          dec.decode(bytes.slice(bend)),
        ]);
      }
    }

    const q = anchor.quote || "";
    const n = Math.max(1, Number(anchor.occurrence) || 1);
    if (q) {
      let start = -1;
      let at = 0;
      for (let i = 0; i < n; i += 1) {
        start = raw.indexOf(q, at);
        if (start < 0) break;
        at = start + q.length;
      }
      if (start >= 0) {
        return elFn("div", { className: "bench-source" }, [
          raw.slice(0, start),
          elFn("mark", { id: "hit", className: "source-highlight", textContent: raw.slice(start, at) }),
          raw.slice(at),
        ]);
      }
    }

    return elFn("div", { className: "bench-source", textContent: raw });
  }

  window.RRSWProjection = {
    EPISTEMIC_CLASSES,
    ROLE_COLORS,
    itemTitle,
    kindLabel,
    isAmberKind,
    buildInvestigationModel,
    renderMarkedText,
  };
})();
