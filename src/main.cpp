#include "rrsw/http.hpp"
#include "rrsw/server.hpp"
#include "rrsw/upstream.hpp"

#include <unistd.h>

#include <charconv>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>

#ifndef RRSW_DEFAULT_WEB_DIR
#define RRSW_DEFAULT_WEB_DIR "./web"
#endif

#ifndef RRSW_VERSION
#define RRSW_VERSION "0.1.0"
#endif

namespace {

rrsw::server::WorkbenchServer* g_server = nullptr;

extern "C" void handle_signal(int /*sig*/) {
    if (g_server != nullptr) {
        g_server->request_stop();
    }
}

[[nodiscard]] std::filesystem::path default_ingest_dir() {
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        return std::filesystem::path(home) / ".local/share/rrsw/ingest";
    }
    return std::filesystem::current_path() / "var/ingest";
}

[[nodiscard]] std::filesystem::path detect_rrsk_bin() {
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        const auto local_rrsk = std::filesystem::path(home) / ".local/bin/rrsk";
        if (::access(local_rrsk.c_str(), X_OK) == 0) {
            return local_rrsk;
        }
    }
    if (const char* path_env = std::getenv("PATH"); path_env != nullptr) {
        std::stringstream ss(path_env);
        std::string dir;
        while (std::getline(ss, dir, ':')) {
            if (dir.empty()) continue;
            const auto candidate = std::filesystem::path(dir) / "rrsk";
            if (::access(candidate.c_str(), X_OK) == 0) {
                return candidate;
            }
        }
    }
    return {};
}

