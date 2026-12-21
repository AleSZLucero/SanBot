#include "ingest/mail_parser.hpp"

#include <cctype>
#include <cstdlib>
#include <vector>

namespace sanbot::ingest {

namespace {

std::string_view trim(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

bool iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string strip_angle_brackets(std::string_view sv) {
    sv = trim(sv);
    if (sv.size() >= 2 && sv.front() == '<' && sv.back() == '>') {
        sv.remove_prefix(1);
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

std::vector<std::pair<std::string, std::string>> extract_headers(std::string_view raw) {
    std::vector<std::pair<std::string, std::string>> headers;
    std::size_t pos = 0;

    while (pos < raw.size()) {
        std::size_t eol = raw.find('\n', pos);
        std::string_view line = (eol == std::string_view::npos)
                                    ? raw.substr(pos)
                                    : raw.substr(pos, eol - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.empty()) {
            break; 
        }

        if ((line.front() == ' ' || line.front() == '\t') && !headers.empty()) {
            headers.back().second.push_back(' ');
            headers.back().second.append(trim(line));
        } else {
            auto colon = line.find(':');
            if (colon != std::string_view::npos) {
                std::string key(trim(line.substr(0, colon)));
                std::string val(trim(line.substr(colon + 1)));
                headers.emplace_back(std::move(key), std::move(val));
            }
        }

        if (eol == std::string_view::npos) break;
        pos = eol + 1;
    }
    return headers;
}

bool parse_bracket_tag(std::string_view tag, int& version, int& part, int& total) noexcept {
    bool has_patch = false;
    for (std::size_t i = 0; i + 5 <= tag.size(); ++i) {
        if (iequals(tag.substr(i, 5), "PATCH") || (i + 4 <= tag.size() && iequals(tag.substr(i, 4), "PULL"))) {
            has_patch = true;
            break;
        }
    }
    if (!has_patch) return false;

    std::size_t i = 0;
    while (i < tag.size()) {
        if ((tag[i] == 'v' || tag[i] == 'V') && i + 1 < tag.size() &&
            std::isdigit(static_cast<unsigned char>(tag[i + 1]))) {
            int v = 0;
            std::size_t j = i + 1;
            while (j < tag.size() && std::isdigit(static_cast<unsigned char>(tag[j]))) {
                v = v * 10 + (tag[j] - '0');
                ++j;
            }
            if (v > 0) version = v;
            i = j;
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(tag[i]))) {
            int lhs = 0;
            std::size_t j = i;
            while (j < tag.size() && std::isdigit(static_cast<unsigned char>(tag[j]))) {
                lhs = lhs * 10 + (tag[j] - '0');
                ++j;
            }
            if (j < tag.size() && tag[j] == '/' && j + 1 < tag.size() &&
                std::isdigit(static_cast<unsigned char>(tag[j + 1]))) {
                int rhs = 0;
                std::size_t k = j + 1;
                while (k < tag.size() && std::isdigit(static_cast<unsigned char>(tag[k]))) {
                    rhs = rhs * 10 + (tag[k] - '0');
                    ++k;
                }
                if (rhs > 0 && lhs <= rhs) {
                    part = lhs;
                    total = rhs;
                }
                i = k;
                continue;
            }
        }
        ++i;
    }
    return true;
}

} 

std::optional<ParsedPatchMail> parse_patch_email(std::string_view raw_rfc2822) {
    auto headers = extract_headers(raw_rfc2822);
    std::string message_id;
    std::string subject;
    std::string from;
    std::string date;
    std::string in_reply_to;

    for (const auto& [k, v] : headers) {
        if (iequals(k, "Message-ID"))       message_id = strip_angle_brackets(v);
        else if (iequals(k, "Subject"))     subject = v;
        else if (iequals(k, "From"))        from = v;
        else if (iequals(k, "Date"))        date = v;
        else if (iequals(k, "In-Reply-To")) in_reply_to = strip_angle_brackets(v);
    }

    if (message_id.empty() || subject.empty()) {
        return std::nullopt;
    }

    std::string_view subj_sv = trim(subject);
    if (subj_sv.size() >= 3 && iequals(subj_sv.substr(0, 3), "Re:")) {
        return std::nullopt; 
    }

    auto open_b = subj_sv.find('[');
    auto close_b = (open_b == std::string_view::npos) ? std::string_view::npos : subj_sv.find(']', open_b);
    if (open_b == std::string_view::npos || close_b == std::string_view::npos) {
        return std::nullopt;
    }

    int version = 1;
    int part = 1;
    int total = 1;
    if (!parse_bracket_tag(subj_sv.substr(open_b + 1, close_b - open_b - 1), version, part, total)) {
        return std::nullopt;
    }

    ParsedPatchMail out;
    out.message_id = message_id;
    out.subject = std::string(subj_sv);
    out.clean_subject = std::string(trim(subj_sv.substr(close_b + 1)));
    out.author = from.empty() ? "Unknown" : from;
    out.date_utc = date.empty() ? "Unknown" : date;
    out.version = version;
    out.part_index = part;
    out.total_parts = total;

    if (total > 1 && part >= 1 && !in_reply_to.empty()) {
        out.series_id = in_reply_to;
    } else {
        out.series_id = message_id;
    }

    return out;
}

} 
