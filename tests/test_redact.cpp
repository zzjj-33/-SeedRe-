#include "tiny_test.h"
#include "../src/common/redact.h"

TEST(redact_argv_does_not_leak_spaced_or_option_like_passwords) {
    const std::vector<std::string> args = {
        "backup", "--dest", "D:\\backup.zje", "--password", "two words secret",
        "--name", "a backup", "-password", "-leading-secret", "--verify"};
    const auto safe = seedrecover::RedactSensitiveArguments(args);
    CHECK_EQ(safe[4], "<redacted>");
    CHECK_EQ(safe[8], "<redacted>");
    CHECK_EQ(safe[2], args[2]);
    CHECK_EQ(safe[6], args[6]);
    CHECK_EQ(args[4], "two words secret");
}

TEST(redact_commandline_handles_quotes_equals_case_and_repeated_passwords) {
    const std::wstring input =
        L"\"C:\\Program Files\\SeedRecover.exe\" backup --password "
        L"\"private with spaces\" --dest \"D:\\my backup.zje\" "
        L"\"--PASSWORD=another secret\" -password \"a\\\"b\\\\c\"";
    const auto safe = seedrecover::RedactSensitiveCommandLine(input);
    CHECK(safe.find(L"private") == std::wstring::npos);
    CHECK(safe.find(L"another secret") == std::wstring::npos);
    CHECK(safe.find(L"a\\\"b") == std::wstring::npos);
    CHECK(safe.find(L"\"D:\\my backup.zje\"") != std::wstring::npos);
    CHECK(safe.find(L"--PASSWORD=<redacted>") != std::wstring::npos);
    CHECK(safe.find(L"-password <redacted>") != std::wstring::npos);
}

TEST(redact_missing_or_unclosed_password_is_safe) {
    CHECK_EQ(seedrecover::RedactSensitiveCommandLine(
                 std::string("backup --password")), "backup --password");
    CHECK_EQ(seedrecover::RedactSensitiveCommandLine(
                 std::string("backup --password \"secret never closed")),
             "backup --password <redacted>");
    CHECK_EQ(seedrecover::RedactSensitiveCommandLine(
                 std::string("backup --password= --verify")),
             "backup --password=<redacted> --verify");
    CHECK_EQ(seedrecover::RedactSensitiveCommandLine(std::string()),
             std::string());
}

TEST(redact_retains_nonsecret_commandline_and_nonascii_values) {
    const std::string line = "restore --image \"D:\\my system.wim\" --index 2";
    CHECK_EQ(seedrecover::RedactSensitiveCommandLine(line), line);
    const auto safe = seedrecover::RedactSensitiveArguments(
        std::vector<std::wstring>{L"verify", L"--password", L"\u5bc6\u7801 test"});
    CHECK_EQ(safe[2], std::wstring(L"<redacted>"));
}

TEST(redact_overlapping_option_like_values_cannot_hide_real_password) {
    const std::vector<std::string> args = {
        "backup", "--name", "--password", "--password", "real secret",
        "--dest", "out.zje"};
    const auto safe = seedrecover::RedactSensitiveArguments(args);
    CHECK_EQ(safe[4], "<redacted>");
    CHECK_EQ(safe[6], "out.zje");
    const auto line = seedrecover::RedactSensitiveCommandLine(
        std::string("backup --name --password --password \"real secret\" "
                    "--dest out.zje"));
    CHECK(line.find("real secret") == std::string::npos);
    CHECK(line.find("--dest out.zje") != std::string::npos);
    const auto repeated = seedrecover::RedactSensitiveArguments(
        std::vector<std::wstring>{L"--password", L"--password", L"--password",
                                  L"final-secret"});
    CHECK_EQ(repeated.back(), std::wstring(L"<redacted>"));
}
