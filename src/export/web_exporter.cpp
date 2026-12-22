#include "export/web_exporter.hpp"
#include "core/logger.hpp"
#include "core/process.hpp"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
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

std::string json_escape(std::string_view sv) {
    std::string out;
    out.reserve(sv.size() + 8);
    for (char ch : sv) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"':  out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (c < 0x20) {
                    char hex[8]{};
                    std::snprintf(hex, sizeof(hex), "\\u%04x", static_cast<unsigned int>(c));
                    out.append(hex);
                } else {
                    out.push_back(static_cast<char>(c));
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
            case '\'': out.append("&#39;"); break;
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
    if (rel_log_path.empty()) return false;
    const fs::path full_path = fs::path(docs_dir) / rel_log_path;
    std::error_code ec;
    fs::create_directories(full_path.parent_path(), ec);

    std::ofstream ofs(full_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs.write(log_text.data(), static_cast<std::streamsize>(log_text.size()));
    return ofs.good();
}

bool export_static_site(const std::string& docs_dir,
                        std::string_view daemon_version,
                        const std::vector<core::InboxConfig>& inboxes,
                        core::Database& db) noexcept {
    const fs::path root(docs_dir);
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
            const std::string lore_url = "https://lore." "kernel.org/all/" + r.series_id + "/";

            js << "    {\n"
               << "      \"id\": \"" << json_escape(r.series_id) << "\",\n"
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

        std::ofstream ofs(root / "data.json", std::ios::binary | std::ios::trunc);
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
             << "<a href=\"index.html\">[switch to modern UI]</a> | <a href=\"data.json\">[raw data.json]</a> | <a href=\"https://github." "com/AleSZLucero/SanBot\">[source]</a>\n"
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
                const std::string lore_url = "https://lore." "kernel.org/all/" + r.series_id + "/";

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
                     << "   repro:  b4 am " << html_escape(r.series_id) << "\n\n";
            }
        }

        html << "</pre>\n<hr>\n"
             << "<pre>Generated statically by SanBot (C++20). Raw logs are plain text and curl-friendly.</pre>\n"
             << "</body>\n</html>\n";

        std::ofstream ofs(root / "lore.html", std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        const std::string content = html.str();
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    }

    return true;
}

bool git_push_docs(const std::string& docs_dir) noexcept {
    core::ProcessOptions opts;
    opts.timeout = std::chrono::seconds(60);

    auto add_res = core::run_process(
        {"git", "add", docs_dir + "/data.json", docs_dir + "/lore.html", docs_dir + "/logs"},
        opts);
    if (add_res.exit_code != 0) {
        sanbot::log::warn("git add docs failed: " + add_res.stderr_data);
        return false;
    }

    auto diff_res = core::run_process({"git", "diff", "--cached", "--quiet"}, opts);
    if (diff_res.exit_code == 0) {
        sanbot::log::info("No changes in docs/ to commit.");
        return true;
    }

    auto commit_res = core::run_process(
        {"git", "commit", "-m", "chore(pages): update sanitizer reports"},
        opts);
    if (commit_res.exit_code != 0) {
        sanbot::log::warn("git commit docs failed: " + commit_res.stderr_data);
        return false;
    }

    auto pull_res = core::run_process(
        {"git", "pull", "--rebase", "--autostash", "origin", "main"},
        opts);
    if (pull_res.exit_code != 0) {
        sanbot::log::warn("git pull --rebase failed, aborting rebase: " + pull_res.stderr_data);
        (void)core::run_process({"git", "rebase", "--abort"}, opts);
        return false;
    }

    auto push_res = core::run_process({"git", "push", "origin", "main"}, opts);
    if (push_res.exit_code != 0) {
        sanbot::log::warn("git push docs failed: " + push_res.stderr_data);
        return false;
    }

    sanbot::log::info("Published updated reports to GitHub Pages.");
    return true;
}

}
