#include "core/config.hpp"
#include "core/db.hpp"
#include "export/web_exporter.hpp"
#include "ingest/mail_parser.hpp"
#include "runner/diff_router.hpp"
#include "runner/sanitizer.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) noexcept {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] %s\n", msg);
        ++g_failures;
    }
}

bool has_item(const std::vector<std::string>& vec, const std::string& val) noexcept {
    return std::find(vec.begin(), vec.end(), val) != vec.end();
}

void test_mail_parser() {
    const std::string raw_patch =
        "Message-ID: <202612210101.999-2-dev@example.org>\n"
        "In-Reply-To: <202612210101.999-1-dev@example.org>\n"
        "From: Dev <dev@example.org>\n"
        "Date: Mon, 21 Dec 2026 01:01:00 +0000\n"
        "Subject: [PATCH v3 2/5] hw/arm: fix memory leak in timer\n\n"
        "diff --git a/hw/arm/timer.c b/hw/arm/timer.c\n";

    auto parsed = sanbot::ingest::parse_patch_email(raw_patch);
    check(parsed.has_value(), "parse_patch_email should parse valid patch");
    if (parsed) {
        check(parsed->version == 3, "version should be 3");
        check(parsed->part_index == 2, "part_index should be 2");
        check(parsed->total_parts == 5, "total_parts should be 5");
        check(parsed->series_id == "202612210101.999-1-dev@example.org", "series_id should link to cover letter");
    }

    const std::string reply_mail =
        "Message-ID: <reply-1@example.org>\n"
        "Subject: Re: [PATCH v3 2/5] hw/arm: fix memory leak in timer\n\n"
        "Looks good to me.\n";
    check(!sanbot::ingest::parse_patch_email(reply_mail).has_value(), "Re: replies must be ignored");
}

void test_diff_router() {
    sanbot::core::SubsystemsConfig cfg;
    cfg.rules = {
        {"arm", {"hw/arm/"}, {"aarch64-softmmu"}, {"suite:unit", "suite:qtest-aarch64"}},
        {"storage", {"hw/ide/"}, {"x86_64-softmmu", "aarch64-softmmu"}, {"suite:unit"}}
    };

    auto doc_plan = sanbot::runner::build_execution_plan({"docs/README.rst"}, cfg, "x86_64");
    check(doc_plan.skip, "docs-only changes must be skipped");

    auto arm_plan = sanbot::runner::build_execution_plan({"hw/arm/virt.c"}, cfg, "x86_64");
    check(!arm_plan.skip, "hw/arm/virt.c must not be skipped");
    check(arm_plan.targets.size() == 1 && arm_plan.targets[0] == "aarch64-softmmu", "arm target routing");

    auto fallback_x86 = sanbot::runner::build_execution_plan({"hw/unknown/foo.c"}, cfg, "x86_64");
    check(fallback_x86.targets.size() == 1 && fallback_x86.targets[0] == "x86_64-softmmu", "x86_64 fallback target");

    auto fallback_arm64 = sanbot::runner::build_execution_plan({"hw/unknown/foo.c"}, cfg, "aarch64");
    check(fallback_arm64.targets.size() == 1 && fallback_arm64.targets[0] == "aarch64-softmmu", "aarch64 fallback target");

    const std::string fake_meson_list =
        "qemu:unit / check-qdict\n"
        "qemu:qtest-x86_64 / ahci-test\n"
        "qemu:qtest-aarch64 / virt-test\n";

    auto ide_plan = sanbot::runner::build_execution_plan({"hw/ide/ahci.c"}, cfg, "x86_64");
    sanbot::runner::augment_plan_with_meson_tests(ide_plan, {"hw/ide/ahci.c"}, fake_meson_list);
    check(has_item(ide_plan.tests, "qtest-x86_64/ahci-test"), "must add registered x86_64 ahci-test");
    check(!has_item(ide_plan.tests, "qtest-aarch64/ahci-test"), "must not add unregistered aarch64 ahci-test");

    sanbot::runner::augment_plan_with_meson_tests(arm_plan, {"hw/arm/virt.c"}, fake_meson_list);
    check(!has_item(arm_plan.tests, "qtest-aarch64/virt-test"), "must not duplicate test when suite:qtest-aarch64 is already present");
}

void test_sanitizer_parser() {
    const std::string lsan_log =
        "=================================================================\n"
        "==1234==ERROR: LeakSanitizer: detected memory leaks\n"
        "Direct leak of 64 byte(s) in 1 object(s) allocated from:\n"
        "    #0 0x5555 in malloc\n";

    auto finding = sanbot::runner::parse_sanitizer_output(lsan_log);
    check(finding.detected, "LSan leak must be detected");
    check(finding.summary.find("Direct leak of 64 byte(s)") != std::string::npos, "LSan summary detail");
}

void test_database_and_slug() {
    sanbot::core::Database db;
    check(db.open(":memory:"), "in-memory SQLite open");

    sanbot::core::SeriesUpsert row;
    row.series_id = "20261221-test@example.org";
    row.subject = "[PATCH] test: check db";
    row.author = "Tester <t@example.org>";
    row.date_utc = "Mon, 21 Dec 2026 00:00:00 +0000";
    row.inbox_name = "qemu-devel";
    row.version = 1;
    row.part_index = 1;
    row.total_parts = 1;
    row.message_id = row.series_id;
    row.raw_subject = row.subject;

    check(db.ingest_patch_message(row), "ingest_patch_message");
    check(db.promote_ready_series(0) == 1, "promote_ready_series");

    auto popped = db.pop_next_queued_series();
    check(popped.has_value() && popped->series_id == row.series_id, "pop_next_queued_series");
    check(db.recover_stale_running_series(0) == 1, "recover_stale_running_series");

    auto popped_again = db.pop_next_queued_series();
    check(popped_again.has_value(), "pop recovered series");
    check(db.finish_series_run(row.series_id, "PASS", "", "x86_64-softmmu", "logs/test.txt"), "finish_series_run");

    const auto slug = sanbot::export_web::make_safe_log_filename("a/b@c:d");
    check(slug == "logs/a_b_c_d.txt", "safe log filename sanitization");
}

} // namespace

int main() {
    test_mail_parser();
    test_diff_router();
    test_sanitizer_parser();
    test_database_and_slug();

    if (g_failures > 0) {
        std::fprintf(stderr, "Unit tests failed: %d\n", g_failures);
        return 1;
    }
    std::fprintf(stdout, "All SanBot unit tests passed cleanly.\n");
    return 0;
}
