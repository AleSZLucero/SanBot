#include "export/web_exporter.hpp"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>

namespace sanbot::export_web {

namespace fs = std::filesystem;

namespace {

std::string utc_iso_now() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm utc_tm{};
    gmtime_r(&t, &utc_tm);
    char buf[32]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &utc_tm);
    return std::string(buf);
}

std::size_t valid_utf8_seq_len(std::string_view sv, std::size_t pos) noexcept {
    const auto b0 = static_cast<unsigned char>(sv[pos]);
    if (b0 < 0x80u) return 1;

    if ((b0 & 0xE0u) == 0xC0u) {
        if (pos + 1 >= sv.size()) return 0;
        const auto b1 = static_cast<unsigned char>(sv[pos + 1]);
        if ((b1 & 0xC0u) != 0x80u || b0 < 0xC2u) return 0;
        return 2;
    }

    if ((b0 & 0xF0u) == 0xE0u) {
        if (pos + 2 >= sv.size()) return 0;
        const auto b1 = static_cast<unsigned char>(sv[pos + 1]);
        const auto b2 = static_cast<unsigned char>(sv[pos + 2]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return 0;
        if (b0 == 0xE0u && b1 < 0xA0u) return 0;
        if (b0 == 0xEDu && b1 >= 0xA0u) return 0;
        return 3;
    }

    if ((b0 & 0xF8u) == 0xF0u) {
        if (pos + 3 >= sv.size()) return 0;
        const auto b1 = static_cast<unsigned char>(sv[pos + 1]);
        const auto b2 = static_cast<unsigned char>(sv[pos + 2]);
        const auto b3 = static_cast<unsigned char>(sv[pos + 3]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return 0;
        if (b0 == 0xF0u && b1 < 0x90u) return 0;
        if (b0 > 0xF4u || (b0 == 0xF4u && b1 >= 0x90u)) return 0;
        return 4;
    }

    return 0;
}

std::string json_escape(std::string_view sv) {
    std::string out;
    out.reserve(sv.size() + 8);
    std::size_t i = 0;
    while (i < sv.size()) {
        const auto c = static_cast<unsigned char>(sv[i]);
        switch (c) {
            case '"':  out.append("\\\""); ++i; break;
            case '\\': out.append("\\\\"); ++i; break;
            case '\b': out.append("\\b"); ++i; break;
            case '\f': out.append("\\f"); ++i; break;
            case '\n': out.append("\\n"); ++i; break;
            case '\r': out.append("\\r"); ++i; break;
            case '\t': out.append("\\t"); ++i; break;
            default:
                if (c < 0x20u) {
                    char hex[8]{};
                    std::snprintf(hex, sizeof(hex), "\\u%04x", static_cast<unsigned int>(c));
                    out.append(hex);
                    ++i;
                } else if (c < 0x80u) {
                    out.push_back(static_cast<char>(c));
                    ++i;
                } else {
                    const std::size_t seq_len = valid_utf8_seq_len(sv, i);
                    if (seq_len > 0) {
                        out.append(sv.substr(i, seq_len));
                        i += seq_len;
                    } else {
                        out.append("\\ufffd");
                        ++i;
                    }
                }
                break;
        }
    }
    return out;
}

std::string html_escape(std::string_view sv) {
    std::string out;
    out.reserve(sv.size() + 16);
    for (char c : sv) {
        switch (c) {
            case '&':  out.append("&amp;"); break;
            case '<':  out.append("&lt;"); break;
            case '>':  out.append("&gt;"); break;
            case '"':  out.append("&quot;"); break;
            case '\'': out.append("'"); break;
            default:   out.push_back(c); break;
        }
    }
    return out;
}

std::string join_plain(const std::vector<std::string>& items, std::string_view sep) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out.append(sep);
        out.append(items[i]);
    }
    return out;
}

std::optional<fs::path> normalize_docs_root(std::string_view docs_dir) noexcept {
    if (docs_dir.empty() || docs_dir.find('\0') != std::string_view::npos) {
        return std::nullopt;
    }
    std::error_code ec;
    fs::path canonical = fs::weakly_canonical(fs::path(docs_dir), ec);
    if (ec || canonical.empty()) {
        return std::nullopt;
    }
    return canonical;
}

