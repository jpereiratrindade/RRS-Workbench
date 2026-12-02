#include "rrsw/json.hpp"
#include "rrsw/http.hpp"

#include <charconv>
#include <cmath>
#include <format>

namespace rrsw::json {
namespace {

constexpr int kMaxJsonDepth = 256;

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

class Parser {
public:
    explicit Parser(std::string_view src) : src_(src) {}

    [[nodiscard]] std::expected<Value, std::string> parse_root() {
        skip_ws();
        auto val = parse_value(0);
        if (!val) return val;
        skip_ws();
        if (pos_ != src_.size()) {
            return std::unexpected(std::format("Trailing characters at offset {}", pos_));
        }
        return val;
    }

private:
    std::string_view src_;
    std::size_t pos_{0};

    void skip_ws() noexcept {
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    [[nodiscard]] std::expected<std::uint32_t, std::string> parse_hex4() {
        if (pos_ + 4 > src_.size()) {
            return std::unexpected("Truncated \\uXXXX escape");
        }
        std::uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = src_[pos_++];
            val <<= 4u;
            if (c >= '0' && c <= '9') val |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') val |= static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') val |= static_cast<std::uint32_t>(c - 'A' + 10);
            else return std::unexpected("Invalid hex digit in \\uXXXX escape");
        }
        return val;
    }

    [[nodiscard]] std::expected<std::string, std::string> parse_string() {
        if (pos_ >= src_.size() || src_[pos_] != '"') {
            return std::unexpected(std::format("Expected '\"' at offset {}", pos_));
        }
        ++pos_;
        std::string out;
        while (pos_ < src_.size()) {
            const unsigned char uc = static_cast<unsigned char>(src_[pos_++]);
            if (uc == '"') {
                return out;
            }
            if (uc < 0x20u) {
                return std::unexpected("Unescaped control character in JSON string");
            }
            if (uc == '\\') {
                if (pos_ >= src_.size()) {
                    return std::unexpected("Unterminated escape in JSON string");
                }
                const char esc = src_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        auto cp = parse_hex4();
                        if (!cp) return std::unexpected(cp.error());
                        if (*cp >= 0xD800u && *cp <= 0xDBFFu) {
                            if (pos_ + 2 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                                pos_ += 2;
                                auto low = parse_hex4();
                                if (!low) return std::unexpected(low.error());
                                if (*low < 0xDC00u || *low > 0xDFFFu) {
                                    return std::unexpected("Invalid UTF-16 low surrogate");
                                }
                                const std::uint32_t full =
                                    0x10000u + (((*cp - 0xD800u) << 10u) | (*low - 0xDC00u));
                                append_utf8(out, full);
                            } else {
                                return std::unexpected("Lone UTF-16 high surrogate");
                            }
                        } else if (*cp >= 0xDC00u && *cp <= 0xDFFFu) {
                            return std::unexpected("Unexpected UTF-16 low surrogate");
                        } else {
                            append_utf8(out, *cp);
                        }
                        break;
                    }
                    default:
                        return std::unexpected(std::format("Invalid escape '\\{}'", esc));
                }
            } else {
                out.push_back(static_cast<char>(uc));
            }
        }
        return std::unexpected("Unterminated JSON string");
    }

    [[nodiscard]] std::expected<Value, std::string> parse_number() {
        const std::size_t start = pos_;
        if (src_[pos_] == '-') ++pos_;
        if (pos_ >= src_.size()) {
            return std::unexpected("Invalid JSON number");
        }
        if (src_[pos_] == '0') {
            ++pos_;
        } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        } else {
            return std::unexpected("Invalid JSON number");
        }

        bool is_float = false;
        if (pos_ < src_.size() && src_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
                return std::unexpected("Invalid fraction in JSON number");
            }
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
                return std::unexpected("Invalid exponent in JSON number");
            }
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }

        const auto tok = src_.substr(start, pos_ - start);
        if (!is_float) {
            std::int64_t iv = 0;
            const auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), iv);
            if (ec == std::errc{} && ptr == tok.data() + tok.size()) {
                return Value{iv};
            }
        }
        double dv = 0.0;
        const auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), dv);
        if (ec != std::errc{} || ptr != tok.data() + tok.size() || !std::isfinite(dv)) {
            return std::unexpected("Number out of range in JSON");
        }
        return Value{dv};
    }

    [[nodiscard]] std::expected<Value, std::string> parse_value(int depth) {
        if (depth > kMaxJsonDepth) {
            return std::unexpected("JSON nesting depth limit exceeded");
        }
        skip_ws();
        if (pos_ >= src_.size()) {
            return std::unexpected("Unexpected end of JSON input");
        }
        const char c = src_[pos_];
        if (c == '"') {
            auto s = parse_string();
            if (!s) return std::unexpected(s.error());
            return Value{std::move(*s)};
        }
        if (c == '{') {
            ++pos_;
            Object obj;
            skip_ws();
            if (pos_ < src_.size() && src_[pos_] == '}') {
                ++pos_;
                return Value{std::move(obj)};
            }
            while (true) {
                skip_ws();
                auto key = parse_string();
                if (!key) return std::unexpected(key.error());
                skip_ws();
                if (pos_ >= src_.size() || src_[pos_] != ':') {
                    return std::unexpected(std::format("Expected ':' at offset {}", pos_));
                }
                ++pos_;
                auto val = parse_value(depth + 1);
                if (!val) return std::unexpected(val.error());
                obj.insert_or_assign(std::move(*key), std::move(*val));
                skip_ws();
                if (pos_ >= src_.size()) {
                    return std::unexpected("Unterminated JSON object");
                }
                if (src_[pos_] == '}') {
                    ++pos_;
                    return Value{std::move(obj)};
                }
                if (src_[pos_] != ',') {
                    return std::unexpected(std::format("Expected ',' or '}}' at offset {}", pos_));
                }
                ++pos_;
            }
        }
        if (c == '[') {
            ++pos_;
            Array arr;
            skip_ws();
            if (pos_ < src_.size() && src_[pos_] == ']') {
                ++pos_;
                return Value{std::move(arr)};
            }
            while (true) {
                auto val = parse_value(depth + 1);
                if (!val) return std::unexpected(val.error());
                arr.push_back(std::move(*val));
                skip_ws();
                if (pos_ >= src_.size()) {
                    return std::unexpected("Unterminated JSON array");
                }
                if (src_[pos_] == ']') {
                    ++pos_;
                    return Value{std::move(arr)};
                }
                if (src_[pos_] != ',') {
                    return std::unexpected(std::format("Expected ',' or ']' at offset {}", pos_));
                }
                ++pos_;
            }
        }
        if (src_.substr(pos_).starts_with("true")) {
            pos_ += 4;
            return Value{true};
        }
        if (src_.substr(pos_).starts_with("false")) {
            pos_ += 5;
            return Value{false};
        }
        if (src_.substr(pos_).starts_with("null")) {
            pos_ += 4;
            return Value{nullptr};
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number();
        }
        return std::unexpected(std::format("Unexpected character '{}' at offset {}", c, pos_));
    }
};

