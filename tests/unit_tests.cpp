#include "core/config.hpp"
#include "core/db.hpp"
#include "export/web_exporter.hpp"
#include "ingest/mail_parser.hpp"
#include "runner/diff_router.hpp"
#include "runner/report_formatter.hpp"
#include "runner/sanitizer.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#ifndef SANBOT_VERSION
#define SANBOT_VERSION "0.0.0-dev"
#endif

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

std::string read_file_str(const std::filesystem::path& p) {
    std::ifstream ifs(p);
    if (!ifs.is_open()) return {};
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::filesystem::path find_subsystems_toml() {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path dir = fs::current_path(ec);
    for (int depth = 0; depth < 6 && !dir.empty(); ++depth) {
        fs::path candidate = dir / "config" / "subsystems.toml";
        if (fs::exists(candidate, ec)) {
            return candidate;
        }
        fs::path parent = dir.parent_path();
        if (parent == dir) break;
        dir = parent;
    }
    return "config/subsystems.toml";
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

    const std::string refs_patch =
        "Message-ID: <202612210101.999-3-dev@example.org>\n"
        "References: <202612210101.999-0-dev@example.org> <202612210101.999-2-dev@example.org>\n"
        "In-Reply-To: <202612210101.999-2-dev@example.org>\n"
        "From: Dev <dev@example.org>\n"
        "Subject: [PATCH 3/5] hw/arm: third patch\n\n"
        "diff --git a/hw/arm/timer.c b/hw/arm/timer.c\n";

    auto parsed_refs = sanbot::ingest::parse_patch_email(refs_patch);
    check(parsed_refs.has_value(), "References header patch must parse");
    if (parsed_refs) {
        check(parsed_refs->series_id == "202612210101.999-0-dev@example.org",
              "References root must take precedence over chained In-Reply-To");
    }

    const std::string v2_cover =
        "Message-ID: <v2-cover@example.org>\n"
        "In-Reply-To: <v1-cover@example.org>\n"
        "References: <v1-cover@example.org>\n"
        "From: Dev <dev@example.org>\n"
        "Subject: [PATCH v2 0/2] hw/arm: follow-up series\n\n"
        "Cover letter\n";

    auto p_v2_0 = sanbot::ingest::parse_patch_email(v2_cover);
    check(p_v2_0.has_value() && p_v2_0->series_id == "v2-cover@example.org",
          "v2 cover letter replying to v1 must start a new series_id");

    const std::string v2_part1 =
        "Message-ID: <v2-part1@example.org>\n"
        "In-Reply-To: <v2-cover@example.org>\n"
        "References: <v1-cover@example.org> <v2-cover@example.org>\n"
        "From: Dev <dev@example.org>\n"
        "Subject: [PATCH v2 1/2] hw/arm: first patch\n\n"
        "diff --git a/hw/arm/timer.c b/hw/arm/timer.c\n";

    auto p_v2_1 = sanbot::ingest::parse_patch_email(v2_part1);
    check(p_v2_1.has_value() && p_v2_1->series_id == "v2-cover@example.org",
          "v2 1/2 must link to v2 cover rather than v1 root");

    const std::string v2_part2 =
        "Message-ID: <v2-part2@example.org>\n"
        "In-Reply-To: <v2-cover@example.org>\n"
        "References: <v1-cover@example.org> <v2-cover@example.org>\n"
        "From: Dev <dev@example.org>\n"
        "Subject: [PATCH v2 2/2] hw/arm: second patch\n\n"
        "diff --git a/hw/arm/timer.c b/hw/arm/timer.c\n";

    auto p_v2_2 = sanbot::ingest::parse_patch_email(v2_part2);
    check(p_v2_2.has_value() && p_v2_2->series_id == "v2-cover@example.org",
          "v2 2/2 must link to v2 cover rather than v1 root");

    const std::string v2_nocover_1 =
        "Message-ID: <v2-nc-1@example.org>\n"
        "References: <v1-nc-1@example.org>\n"
        "From: Dev <dev@example.org>\n"
        "Subject: [PATCH v2 1/2] hw/net: first patch\n\n"
        "diff --git a/hw/net/e1000.c b/hw/net/e1000.c\n";

    auto p_nc1 = sanbot::ingest::parse_patch_email(v2_nocover_1);
    check(p_nc1.has_value() && p_nc1->series_id == "v2-nc-1@example.org",
          "v2 1/2 without cover letter must start new series_id");

    const std::string v2_nocover_2 =
        "Message-ID: <v2-nc-2@example.org>\n"
        "In-Reply-To: <v2-nc-1@example.org>\n"
        "References: <v1-nc-1@example.org> <v2-nc-1@example.org>\n"
        "From: Dev <dev@example.org>\n"
        "Subject: [PATCH v2 2/2] hw/net: second patch\n\n"
        "diff --git a/hw/net/e1000.c b/hw/net/e1000.c\n";

    auto p_nc2 = sanbot::ingest::parse_patch_email(v2_nocover_2);
    check(p_nc2.has_value() && p_nc2->series_id == "v2-nc-1@example.org",
          "v2 2/2 without cover letter must link to v2 1/2");

    const std::string no_cover_part1 =
        "Message-ID: <part1@example.org>\n"
        "From: Dev <dev@example.org>\n"
        "Subject: [PATCH v2 1/3] hw/net: first patch without cover\n\n"
        "diff --git a/hw/net/e1000.c b/hw/net/e1000.c\n";

    auto p1 = sanbot::ingest::parse_patch_email(no_cover_part1);
    check(p1.has_value() && p1->series_id == "part1@example.org",
          "Part 1 without In-Reply-To must act as series root");

    const std::string orphan_part2 =
        "Message-ID: <part2@example.org>\n"
        "From: Dev <dev@example.org>\n"
        "Subject: [PATCH v2 2/3] hw/net: second patch without thread headers\n\n"
        "diff --git a/hw/net/e1000.c b/hw/net/e1000.c\n";

    auto p2 = sanbot::ingest::parse_patch_email(orphan_part2);
    check(p2.has_value() && p2->series_id == "unthreaded:dev@example.org:v2:n3",
          "Orphan part > 1 without thread headers must produce synthetic unthreaded key");

    const std::string reply_mail =
        "Message-ID: <reply-1@example.org>\n"
        "Subject: Re: [PATCH v3 2/5] hw/arm: fix memory leak in timer\n\n"
        "Looks good to me.\n";
    check(!sanbot::ingest::parse_patch_email(reply_mail).has_value(), "Re: replies must be ignored");

    const std::string discussion_mail =
        "Message-ID: <87zetxwuar.fsf@pond.sub.org>\n"
        "Subject: Assignments to DeviceState @id considered suspicious (was: [PATCH] hw/i2c: pca954x: do not overwrite DeviceState::id in realize)\n\n"
        "Thoughts?\n";
    check(!sanbot::ingest::parse_patch_email(discussion_mail).has_value(),
          "Discussion threads with (was: [PATCH]) must be ignored");

    const std::string mime_patch =
        "Message-ID: <20261222-mime@example.org>\n"
        "From: =?utf-8?q?Oscar_Alejandro_S=C3=A1nchez?= =?utf-8?q?_Lucero?= <aleszlucero@gmail.com>\n"
        "Subject: [PATCH] =?UTF-8*es?B?aHcvcGNpOiBmaXggbWVtb3J5?= =?ISO-8859-1?Q?_leaks_en_espa=F1ol?=\n\n"
        "diff --git a/hw/pci/pci.c b/hw/pci/pci.c\n";

    auto parsed_mime = sanbot::ingest::parse_patch_email(mime_patch);
    check(parsed_mime.has_value(), "RFC 2047 patch email must parse");
    if (parsed_mime) {
        check(parsed_mime->author == "Oscar Alejandro Sánchez Lucero <aleszlucero@gmail.com>",
              "RFC 2047 Q-encoding and adjacent whitespace collapse in From");
        check(parsed_mime->clean_subject == "hw/pci: fix memory leaks en español",
              "RFC 2047 Base64 + ISO-8859-1 + language tag in Subject");
    }
}

void test_diff_router() {
    sanbot::core::SubsystemsConfig cfg;
    cfg.rules = {
        {"arm", {"hw/arm/"}, {"aarch64-softmmu"}, {"suite:unit", "suite:qtest-aarch64"}},
        {"storage", {"hw/ide/", "hw/i2c/", "hw/virtio/"}, {"x86_64-softmmu", "aarch64-softmmu"}, {"suite:unit", "qtest-x86_64/qos-test", "qtest-aarch64/qos-test"}}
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

    const std::string fast_meson_list =
        "qemu:unit / check-qdict\n"
        "qemu:qtest-x86_64 / ahci-test\n"
        "qemu:qtest-aarch64 / virt-test\n";

    auto ide_plan = sanbot::runner::build_execution_plan({"hw/ide/ahci.c"}, cfg, "x86_64");
    sanbot::runner::augment_plan_with_meson_tests(ide_plan, {"hw/ide/ahci.c"}, fast_meson_list);
    check(has_item(ide_plan.tests, "qtest-x86_64/ahci-test"), "must add registered x86_64 ahci-test");
    check(!has_item(ide_plan.tests, "qtest-aarch64/ahci-test"), "must not add unregistered aarch64 ahci-test");

    auto pruned = sanbot::runner::filter_unavailable_meson_tests(ide_plan, fast_meson_list);
    check(has_item(ide_plan.tests, "suite:unit"), "suite entries must remain after filtering");
    check(has_item(ide_plan.tests, "qtest-x86_64/ahci-test"), "fast qtest must remain after filtering");
    check(!has_item(ide_plan.tests, "qtest-x86_64/qos-test"), "slow qos-test must be pruned when absent");
    check(has_item(pruned, "qtest-x86_64/qos-test") && has_item(pruned, "qtest-aarch64/qos-test"),
          "pruned list must return excluded slow tests");

    sanbot::runner::augment_plan_with_meson_tests(arm_plan, {"hw/arm/virt.c"}, fast_meson_list);
    check(!has_item(arm_plan.tests, "qtest-aarch64/virt-test"), "must not duplicate test when suite:qtest-aarch64 is already present");

    const std::string fake_qgraph_list =
        "/x86_64/pc/i440FX-pcihost/pci-bus-pc/pci-bus/virtio-blk-pci/virtio-blk/virtio-blk-tests/indirect\n"
        "/x86_64/pc/i440FX-pcihost/pci-bus-pc/pci-bus/virtio-blk-pci/virtio-blk/virtio-blk-tests/basic\n"
        "/arm/npcm750-evb/npcm7xx-smbus/i2c-bus/pmbus-device/pmbus-tests/read-status\n"
        "/arm/npcm750-evb/npcm7xx-smbus/i2c-bus/pca954x/pca9548/pca954x-tests/mux-select\n";

    auto pmbus_paths = sanbot::runner::resolve_qgraph_subpaths({"hw/i2c/pmbus_core.c"}, fake_qgraph_list);
    check(pmbus_paths.size() == 1 &&
          pmbus_paths[0] == "/arm/npcm750-evb/npcm7xx-smbus/i2c-bus/pmbus-device",
          "resolve_qgraph_subpaths should match pmbus-device node from pmbus_core.c");

    auto pca_paths = sanbot::runner::resolve_qgraph_subpaths({"hw/i2c/i2c_mux_pca954x.c"}, fake_qgraph_list);
    check(pca_paths.size() == 1 &&
          pca_paths[0] == "/arm/npcm750-evb/npcm7xx-smbus/i2c-bus/pca954x",
          "resolve_qgraph_subpaths should match pca954x node from i2c_mux_pca954x.c");

    auto vblk_paths = sanbot::runner::resolve_qgraph_subpaths({"hw/block/virtio-blk.c"}, fake_qgraph_list);
    check(vblk_paths.size() == 1 &&
          vblk_paths[0] == "/x86_64/pc/i440FX-pcihost/pci-bus-pc/pci-bus/virtio-blk-pci",
          "resolve_qgraph_subpaths should deduplicate subtests to parent virtio-blk-pci node");
}

void test_real_subsystems_config() {
    const auto toml_path = find_subsystems_toml();
    auto real_cfg = sanbot::core::load_subsystems(toml_path.string());
    check(real_cfg.has_value(), "config/subsystems.toml must load cleanly");
    if (!real_cfg) return;

    check(real_cfg->rules.size() >= 18, "subsystems.toml must contain split subsystem definitions");

    std::set<std::string> seen_names;
    for (const auto& rule : real_cfg->rules) {
        check(!rule.name.empty(), "subsystem rule must have a non-empty name");
        check(seen_names.insert(rule.name).second, "subsystem rule names must be unique");
        check(!rule.paths.empty(), "subsystem rule must define at least one path prefix");
        check(!rule.targets.empty(), "subsystem rule must define at least one target");
        check(!rule.tests.empty(), "subsystem rule must define at least one test or suite");
    }

    auto sparc_plan = sanbot::runner::build_execution_plan({"target/sparc/fpu_helper.c"}, *real_cfg, "aarch64");
    check(has_item(sparc_plan.matched_subsystems, "sparc"), "sparc subsystem must match target/sparc/");
    check(has_item(sparc_plan.targets, "sparc-softmmu") && has_item(sparc_plan.targets, "sparc64-softmmu"),
          "sparc must target sparc-softmmu and sparc64-softmmu");
    check(has_item(sparc_plan.tests, "suite:qtest-sparc") && has_item(sparc_plan.tests, "suite:qtest-sparc64"),
          "sparc must run qtest-sparc and qtest-sparc64");

    auto hex_plan = sanbot::runner::build_execution_plan({"target/hexagon/translate.c"}, *real_cfg, "aarch64");
    check(has_item(hex_plan.matched_subsystems, "hexagon"), "hexagon subsystem must match target/hexagon/");
    check(hex_plan.targets.size() == 1 && hex_plan.targets[0] == "hexagon-linux-user",
          "hexagon must target hexagon-linux-user only");

    auto sensor_plan = sanbot::runner::build_execution_plan({"hw/sensor/max34451.c"}, *real_cfg, "aarch64");
    check(has_item(sensor_plan.matched_subsystems, "peripherals"), "hw/sensor/ must match peripherals");

    auto mig_plan = sanbot::runner::build_execution_plan({"migration/ram.c"}, *real_cfg, "x86_64");
    check(has_item(mig_plan.matched_subsystems, "migration-and-io"), "migration/ must match migration-and-io");
    check(has_item(mig_plan.tests, "qtest-x86_64/migration-test"), "migration must include migration-test");

    auto fpu_plan = sanbot::runner::build_execution_plan({"fpu/softfloat.c"}, *real_cfg, "x86_64");
    check(has_item(fpu_plan.tests, "suite:softfloat"), "fpu must run suite:softfloat");

    auto ppc_plan = sanbot::runner::build_execution_plan({"hw/ppc/spapr.c"}, *real_cfg, "x86_64");
    check(has_item(ppc_plan.matched_subsystems, "ppc"), "ppc subsystem must match hw/ppc/");
    check(ppc_plan.targets.size() == 1 && ppc_plan.targets[0] == "ppc64-softmmu",
          "ppc must build only ppc64-softmmu");
    check(has_item(ppc_plan.tests, "suite:qtest-ppc64") && !has_item(ppc_plan.tests, "suite:qtest-s390x"),
          "ppc must run only suite:qtest-ppc64");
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

    const std::string false_positive_log =
        "qemu-system-x86_64: runtime error: invalid device configuration\n"
        "Ok: 95\n";
    auto no_ub = sanbot::runner::parse_sanitizer_output(false_positive_log);
    check(!no_ub.detected, "Plain 'runtime error:' without file:line:col must not trigger UBSan");

    const std::string real_ubsan_log =
        "../../worktree-run/hw/virtio/virtio.c:104:12: runtime error: shift exponent 32 is too large\n";
    auto ub_finding = sanbot::runner::parse_sanitizer_output(real_ubsan_log);
    check(ub_finding.detected, "Anchored UBSan file:line:col: runtime error must be detected");
    check(ub_finding.summary.find("shift exponent 32") != std::string::npos, "UBSan summary detail");
}

void test_report_formatter() {
    const std::vector<std::string> targets = {"aarch64-softmmu"};

    sanbot::runner::PatchApplyResult apply_fail;
    apply_fail.ok = false;
    apply_fail.base_hash = "deadbeef";
    apply_fail.error_summary = "git am conflict against QEMU master";
    apply_fail.raw_detail = "Patch failed at 0001";

    auto apply_out = sanbot::runner::format_apply_error("[PATCH] test", targets, apply_fail);
    check(apply_out.status == "APPLY_FAILED", "format_apply_error status");
    check(apply_out.raw_log_text.find("Base: deadbeef") != std::string::npos, "format_apply_error base hash");

    sanbot::runner::BuildOutcome build_fail;
    build_fail.ok = false;
    build_fail.timed_out = false;
    build_fail.error_summary = "Compilation failed under sanitizers";
    build_fail.configure_cmd = "../worktree-run/configure --enable-asan";
    build_fail.raw_detail = "[1/300] Compiling foo.c\nFAILED: libqemu.a.p/foo.c.o\nerror: undeclared identifier 'x'\n";
    for (int i = 0; i < 220; ++i) {
        build_fail.raw_detail += "[2/300] Compiling unrelated_parallel_file_" + std::to_string(i) + ".c\n";
    }
    build_fail.raw_detail += "ninja: build stopped: subcommand failed.\n";

    auto build_out = sanbot::runner::format_build_error("[PATCH] test", "aarch64", "deadbeef", targets, build_fail);
    check(build_out.status == "BUILD_FAILED", "format_build_error status");
    check(build_out.raw_log_text.find("error: undeclared identifier 'x'") != std::string::npos,
          "format_build_error must preserve early compiler error despite >180 trailing lines");
    check(build_out.raw_log_text.find("ninja: build stopped: subcommand failed.") != std::string::npos,
          "format_build_error must preserve trailing ninja summary");

    sanbot::runner::TestRunResult ok_tests;
    ok_tests.exit_code = 0;
    ok_tests.timed_out = false;
    ok_tests.executed_labels = {"suite:unit"};
    ok_tests.combined_log = "Ok: 97\nFail: 0\n";

    sanbot::runner::SanitizerFinding no_finding;
    auto pass_out = sanbot::runner::format_test_report(
        "[PATCH] test", "123@example.org", "aarch64", "deadbeef",
        "../worktree-run/configure", targets, ok_tests, no_finding);
    check(pass_out.status == "PASS", "format_test_report PASS status");
    const std::string expected_header = std::string("SanBot v") + SANBOT_VERSION;
    check(pass_out.raw_log_text.find(expected_header) != std::string::npos, "format_test_report version header");

    sanbot::runner::SanitizerFinding ubsan_finding;
    ubsan_finding.detected = true;
    ubsan_finding.summary = "UBSan: shift exponent 32 is too large";
    ubsan_finding.clean_report = "hw/virtio/virtio.c:100: runtime error: shift exponent 32 is too large";

    auto san_out = sanbot::runner::format_test_report(
        "[PATCH] test", "123@example.org", "aarch64", "deadbeef",
        "../worktree-run/configure", targets, ok_tests, ubsan_finding);
    check(san_out.status == "SANITIZER_ERROR", "format_test_report SANITIZER_ERROR status");
    check(san_out.error_summary == ubsan_finding.summary, "format_test_report sanitizer summary");
}

void test_database_and_exporter() {
    sanbot::core::Database db;
    check(db.open(":memory:"), "in-memory SQLite open");

    sanbot::core::SeriesUpsert row;
    row.series_id = "20261221-test@example.org";
    row.subject = "[PATCH] test: check db & export";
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
    check(popped.has_value() && popped->series_id == row.series_id && popped->has_patch_parts,
          "pop_next_queued_series with patch parts");
    check(db.recover_stale_running_series(0) == 1, "recover_stale_running_series");

    auto popped_again = db.pop_next_queued_series();
    check(popped_again.has_value(), "pop recovered series");

    const auto slug = sanbot::export_web::make_safe_log_filename(row.series_id);
    check(slug == "logs/20261221-test_example.org.txt", "safe log filename sanitization");
    check(db.finish_series_run(row.series_id, "PASS", "", "x86_64-softmmu", slug), "finish_series_run");

    sanbot::core::SeriesUpsert u2;
    u2.series_id = "unthreaded:dev@example.org:v1:n2";
    u2.subject = "[PATCH 2/2] second part";
    u2.author = "Dev <dev@example.org>";
    u2.date_utc = "Mon, 21 Dec 2026 00:01:00 +0000";
    u2.inbox_name = "qemu-devel";
    u2.version = 1;
    u2.part_index = 2;
    u2.total_parts = 2;
    u2.message_id = "msg-part2@example.org";
    u2.raw_subject = u2.subject;
    check(db.ingest_patch_message(u2), "ingest out-of-order orphan part 2");

    sanbot::core::SeriesUpsert u1;
    u1.series_id = "msg-part1@example.org";
    u1.subject = "[PATCH 1/2] first part";
    u1.author = "Dev <dev@example.org>";
    u1.date_utc = "Mon, 21 Dec 2026 00:00:30 +0000";
    u1.inbox_name = "qemu-devel";
    u1.version = 1;
    u1.part_index = 1;
    u1.total_parts = 2;
    u1.message_id = "msg-part1@example.org";
    u1.raw_subject = u1.subject;
    check(db.ingest_patch_message(u1), "ingest root part 1 and reconcile orphan");
    check(db.promote_ready_series(600) == 1, "reconciled 2/2 series promotes immediately without debounce");
    check(db.resolve_fetch_message_id("msg-part1@example.org") == "msg-part1@example.org",
          "resolve_fetch_message_id returns part 1 message_id");

    sanbot::core::SeriesUpsert f1;
    f1.series_id = "fwd-1@example.org";
    f1.subject = "[PATCH 1/2] forward first";
    f1.author = "Alice <alice@example.org>";
    f1.date_utc = "Mon, 21 Dec 2026 00:03:00 +0000";
    f1.inbox_name = "qemu-devel";
    f1.version = 1;
    f1.part_index = 1;
    f1.total_parts = 2;
    f1.message_id = "fwd-1@example.org";
    f1.raw_subject = f1.subject;

    sanbot::core::SeriesUpsert f2 = f1;
    f2.series_id = "unthreaded:alice@example.org:v1:n2";
    f2.subject = "[PATCH 2/2] forward second";
    f2.part_index = 2;
    f2.message_id = "fwd-2@example.org";
    f2.raw_subject = f2.subject;

    check(db.ingest_patch_message(f1) && db.ingest_patch_message(f2),
          "ingest 1/2 real followed by unthreaded 2/2");
    check(db.promote_ready_series(600) == 1,
          "forward-reconciled 2/2 series promotes immediately");

    sanbot::core::SeriesUpsert orphan_cover;
    orphan_cover.series_id = "orphan-cover0@example.org";
    orphan_cover.subject = "[PATCH 0/2] orphan cover only";
    orphan_cover.author = "CoverOnly <cover@example.org>";
    orphan_cover.date_utc = "Mon, 21 Dec 2026 00:01:30 +0000";
    orphan_cover.inbox_name = "qemu-devel";
    orphan_cover.version = 1;
    orphan_cover.part_index = 0;
    orphan_cover.total_parts = 2;
    orphan_cover.message_id = "orphan-cover0@example.org";
    orphan_cover.raw_subject = orphan_cover.subject;

    check(db.ingest_patch_message(orphan_cover), "ingest orphan cover letter");
    check(db.promote_ready_series(0) == 1, "promote orphan cover after debounce");
    auto popped_cover = db.pop_next_queued_series();
    check(popped_cover.has_value() && !popped_cover->has_patch_parts,
          "pop_next_queued_series marks orphan cover as has_patch_parts=false");
    check(db.finish_series_run(orphan_cover.series_id, "SKIPPED", "Orphan cover letter", "", ""),
          "finish orphan cover as SKIPPED");

    sanbot::core::SeriesUpsert c0;
    c0.series_id = "cover0@example.org";
    c0.subject = "[PATCH 0/2] cover";
    c0.author = "Dev2 <dev2@example.org>";
    c0.date_utc = "Mon, 21 Dec 2026 00:02:00 +0000";
    c0.inbox_name = "qemu-devel";
    c0.version = 1;
    c0.part_index = 0;
    c0.total_parts = 2;
    c0.message_id = "cover0@example.org";
    c0.raw_subject = c0.subject;

    sanbot::core::SeriesUpsert c1 = c0;
    c1.subject = "[PATCH 1/2] first";
    c1.part_index = 1;
    c1.message_id = "child1@example.org";
    c1.raw_subject = c1.subject;

    check(db.ingest_patch_message(c0) && db.ingest_patch_message(c1), "ingest cover and child 1");
    check(db.resolve_fetch_message_id("cover0@example.org") == "child1@example.org",
          "resolve_fetch_message_id prefers part_index=1 over cover letter");

    namespace fs = std::filesystem;
    const fs::path tmp_docs = fs::temp_directory_path() / "sanbot-unit-test-docs";
    std::error_code ec;
    fs::remove_all(tmp_docs, ec);

    check(sanbot::export_web::write_raw_log_file(tmp_docs.string(), slug, "All tests passed\n"),
          "write_raw_log_file");

    const std::vector<sanbot::core::InboxConfig> inboxes = {
        {"qemu-devel", "https://example.org", 0}
    };
    check(sanbot::export_web::export_static_site(tmp_docs.string(), SANBOT_VERSION, inboxes, db),
          "export_static_site");

    const std::string data_json = read_file_str(tmp_docs / "data.json");
    const std::string lore_html = read_file_str(tmp_docs / "lore.html");
    const std::string expected_json_ver = std::string("\"daemon_version\": \"") + SANBOT_VERSION + "\"";
    check(data_json.find(expected_json_ver) != std::string::npos, "data.json version");
    check(data_json.find("20261221-test@example.org") != std::string::npos, "data.json series id");
    check(lore_html.find("check db &amp; export") != std::string::npos, "lore.html html escaping");

    fs::remove_all(tmp_docs, ec);
}

} 

int main() {
    test_mail_parser();
    test_diff_router();
    test_real_subsystems_config();
    test_sanitizer_parser();
    test_report_formatter();
    test_database_and_exporter();

    if (g_failures > 0) {
        std::fprintf(stderr, "Unit tests failed: %d\n", g_failures);
        return 1;
    }
    std::fprintf(stdout, "All SanBot unit tests passed cleanly.\n");
    return 0;
}
