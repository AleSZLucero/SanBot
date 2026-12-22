#include "ingest/mail_parser.hpp"
#include "runner/diff_router.hpp"
#include "runner/sanitizer.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size > 256 * 1024) {
        return 0;
    }

    std::string_view input(reinterpret_cast<const char*>(data), size);

    auto mail = sanbot::ingest::parse_patch_email(input);
    (void)mail;

    auto finding = sanbot::runner::parse_sanitizer_output(input);
    (void)finding;

    auto files = sanbot::runner::extract_changed_files(input);
    (void)files;

    return 0;
}