std::optional<std::string> rebuild_safe_rel_log(std::string_view rel_log_path) {
    constexpr std::string_view kPrefix = "logs/";
    if (!rel_log_path.starts_with(kPrefix)) {
        return std::nullopt;
    }
    const std::string_view leaf = rel_log_path.substr(kPrefix.size());
    if (leaf.empty() || leaf == "." || leaf == "..") {
        return std::nullopt;
    }
    std::string clean_leaf;
    clean_leaf.reserve(leaf.size());
    for (char ch : leaf) {
        const auto c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c == '.' || c == '-' || c == '_') {
            clean_leaf.push_back(static_cast<char>(c));
        } else {
            return std::nullopt;
        }
    }
    return std::string(kPrefix) + clean_leaf;
}

} 

std::string make_safe_log_filename(std::string_view series_id) {
    std::string slug;
    slug.reserve(series_id.size() + 10);
    for (char ch : series_id) {
        const auto c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c == '.' || c == '-' || c == '_') {
            slug.push_back(static_cast<char>(c));
        } else {
            slug.push_back('_');
        }
        if (slug.size() >= 120) break;
    }
    if (slug.empty()) {
        slug = "unknown-series";
    }
    return "logs/" + slug + ".txt";
}

bool write_raw_log_file(const std::string& docs_dir,
                        const std::string& rel_log_path,
                        std::string_view log_text) noexcept {
    const auto root = normalize_docs_root(docs_dir);
    const auto safe_rel = rebuild_safe_rel_log(rel_log_path);
    if (!root || !safe_rel) return false;

    std::error_code ec;
    const fs::path logs_dir = *root / "logs";
    fs::create_directories(logs_dir, ec);

    const fs::path full_path = fs::weakly_canonical(*root / *safe_rel, ec);
    const std::string base_prefix = logs_dir.string() + "/";
    if (ec || !full_path.string().starts_with(base_prefix)) {
        return false;
    }

    std::ofstream ofs(full_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs.write(log_text.data(), static_cast<std::streamsize>(log_text.size()));
    return ofs.good();
}

bool export_static_site(const std::string& docs_dir,
                        std::string_view daemon_version,
                        const std::vector<core::InboxConfig>& inboxes,
                        core::Database& db) noexcept {
    const auto root_opt = normalize_docs_root(docs_dir);
    if (!root_opt) return false;
    const fs::path& root = *root_opt;

    std::error_code ec;
    fs::create_directories(root / "logs", ec);

    const std::string now_iso = utc_iso_now();
    const auto records = db.fetch_recent_series(200);

    {
        std::ostringstream js;
        js << "{\n"
           << "  \"generated_at\": \"" << json_escape(now_iso) << "\",\n"
           << "  \"daemon_version\": \"" << json_escape(daemon_version) << "\",\n"
           << "  \"inboxes\": [";
        for (std::size_t i = 0; i < inboxes.size(); ++i) {
            if (i > 0) js << ", ";
            js << "\"" << json_escape(inboxes[i].name) << "\"";
        }
        js << "],\n  \"series\": [\n";

        for (std::size_t i = 0; i < records.size(); ++i) {
            const auto& r = records[i];
            const std::string public_id =
                std::string_view(r.series_id).starts_with("unthreaded:")
                    ? db.resolve_fetch_message_id(r.series_id)
                    : r.series_id;
            const std::string lore_url = "https://lore." "kernel.org/all/" + public_id + "/";

            js << "    {\n"
               << "      \"id\": \"" << json_escape(public_id) << "\",\n"
               << "      \"subject\": \"" << json_escape(r.subject) << "\",\n"
               << "      \"author\": \"" << json_escape(r.author) << "\",\n"
               << "      \"date\": \"" << json_escape(r.date_utc) << "\",\n"
               << "      \"inboxes\": [";
            for (std::size_t j = 0; j < r.inboxes.size(); ++j) {
                if (j > 0) js << ", ";
                js << "\"" << json_escape(r.inboxes[j]) << "\"";
            }
            js << "],\n"
               << "      \"status\": \"" << json_escape(r.status) << "\",\n";
            if (r.error_summary.empty()) {
                js << "      \"error_type\": null,\n";
            } else {
                js << "      \"error_type\": \"" << json_escape(r.error_summary) << "\",\n";
            }
            js << "      \"targets\": [";
            for (std::size_t j = 0; j < r.targets.size(); ++j) {
                if (j > 0) js << ", ";
                js << "\"" << json_escape(r.targets[j]) << "\"";
            }
            js << "],\n"
               << "      \"lore_url\": \"" << json_escape(lore_url) << "\",\n"
               << "      \"log_file\": \"" << json_escape(r.log_rel_path) << "\"\n"
               << "    }" << (i + 1 < records.size() ? "," : "") << "\n";
        }
        js << "  ]\n}\n";

        const fs::path json_path = fs::weakly_canonical(root / "data.json", ec);
        if (ec || json_path.parent_path() != root) return false;
        std::ofstream ofs(json_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        const std::string content = js.str();
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    }

    {
        std::ostringstream html;
        html << "<!doctype html>\n<html lang=\"en\">\n<head>\n"
             << "  <meta charset=\"utf-8\">\n"
             << "  <title>SanBot — public-inbox sanitizer index</title>\n"
             << "  <style>\n"
             << "    :root { color-scheme: dark; }\n"
             << "    body { font-family: monospace; background: #000; color: #fff; max-width: 960px; margin: 16px auto; padding: 0 12px; line-height: 1.4; }\n"
             << "    a { color: #38bdf8; text-decoration: none; }\n"
             << "    a:hover { color: #7dd3fc; text-decoration: underline; }\n"
             << "    .err { color: #f87171; font-weight: bold; }\n"
             << "    .ok  { color: #4ade80; font-weight: bold; }\n"
             << "    .skip { color: #9ca3af; }\n"
             << "    hr   { border: 0; border-top: 1px dashed #333; }\n"
             << "    pre  { white-space: pre-wrap; }\n"
             << "  </style>\n</head>\n<body>\n"
             << "<pre><b>SanBot — QEMU Sanitizer Archive (plain mode)</b>\n"
             << "<a href=\"index.html\">[switch to modern UI]</a> | <a href=\"data.json\">[raw data.json]</a> | <a href=\"https://github.com/AleSZLucero/SanBot\">[source]</a>\n"
             << "Updated: " << html_escape(now_iso) << "</pre>\n<hr>\n<pre>";

        if (records.empty()) {
            html << "No patch series processed yet.\n";
        } else {
            for (std::size_t i = 0; i < records.size(); ++i) {
                const auto& r = records[i];
                const char* cls = (r.status == "PASS") ? "ok" : ((r.status == "SKIPPED") ? "skip" : "err");
                const std::string badge = r.error_summary.empty()
                                              ? r.status
                                              : (r.status + " (" + r.error_summary + ")");
                const std::string public_id =
                    std::string_view(r.series_id).starts_with("unthreaded:")
                        ? db.resolve_fetch_message_id(r.series_id)
                        : r.series_id;
                const std::string lore_url = "https://lore.kernel.org/all/" + public_id + "/";

                html << (i + 1) << ". <b>" << html_escape(r.subject) << "</b>\n"
                     << "   by " << html_escape(r.author) << " @ " << html_escape(r.date_utc)
                     << " [" << html_escape(join_plain(r.inboxes, ", ")) << "]\n"
                     << "   status: <span class=\"" << cls << "\">" << html_escape(badge) << "</span>"
                     << " | targets: " << html_escape(join_plain(r.targets, ", ")) << "\n"
                     << "   links:  ";
                if (!r.log_rel_path.empty()) {
                    html << "<a href=\"" << html_escape(r.log_rel_path) << "\">[raw sanitizer log]</a> | ";
                }
                html << "<a href=\"" << html_escape(lore_url) << "\">[lore thread]</a>\n"
                     << "   repro:  b4 am '" << html_escape(public_id) << "'\n\n";
            }
        }

        html << "</pre>\n<hr>\n"
             << "<pre>Generated statically by SanBot (C++20). Raw logs are plain text, you can use Curl with it ;).</pre>\n"
             << "</body>\n</html>\n";

        const fs::path html_path = fs::weakly_canonical(root / "lore.html", ec);
        if (ec || html_path.parent_path() != root) return false;
        std::ofstream ofs(html_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        const std::string content = html.str();
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    }

    return true;
}

}
