#include "ingest/mail_parser.hpp"
#include "runner/diff_router.hpp"
#include "runner/sanitizer.hpp"

#include <cstddef>
#include <cstdint>
#include <fuzzer/FuzzedDataProvider.h>
#include <string>
#include <string_view>
#include <vector>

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

    FuzzedDataProvider fdp(data, size);
    const std::string meson_list = fdp.ConsumeRandomLengthString(32 * 1024);
    const std::string qos_list = fdp.ConsumeRemainingBytesAsString();

    sanbot::runner::ExecutionPlan plan;
    plan.targets = {"x86_64-softmmu", "aarch64-softmmu"};
    plan.tests = {"suite:unit", "qtest-x86_64/qos-test", "qtest-aarch64/qos-test"};

    sanbot::runner::augment_plan_with_meson_tests(plan, files, meson_list);
    auto pruned = sanbot::runner::filter_unavailable_meson_tests(plan, meson_list);
    (void)pruned;

    auto subpaths = sanbot::runner::resolve_qgraph_subpaths(files, qos_list);
    if (subpaths.size() > 8) {
        __builtin_trap();
    }
    for (const auto& sp : subpaths) {
        if (sp.empty() || sp.front() != '/') {
            __builtin_trap();
        }
    }

    return 0;
}
