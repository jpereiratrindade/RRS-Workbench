# Contrato de Aplicação — `rrsw-analysis/0.1`

**Natureza:** Especificação de intercâmbio externo de investigações sobre acervo de transcrições  
**Versão:** `0.1.0`  
**Data:** `2026-12-02`  
**Escopo:** Camada de aplicação do **RRS-Workbench (`RRS-W`)** (distinta de `rrsk/0.1`)

---

## 1. Propósito e Separação de Camadas

O protocolo **`rrsw-analysis/0.1`** define o formato de retorno de um elaborador externo (ex.: ChatGPT) em resposta a uma solicitação de investigação exportada pelo `RRS-W`.

- **Elaboração externa (`rrsw-analysis/0.1`)** não escreve diretamente no `RRS-K` e **nunca** autoriza sua própria incorporação.
- O adaptador determinístico do `RRS-W` valida integralmente o envelope, resolve os deslocamentos de bytes UTF-8 sobre as fontes congeladas e traduz a proposta em uma sequência nativa **`rrsk/0.1`**, que permanece pendente de revisão e autorização humana antes de sua constituição atômica.

---

## 2. Pacote de Solicitação (`RRS_REQUEST_<id>.zip`)

Cada solicitação exportada pelo `RRS-W` empacota uma seleção **congelada** de transcrições primárias e eventuais análises anteriores selecionadas:

```text
RRS_REQUEST_<id>.zip
  manifest.json
  INSTRUCOES_ANALISE.md
  transcricoes/<record_id>.txt
  analises_anteriores/<space_id>.json   # opcional, somente quando selecionadas
```

### Regras do manifesto (`manifest.json`)

