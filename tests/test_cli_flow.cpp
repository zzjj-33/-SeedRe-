// 覆盖 main.cpp 真正使用的参数/分发策略，不运行 CLI、UAC、BCD 或磁盘操作。
#include <string>
#include <vector>

#include "tiny_test.h"
#include "app/restore_plan.h"
#include "cli/options.h"

TEST(restore_applied_failure_is_not_a_clean_cancel_or_plain_failed_history) {
    using namespace seedrecover;
    CHECK(RestoreFilesApplied(RESTORE_BOOT_UNFIXED));
    CHECK(RestoreFilesApplied(RESTORE_PREPARATION_UNFINISHED));
    CHECK(!RestoreFilesApplied(1));
    CHECK(!RestoreFilesApplied(4));
    CHECK_EQ(std::string(RestoreFailureStatus(RESTORE_BOOT_UNFIXED)), "boot-unfixed");
    CHECK_EQ(std::string(RestoreFailureStatus(RESTORE_PREPARATION_UNFINISHED)), "preparation-unfinished");
    CHECK_EQ(seedrecover::cli::RestoreExitCode(RESTORE_BOOT_UNFIXED, true), 1);
    CHECK_EQ(seedrecover::cli::RestoreExitCode(RESTORE_PREPARATION_UNFINISHED, false), 1);
}

using namespace seedrecover::cli;

TEST(cli_backup_production_spec_accepts_allow_skipped) {
    const auto n = NormalizeArguments(
        {"backup", "-dest", "out.wim", "-allow-skipped", "-y"});
    CHECK(CheckArguments(n.args).issue == ArgumentIssue::None);
    CHECK(HasFlag(n.args, "--allow-skipped"));
    CHECK(HasFlag(n.args, "-y"));
    CHECK_EQ(OptionValue(n.args, "--dest"), std::string("out.wim"));
    CHECK(CheckArguments({"backup", "--allow-skiped"}).issue ==
          ArgumentIssue::UnknownOption);
}

TEST(cli_normalization_preserves_password_and_name_values) {
    const auto n = NormalizeArguments(
        {"backup", "-dest", "out.zje", "-password", "-secret",
         "-name", "-allow-skipped", "-y"});
    CHECK(CheckArguments(n.args).issue == ArgumentIssue::None);
    CHECK_EQ(OptionValue(n.args, "--password"), std::string("-secret"));
    CHECK_EQ(OptionValue(n.args, "--name"), std::string("-allow-skipped"));
    CHECK(!HasFlag(n.args, "--allow-skipped"));
    CHECK(HasFlag(n.args, "-y"));
    CHECK_EQ(n.args[3], std::string("--password"));
    CHECK_EQ(n.args[4], std::string("-secret"));
}

TEST(cli_language_switches_do_not_consume_option_values) {
    const auto n = NormalizeArguments(
        {"--lang", "en", "backup", "--password", "--lang=secret",
         "--name", "--lang", "--dest", "-daily.zje", "--lang=zh"});
    CHECK(CheckArguments(n.args).issue == ArgumentIssue::None);
    CHECK_EQ(n.language, std::string("zh"));
    CHECK_EQ(OptionValue(n.args, "--password"), std::string("--lang=secret"));
    CHECK_EQ(OptionValue(n.args, "--name"), std::string("--lang"));
    CHECK_EQ(OptionValue(n.args, "--dest"), std::string("-daily.zje"));
    const auto prefix = NormalizeArguments({"-lang", "en", "version"});
    CHECK_EQ(prefix.language, std::string("en"));
    CHECK(prefix.args == std::vector<std::string>{"version"});
}

TEST(cli_option_extractors_skip_values_that_look_like_flags) {
    const auto n = NormalizeArguments(
        {"shortcut", "--target", "app.exe", "--args", "--startmenu",
         "--name", "-label"});
    CHECK(CheckArguments(n.args).issue == ArgumentIssue::None);
    CHECK_EQ(OptionValue(n.args, "--args"), std::string("--startmenu"));
    CHECK_EQ(OptionValue(n.args, "--name"), std::string("-label"));
    CHECK(!HasFlag(n.args, "--startmenu"));
    CHECK(!HasFlag({"backup", "--password", "--yes"}, "--yes"));
}

