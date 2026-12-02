# RRS-Workbench (`rrsw`) — v0.1.0

Ambiente experimental de exploração, visualização e articulação de espaços de representação constituídos pelo **RRS-K**.

> **Simples, leve. Sempre pronto. Sempre incompleto.**

Documentação fundadora e notas arquiteturais:
- [docs/documento-fundador.md](docs/documento-fundador.md)
- [docs/arquitetura-experimental.md](docs/arquitetura-experimental.md)

## Pré-requisitos

- Compilador C++26 (`g++ >= 14`)
- `cmake >= 3.28`
- `ninja`
- Uma instância em execução do `RRS-K` (`rrsk serve`)

Zero dependências externas de rede, bibliotecas C++ terceiras ou frameworks JS.

## Compilação e Testes

```bash
cmake -B build -G Ninja -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
```

## Execução (Modo Leitura + Portabilidade `SpaceBundle`)

1. Suba uma instância do `RRS-K` apontando para um store real (por exemplo, o acervo experimental):

```bash
/caminho/para/RRS-K/build/rrsk serve --store /tmp/rrsk-consumidor-002/store.json --host 127.0.0.1 --port 8080
```

2. Em outro terminal, inicie o `RRS-Workbench`:

```bash
./build/rrsw --host 127.0.0.1 --port 8090 --upstream http://127.0.0.1:8080
```

3. Abra `http://127.0.0.1:8090` no navegador.

## Opções da CLI (`rrsw`)

- `--host <ip>`: endereço de escuta local (padrão `127.0.0.1`)
- `--port <porta>`: porta HTTP do Workbench (padrão `8090`)
- `--upstream <url>`: URL da REST API do `RRS-K` (padrão `http://127.0.0.1:8080`)
- `--web-dir <caminho>`: diretório de arquivos estáticos (padrão `web/` do repositório)
- `--allow-mutations`: habilita encaminhamento de operações `POST`/`PUT`/`PATCH`/`DELETE` em `/api/*` além de `POST /api/v0.1/bundles/import`
- `--allow-remote-upstream`: permite apontar `--upstream` ou `/workbench/upstream` para hosts não-loopback
- `--version`, `--help`

## Perspectivas Disponíveis na v0.1.0

- **Rede**: grafo relacional SVG interativo (arrastar nós, zoom/pan, busca, filtro por espaço constituinte, arestas direcionadas de relações e tracejadas de correspondências).
- **Matriz**: matriz interativa alternável entre *Relações*, *Correspondências* e *Materialidades compartilhadas*.
- **Descritores**: tabela filtrável por dimensão, status (`active`/todos) e texto, conectando descritores às identidades alvo.
- **Trajetória**: linha do tempo das revisões do espaço (`r0..rN`), com recuperação direta de estados históricos e barra inferior de revisões.
- **Comparar**: comparação lado a lado entre dois espaços ou revisões (identidades exclusivas/comuns, materialidades por `digest`, dimensões de descritores e correspondências).
- **Inspeção do recurso selecionado**: descritores agrupados por dimensão (incluindo `supersedes`), relações de entrada/saída, correspondências, proveniência e materialidades resolvidas sob demanda via `RRS-K`.
- **Portabilidade**: exportação e importação de `SpaceBundle` e verificação de integridade/migrações do store conectado.