- Paths relativos seguros (`transcricoes/...`, `analises_anteriores/...`), sem `..`, prefixo `/` ou `\`.
- Cada fonte congelada registra `record_id`, `space_id`, `state_id`, `materiality_id`, `path`, `sha256` (64 hex minúsculos) e `size_bytes`.
- O `manifest_sha256` é calculado **sobre os bytes exatos de `manifest.json`**, fora dele, evitando autorreferência.
- Novas transcrições registradas após a criação do pedido nunca alteram solicitações existentes.

---

## 3. Envelope de Resposta (`rrsw-analysis/0.1`)

Schema formal: [docs/schemas/rrsw-analysis-0.1.schema.json](schemas/rrsw-analysis-0.1.schema.json).

Campos obrigatórios na raiz:

- `protocol`: `"rrsw-analysis/0.1"`
- `request_id`: ID exato da solicitação
- `response_id`: identificador único desta versão de resposta (`[A-Za-z0-9_-]{1,64}`)
- `manifest_sha256`: SHA-256 exato do `manifest.json` da solicitação
- `mode`: `"individual"` ou `"collective"` (igual ao pedido)
- `elaborator`: `{ "name": "<string>", "model": "<string opcional>" }`
- `sources`: lista exata `[ { "record_id": "...", "sha256": "<64 hex>" }, ... ]` correspondendo exatamente à seleção congelada
- `coverage`: cobertura declarada para **cada** `record_id` congelado:
  - `status`: `"analyzed"` | `"partial"` | `"not_analyzed"`
  - `reason`: **obrigatório e não vazio** quando `status` for `"partial"` ou `"not_analyzed"`
- `assertions`: array (pode ser vazio) de unidades de elaboração
- `findings`: array (pode ser vazio) de candidatos a transformação / ACTR / Eureka
- `open_questions`: array (pode ser vazio) de questões em aberto (nunca tratadas como afirmações factuais)
- `limitations`: array (pode ser vazio) de limitações e incertezas declaradas

**Proibição de auto-autorização:** a presença de `authorized_by` não vazio no retorno externo é rejeitada com erro impeditivo `UNAUTHORIZED_SELF_APPROVAL`.

---

## 4. Regras Semânticas e de Evidência

### 4.1 Afirmações (`assertions`)

- Campos: `id`, `kind` (`entity` | `event` | `condition` | `observed_state` | `decision` | `practice` | `technology` | `process` | `relation` | `divergence` | `temporality`), `content`, `epistemic_class` (`explicit_report` | `narrator_perception` | `analytical_inference` | `hypothesis` | `divergence`), `subjects` (opcional), `objects` (opcional), `temporality` (opcional), `evidences` (ao menos 1 evidência).
- **Resolução determinística de evidência:** cada item de `evidences` informa `record_id`, `sha256`, `quote` (trecho literal exato presente na transcrição) e, quando o trecho ocorre mais de uma vez no texto, `occurrence` (inteiro >= 1) ou `context_before`/`context_after`.
  - O elaborador **não** precisa calcular offsets de bytes UTF-8; o `RRS-W` calcula `utf8_byte_start` e `utf8_byte_end_exclusive`.
  - Se `quote` não existir literalmente na fonte → erro impeditivo `UNRESOLVED_QUOTE`.
  - Se `quote` ocorrer múltiplas vezes sem desambiguação suficiente → erro impeditivo `AMBIGUOUS_QUOTE_OFFSET` (o adaptador nunca escolhe silenciosamente).

### 4.2 Candidatos a Transformação / Eureka (`findings`)

- Campos: `id`, `title`, `kind` (`transformation` | `eureka` | `actr_candidate` | `hypothesis`), `antecedent_state`, `process`, `resulting_state`, `conditions`, `triggers`, `mechanisms`, `alternative_explanations`, `support_summary`, `gaps`, `assertion_ids` (referenciando afirmações existentes).
- Campos desconhecidos podem usar `"unknown"` ou `""`.
- Não é obrigatório haver achados: `findings: []` é plenamente válido quando não houver transformação ou descoberta sustentada.
- Relações explícitas e inferidas (`relations`) devem declarar `origin`: `"explicit"` ou `"inferred"`, distinguindo o que foi relatado do que foi inferido.

---

## 5. Prevenção de Loops e Degeneração

O validador aplica guardas determinísticos antes da revisão humana:

- **Limites configuráveis por resposta:** tamanho máximo `4 MiB`, `assertions <= 300`, `findings <= 100`, `relations <= 600`, `open_questions <= 150`, `evidences <= 32` por item.
- **Rejeições estruturais:** IDs duplicados (`DUPLICATE_ID`), duplicatas exatas de afirmação (`EXACT_DUPLICATE_ASSERTION`), ciclos em dependências operacionais (`assertion_ids`/`finding_ids`), fontes estranhas ou hashes divergentes.
- **Preservação de ciclos legítimos:** relações de domínio cíclicas em `relations` (ex.: ciclos ecológicos, retroalimentações solo-forragem-rebanho) e citações legítimas repetidas entre afirmações distintas **são permitidas**.
- **Alertas de revisão:** repetição semântica elevada entre afirmações emite `SEMANTIC_REPETITION_WARNING` sem bloquear casos legítimos.

---

## 6. Mapeamento Determinístico para `rrsk/0.1`

1. Cria espaço mínimo de envelope derivado `env_<resp_short>` (`create_space` + `register_materiality` `mat_resp_<resp_short>` com os bytes exatos da resposta `rrsw-analysis/0.1`).
2. Compõe `an_<req_short>_<resp_short>` via `compose_spaces` reunindo os estados congelados das fontes (`tr_*@r1`), eventuais análises anteriores selecionadas e `env_<resp_short>@r1` — sem duplicar nem re-registrar as transcrições primárias.
3. Constitui cada afirmação, achado candidato e questão em aberto com prefixo único `<resp_short>` para evitar colisões em composições futuras.
4. Constitui **uma âncora `characterize` (`dimension: "evidence_anchor"`) por evidência** sobre a afirmação/achado alvo, com `provenance.materiality_ids` apontando para `mat_tr_<record_id>` e `provenance.metadata` registrando `record_id`, `source_sha256`, `utf8_byte_start`, `utf8_byte_end_exclusive` e `occurrence`.
5. Constitui relações (`explicit`/`inferred`), vínculos `supported_by` entre achados e afirmações, contextos por fonte/análise e limitações declaradas.
6. Todas as operações geradas carregam `authorized_by: ""` até aprovação humana explícita.