void dump_impl(const Value& val, std::string& out, bool pretty, int indent_width, int depth) {
    if (val.is_null()) {
        out += "null";
    } else if (val.is_bool()) {
        out += (*val.as_bool() ? "true" : "false");
    } else if (val.is_int()) {
        out += std::to_string(*val.as_int());
    } else if (val.is_double()) {
        const double d = std::get<double>(val.data);
        out += std::isfinite(d) ? std::format("{}", d) : "null";
    } else if (val.is_string()) {
        out.push_back('"');
        out += http::json_escape(*val.as_string());
        out.push_back('"');
    } else if (const auto* arr = val.as_array()) {
        if (arr->empty()) {
            out += "[]";
            return;
        }
        out.push_back('[');
        for (std::size_t i = 0; i < arr->size(); ++i) {
            if (i > 0) out.push_back(',');
            if (pretty) {
                out.push_back('\n');
                out.append(static_cast<std::size_t>((depth + 1) * indent_width), ' ');
            }
            dump_impl((*arr)[i], out, pretty, indent_width, depth + 1);
        }
        if (pretty) {
            out.push_back('\n');
            out.append(static_cast<std::size_t>(depth * indent_width), ' ');
        }
        out.push_back(']');
    } else if (const auto* obj = val.as_object()) {
        if (obj->empty()) {
            out += "{}";
            return;
        }
        out.push_back('{');
        std::size_t idx = 0;
        for (const auto& [k, v] : *obj) {
            if (idx++ > 0) out.push_back(',');
            if (pretty) {
                out.push_back('\n');
                out.append(static_cast<std::size_t>((depth + 1) * indent_width), ' ');
            }
            out.push_back('"');
            out += http::json_escape(k);
            out += pretty ? "\": " : "\":";
            dump_impl(v, out, pretty, indent_width, depth + 1);
        }
        if (pretty) {
            out.push_back('\n');
            out.append(static_cast<std::size_t>(depth * indent_width), ' ');
        }
        out.push_back('}');
    }
}

}  // namespace

std::optional<bool> Value::as_bool() const noexcept {
    if (const auto* p = std::get_if<bool>(&data)) return *p;
    return std::nullopt;
}

std::optional<std::int64_t> Value::as_int() const noexcept {
    if (const auto* p = std::get_if<std::int64_t>(&data)) return *p;
    return std::nullopt;
}

std::optional<std::string_view> Value::as_string() const noexcept {
    if (const auto* p = std::get_if<std::string>(&data)) return std::string_view{*p};
    return std::nullopt;
}

const Value* Value::find(std::string_view key) const noexcept {
    const auto* obj = as_object();
    if (!obj) return nullptr;
    const auto it = obj->find(std::string(key));
    return (it == obj->end()) ? nullptr : &it->second;
}

std::optional<std::string_view> Value::get_string(std::string_view key) const noexcept {
    const auto* v = find(key);
    return v ? v->as_string() : std::nullopt;
}

std::optional<bool> Value::get_bool(std::string_view key) const noexcept {
    const auto* v = find(key);
    return v ? v->as_bool() : std::nullopt;
}

std::optional<std::int64_t> Value::get_int(std::string_view key) const noexcept {
    const auto* v = find(key);
    return v ? v->as_int() : std::nullopt;
}

std::expected<Value, std::string> parse(std::string_view input) {
    Parser p(input);
    return p.parse_root();
}

std::string dump(const Value& val, bool pretty, int indent_width) {
    std::string out;
    out.reserve(256);
    dump_impl(val, out, pretty, indent_width, 0);
    return out;
}

}  // namespace rrsw::json