void print_usage() {
    std::cout << "RRS-Workbench (rrsw) " << RRSW_VERSION << "\n"
              << "Uso:\n"
              << "  rrsw [opcoes]\n\n"
              << "Opcoes:\n"
              << "  --host <ip>               Endereco local de escuta (padrao: 127.0.0.1)\n"
              << "  --port <porta>            Porta HTTP do Workbench (padrao: 8090)\n"
              << "  --upstream <url>          URL da REST API do RRS-K (padrao: http://127.0.0.1:8080)\n"
              << "  --web-dir <caminho>       Diretorio dos arquivos web (padrao: " << RRSW_DEFAULT_WEB_DIR << ")\n"
              << "  --ingest-dir <caminho>    Diretorio para propostas externas preservadas\n"
              << "  --rrsk-bin <caminho>      Caminho do executavel rrsk (para staging com rrsk exec)\n"
              << "  --max-body-mb <N>         Limite de corpo HTTP em MiB, 1..512 (padrao: 16)\n"
              << "  --allow-import            Habilita POST /api/v0.1/bundles/import no modo leitura\n"
              << "  --allow-ingest            Habilita autorizacao e incorporacao de propostas externas\n"
              << "  --allow-mutations         Permite encaminhar todas as mutacoes (/api/*)\n"
              << "  --allow-remote-bind       Permite escutar em hosts nao-loopback (sem auth/TLS)\n"
              << "  --allow-remote-upstream   Permite apontar upstream para hosts nao-loopback\n"
              << "  --version                 Exibe a versao\n"
              << "  --help                    Exibe esta ajuda\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::string host = "127.0.0.1";
    std::uint16_t port = 8090;
    std::string upstream_raw = "http://127.0.0.1:8080";
    std::filesystem::path web_dir = RRSW_DEFAULT_WEB_DIR;
    std::filesystem::path ingest_dir = default_ingest_dir();
    std::filesystem::path rrsk_bin = detect_rrsk_bin();
    std::size_t max_body_mb = 16;
    bool allow_import = false;
    bool allow_ingest = false;
    bool allow_mutations = false;
    bool allow_remote_bind = false;
    bool allow_remote_upstream = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        auto require_val = [&](std::string_view flag) -> std::string_view {
            if (i + 1 >= argc) {
                std::cerr << "Erro: opcao '" << flag << "' requer um valor.\n";
                std::exit(2);
            }
            return std::string_view(argv[++i]);
        };

        if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        }
        if (arg == "--version" || arg == "-v") {
            std::cout << "rrsw " << RRSW_VERSION << "\n";
            return 0;
        }
        if (arg == "--host") {
            host = std::string(require_val(arg));
        } else if (arg == "--port") {
            const auto v = require_val(arg);
            unsigned long parsed_port = 0;
            const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), parsed_port);
            if (ec != std::errc{} || ptr != v.data() + v.size() ||
                parsed_port > std::numeric_limits<std::uint16_t>::max()) {
                std::cerr << "Erro: porta invalida '" << v << "'.\n";
                return 2;
            }
            port = static_cast<std::uint16_t>(parsed_port);
        } else if (arg == "--upstream") {
            upstream_raw = std::string(require_val(arg));
        } else if (arg == "--web-dir") {
            web_dir = std::filesystem::path(require_val(arg));
        } else if (arg == "--ingest-dir") {
            ingest_dir = std::filesystem::path(require_val(arg));
        } else if (arg == "--rrsk-bin") {
            rrsk_bin = std::filesystem::path(require_val(arg));
        } else if (arg == "--max-body-mb") {
            const auto v = require_val(arg);
            unsigned long parsed_mb = 0;
            const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), parsed_mb);
            if (ec != std::errc{} || ptr != v.data() + v.size() || parsed_mb < 1 || parsed_mb > 512) {
                std::cerr << "Erro: --max-body-mb invalido '" << v << "' (use inteiro entre 1 e 512).\n";
                return 2;
            }
            max_body_mb = static_cast<std::size_t>(parsed_mb);
        } else if (arg == "--allow-import") {
            allow_import = true;
        } else if (arg == "--allow-ingest") {
            allow_ingest = true;
        } else if (arg == "--allow-mutations") {
            allow_mutations = true;
        } else if (arg == "--allow-remote-bind") {
            allow_remote_bind = true;
        } else if (arg == "--allow-remote-upstream") {
            allow_remote_upstream = true;
        } else {
            std::cerr << "Erro: opcao desconhecida '" << arg << "'. Use --help.\n";
            return 2;
        }
    }

    if (!allow_remote_bind && !rrsw::http::is_loopback_host(host)) {
        std::cerr << "Erro: host de escuta '" << host
                  << "' nao e loopback. O rrsw nao implementa autenticacao/TLS; mantenha em 127.0.0.1/localhost ou use --allow-remote-bind atras de proxy autenticado.\n";
        return 2;
    }

    auto upstream = rrsw::http::parse_http_url(upstream_raw);
    if (!upstream) {
        std::cerr << "Erro em --upstream: " << upstream.error() << "\n";
        return 2;
    }
    if (!allow_remote_upstream && !rrsw::http::is_loopback_host(upstream->host)) {
        std::cerr << "Erro: host upstream '" << upstream->host
                  << "' nao e loopback (use --allow-remote-upstream se intencional).\n";
        return 2;
    }
    if (!std::filesystem::is_directory(web_dir)) {
        std::cerr << "Erro: diretorio web nao encontrado: " << web_dir << "\n";
        return 2;
    }

    const std::string web_dir_str = std::filesystem::weakly_canonical(web_dir).string();
    const std::string ingest_dir_str = ingest_dir.string();
    const std::string rrsk_bin_str = rrsk_bin.empty() ? "(nao encontrado)" : rrsk_bin.string();
    const std::string upstream_str = upstream->to_string();

    const std::size_t max_body_bytes = max_body_mb * 1024u * 1024u;
    rrsw::server::ServerConfig config{
        .web_dir = std::move(web_dir),
        .upstream = *upstream,
        .allow_import = allow_import,
        .allow_ingest = allow_ingest,
        .allow_mutations = allow_mutations,
        .allow_remote_upstream = allow_remote_upstream,
        .max_body_bytes = max_body_bytes,
        .ingest_dir = std::move(ingest_dir),
        .rrsk_bin = std::move(rrsk_bin),
        .version = RRSW_VERSION,
    };

    auto client = std::make_shared<rrsw::upstream::TcpUpstreamClient>(max_body_bytes);
    rrsw::server::WorkbenchServer server(std::move(config), std::move(client));

    const auto started = server.start(host, port);
    if (!started) {
        std::cerr << "Erro ao iniciar servidor: " << started.error() << "\n";
        return 1;
    }

    g_server = &server;
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    std::string_view mode_label = "read-only";
    if (allow_mutations) {
        mode_label = "read-write";
    } else if (allow_import && allow_ingest) {
        mode_label = "read+import+ingest";
    } else if (allow_import) {
        mode_label = "read+import";
    } else if (allow_ingest) {
        mode_label = "read+ingest";
    }

    std::cout << "RRS-Workbench v" << RRSW_VERSION << "\n"
              << "  URL:        http://" << host << ":" << *started << "\n"
              << "  RRS-K:      " << upstream_str << "\n"
              << "  Modo:       " << mode_label << "\n"
              << "  Max body:   " << max_body_mb << " MiB\n"
              << "  Ingest dir: " << ingest_dir_str << "\n"
              << "  RRS-K bin:  " << rrsk_bin_str << "\n"
              << "  Web dir:    " << web_dir_str << "\n"
              << std::flush;

    server.serve_loop();
    g_server = nullptr;
    return 0;
}