TEST(cli_literal_option_names_in_passwords_do_not_become_flags) {
    const auto n = NormalizeArguments(
        {"backup", "--name", "--password", "--password", "--yes",
         "--dest", "out.zje"});
    CHECK(CheckArguments(n.args).issue == ArgumentIssue::None);
    CHECK_EQ(OptionValue(n.args, "--name"), std::string("--password"));
    CHECK_EQ(OptionValue(n.args, "--password"), std::string("--yes"));
    CHECK(!HasFlag(n.args, "--yes"));
    const auto repeated = NormalizeArguments(
        {"backup", "-password", "--password", "-name", "--lang", "-y"});
    CHECK(CheckArguments(repeated.args).issue == ArgumentIssue::None);
    CHECK_EQ(OptionValue(repeated.args, "--password"), std::string("--password"));
    CHECK_EQ(OptionValue(repeated.args, "--name"), std::string("--lang"));
    CHECK(repeated.language.empty());
    CHECK(HasFlag(repeated.args, "-y"));
}

TEST(cli_argument_validation_keeps_unknown_and_missing_fail_closed) {
    CHECK(CheckArguments({"restore", "--image"}).issue == ArgumentIssue::MissingValue);
    const auto missing = CheckArguments({"restore", "--image", "--disk", "0"});
    CHECK(missing.issue == ArgumentIssue::MissingValue);
    CHECK_EQ(missing.index, std::size_t(1));
    CHECK(CheckArguments({"backup", "--dest", "--yes"}).issue == ArgumentIssue::MissingValue);
    CHECK(CheckArguments({"backup", "--password"}).issue == ArgumentIssue::MissingValue);
    CHECK(CheckArguments({"backup", "--name"}).issue == ArgumentIssue::MissingValue);
    CHECK(CheckArguments({"restore", "--typo"}).issue == ArgumentIssue::UnknownOption);
    CHECK(CheckArguments({"version", "extra"}).issue == ArgumentIssue::UnknownOption);
    CHECK(CheckArguments({"version"}).issue == ArgumentIssue::None);
    CHECK(CheckArguments({"images", "--file", "image.wim"}).issue == ArgumentIssue::None);
    CHECK(CheckArguments({"extract", "--file", "image.wim", "--path", "a",
                          "--path", "b", "--dest", "out"}).issue == ArgumentIssue::None);
}

TEST(cli_readonly_and_diagnostic_commands_skip_startup_maintenance) {
    for (const char* cmd : {"version", "help", "images", "verify", "extract",
                            "history", "list", "diag", "support", "scan-ea",
                            "check-staged", "export-drivers", "shortcut",
                            "pack-self", "unpack-self", "misspelled-command"})
        CHECK(!AllowsStartupMaintenance(cmd));
    for (const char* cmd : {"backup", "restore", "repair-boot", "returnold"})
        CHECK(AllowsStartupMaintenance(cmd));
}

TEST(cli_restore_cancel_exit_code_is_six) {
    CHECK_EQ(RestoreExitCode(1, true), 6);
    CHECK_EQ(RestoreExitCode(76, true), 6);
    CHECK_EQ(RestoreExitCode(6, false), 6);
    CHECK_EQ(RestoreExitCode(1, false), 1);
    CHECK_EQ(RestoreExitCode(2, false), 2);
    CHECK_EQ(RestoreExitCode(4, false), 4);
    CHECK_EQ(RestoreExitCode(5, false), 5);
    // 已完成后才到达的 Ctrl+C 不把成功误报为取消。
    CHECK_EQ(RestoreExitCode(0, true), 0);
}

TEST(cli_restore_keep_old_does_not_claim_inplace_completion) {
    CHECK(RestoreSuccessFor(true, true) == RestoreSuccess::StagedKeepOld);
    CHECK(RestoreSuccessFor(true, false) == RestoreSuccess::StagedAutoCleanup);
    CHECK(RestoreSuccessFor(false, true) == RestoreSuccess::InPlaceComplete);
    CHECK(RestoreSuccessFor(false, false) == RestoreSuccess::InPlaceComplete);
}
