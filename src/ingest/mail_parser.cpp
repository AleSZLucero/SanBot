#include "ingest/mail_parser.hpp"

#include <array>
#include <cctype>
#include <cstdint>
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

int hex_val(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

int b64_val(unsigned char c) noexcept {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

std::string decode_q_text(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '_') {
            out.push_back(' ');
        } else if (text[i] == '=' && i + 2 < text.size()) {
            const int hi = hex_val(text[i + 1]);
            const int lo = hex_val(text[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
            out.push_back(text[i]);
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

std::string decode_b_text(std::string_view text) {
    std::string out;
    out.reserve((text.size() * 3) / 4);
    std::uint32_t acc = 0;
    int bits = 0;

    for (char ch : text) {
        if (ch == '=') break;
        const int v = b64_val(static_cast<unsigned char>(ch));
        if (v < 0) continue;
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xFFu));
        }
    }
    return out;
}

std::string decode_single_encoded_word(std::string_view word, bool& ok) {
    ok = false;
    if (!word.starts_with("=?") || !word.ends_with("?=") || word.size() < 8) {
        return std::string(word);
    }

    std::string_view inner = word.substr(2, word.size() - 4);
    const auto q1 = inner.find('?');
    if (q1 == std::string_view::npos || q1 == 0) return std::string(word);

    const auto q2 = inner.find('?', q1 + 1);
    if (q2 == std::string_view::npos || q2 != q1 + 2) return std::string(word);

    std::string_view charset = inner.substr(0, q1);
    if (const auto star = charset.find('*'); star != std::string_view::npos) {
        charset = charset.substr(0, star);
    }
    if (charset.empty()) return std::string(word);

    const char enc = inner[q1 + 1];
    const std::string_view payload = inner.substr(q2 + 1);

    std::string decoded_bytes;
    if (enc == 'Q' || enc == 'q') {
        decoded_bytes = decode_q_text(payload);
    } else if (enc == 'B' || enc == 'b') {
        decoded_bytes = decode_b_text(payload);
    } else {
        return std::string(word);
    }

    if (iequals(charset, "ISO-8859-1") || iequals(charset, "LATIN1")) {
        std::string utf8;
        utf8.reserve(decoded_bytes.size() * 2);
        for (char ch : decoded_bytes) {
            const auto b = static_cast<unsigned char>(ch);
            if (b < 0x80u) {
                utf8.push_back(static_cast<char>(b));
            } else {
                utf8.push_back(static_cast<char>(0xC0u | (b >> 6)));
                utf8.push_back(static_cast<char>(0x80u | (b & 0x3Fu)));
            }
        }
        ok = true;
        return utf8;
    }

    ok = true;
    return decoded_bytes;
}

std::string decode_rfc2047(std::string_view input) {
    std::string out;
    out.reserve(input.size());

    std::size_t pos = 0;
    bool prev_was_encoded = false;
    std::string pending_ws;

    while (pos < input.size()) {
        if (std::isspace(static_cast<unsigned char>(input[pos]))) {
            pending_ws.push_back(input[pos]);
            ++pos;
            continue;
        }

        if (input.substr(pos).starts_with("=?")) {
            const auto q1 = input.find('?', pos + 2);
            const auto q2 = (q1 != std::string_view::npos) ? input.find('?', q1 + 1) : std::string_view::npos;
            const auto end = (q2 != std::string_view::npos) ? input.find("?=", q2 + 1) : std::string_view::npos;

            if (end != std::string_view::npos) {
                const std::string_view candidate = input.substr(pos, (end + 2) - pos);
                bool has_ws = false;
                for (char c : candidate) {
                    if (std::isspace(static_cast<unsigned char>(c))) {
                        has_ws = true;
                        break;
                    }
                }

                if (!has_ws) {
                    bool decoded_ok = false;
                    std::string decoded = decode_single_encoded_word(candidate, decoded_ok);
                    if (decoded_ok) {
                        if (!prev_was_encoded) {
                            out.append(pending_ws);
                        }
                        pending_ws.clear();
                        out.append(decoded);
                        prev_was_encoded = true;
                        pos = end + 2;
                        continue;
                    }
                }
            }
        }

        out.append(pending_ws);
        pending_ws.clear();
        prev_was_encoded = false;

        while (pos < input.size() && !std::isspace(static_cast<unsigned char>(input[pos]))) {
            if (input.substr(pos).starts_with("=?")) {
                break;
            }
            out.push_back(input[pos]);
            ++pos;
        }
    }

    out.append(pending_ws);
    return out;
}

std::string strip_angle_brackets(std::string_view sv) {
    sv = trim(sv);
    if (sv.size() >= 2 && sv.front() == '<' && sv.back() == '>') {
        sv.remove_prefix(1);
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

std::vector<std::string> extract_reference_ids(std::string_view refs) {
    std::vector<std::string> ids;
    std::size_t pos = 0;
    while (pos < refs.size()) {
        const auto lt = refs.find('<', pos);
        if (lt == std::string_view::npos) {
            if (ids.empty()) {
                std::string single = strip_angle_brackets(refs);
                if (!single.empty()) ids.push_back(std::move(single));
            }
            break;
        }
        const auto gt = refs.find('>', lt + 1);
        if (gt == std::string_view::npos) break;
        std::string_view id = trim(refs.substr(lt + 1, gt - lt - 1));
        if (!id.empty()) {
            ids.emplace_back(id);
        }
        pos = gt + 1;
    }
    return ids;
}

std::string resolve_series_root(const std::vector<std::string>& refs,
                                const std::string& in_reply_to,
                                int version,
                                int part) {
    if (part == 1) {
        if (!in_reply_to.empty() && (refs.empty() || refs.back() == in_reply_to)) {
            return in_reply_to;
        }
        return {};
    }

    if (refs.empty()) {
        return in_reply_to;
    }

    if (refs.size() >= 3 && version > 1) {
        return refs[1];
    }

    if (refs.size() == 2 && version > 1 && !in_reply_to.empty() && refs[1] == in_reply_to) {
        return refs[1];
    }

    return refs.front();
}

std::string extract_email_addr(std::string_view from) {
    const auto lt = from.find('<');
    const auto gt = (lt != std::string_view::npos) ? from.find('>', lt + 1) : std::string_view::npos;
    if (lt != std::string_view::npos && gt != std::string_view::npos && gt > lt + 1) {
        return std::string(trim(from.substr(lt + 1, gt - lt - 1)));
    }
    return std::string(trim(from));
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
            bool overflow = false;
            std::size_t j = i + 1;
            while (j < tag.size() && std::isdigit(static_cast<unsigned char>(tag[j]))) {
                if (v > 100000) {
                    overflow = true;
                } else {
                    v = v * 10 + (tag[j] - '0');
                }
                ++j;
            }
            if (!overflow && v > 0) version = v;
            i = j;
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(tag[i]))) {
            int lhs = 0;
            bool lhs_overflow = false;
            std::size_t j = i;
            while (j < tag.size() && std::isdigit(static_cast<unsigned char>(tag[j]))) {
                if (lhs > 100000) {
                    lhs_overflow = true;
                } else {
                    lhs = lhs * 10 + (tag[j] - '0');
                }
                ++j;
            }
            if (j < tag.size() && tag[j] == '/' && j + 1 < tag.size() &&
                std::isdigit(static_cast<unsigned char>(tag[j + 1]))) {
                int rhs = 0;
                bool rhs_overflow = false;
                std::size_t k = j + 1;
                while (k < tag.size() && std::isdigit(static_cast<unsigned char>(tag[k]))) {
                    if (rhs > 100000) {
                        rhs_overflow = true;
                    } else {
                        rhs = rhs * 10 + (tag[k] - '0');
                    }
                    ++k;
                }
                if (!lhs_overflow && !rhs_overflow && rhs > 0 && lhs <= rhs) {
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
    std::vector<std::string> references;

    for (const auto& [k, v] : headers) {
        if (iequals(k, "Message-ID"))       message_id = strip_angle_brackets(v);
        else if (iequals(k, "Subject"))     subject = decode_rfc2047(v);
        else if (iequals(k, "From"))        from = decode_rfc2047(v);
        else if (iequals(k, "Date"))        date = v;
        else if (iequals(k, "In-Reply-To")) in_reply_to = strip_angle_brackets(v);
        else if (iequals(k, "References"))  references = extract_reference_ids(v);
    }

    if (message_id.empty() || subject.empty()) {
        return std::nullopt;
    }

    std::string_view subj_sv = trim(subject);
    if (!subj_sv.starts_with('[')) {
        return std::nullopt;
    }

    auto close_b = subj_sv.find(']', 1);
    if (close_b == std::string_view::npos) {
        return std::nullopt;
    }

    int version = 1;
    int part = 1;
    int total = 1;
    if (!parse_bracket_tag(subj_sv.substr(1, close_b - 1), version, part, total)) {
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

    const std::string thread_root = resolve_series_root(references, in_reply_to, version, part);

    if (total <= 1 || part == 0) {
        out.series_id = message_id;
    } else if (!thread_root.empty()) {
        out.series_id = thread_root;
    } else if (part == 1) {
        out.series_id = message_id;
    } else {
        out.series_id = "unthreaded:" + extract_email_addr(out.author) +
                        ":v" + std::to_string(version) +
                        ":n" + std::to_string(total);
    }

    return out;
}

}
