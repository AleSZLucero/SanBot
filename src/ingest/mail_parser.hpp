#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace sanbot::ingest {

struct ParsedPatchMail {
    std::string message_id;
    std::string series_id;
    std::string subject;
    std::string clean_subject;
    std::string author;
    std::string date_utc;
    int version{1};
    int part_index{1};
    int total_parts{1};
};

[[nodiscard]] std::optional<ParsedPatchMail> parse_patch_email(std::string_view raw_rfc2822);

} 
