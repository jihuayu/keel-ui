#include "keelc_client.hpp"

#include "keel/common/json.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <source_location>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

namespace fs = std::filesystem;
using keel::ui_tool::Arguments;
using keel::ui_tool::ProcessOutput;
using keel::ui_tool::run_process;

void check(bool condition, std::string_view message = {},
           const std::source_location at = std::source_location::current()) {
    if (condition) return;
    std::cerr << at.file_name() << ':' << at.line() << ": "
              << (message.empty() ? "check failed" : message) << '\n';
    std::exit(EXIT_FAILURE);
}

std::string read_text(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    check(input.is_open(), "open verification artifact");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void write_text(const fs::path& path, std::string_view contents) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    output.close();
    check(output.good(), "write verification artifact");
}

class Scratch {
public:
    Scratch() {
        std::random_device random;
        for (int attempt = 0; attempt < 32; ++attempt) {
            path = fs::temp_directory_path() /
                ("keel-ui-verify-cli-" + std::to_string(random()) + "-" +
                 std::to_string(random()));
            if (fs::create_directory(path)) break;
        }
        check(!path.empty() && fs::is_directory(path), "create verify scratch");
    }
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }

    fs::path path;
};

void expect_success(const ProcessOutput& output) {
    check(output.status == 0, output.err + output.out);
    const auto reply = keel::common::JsonReader(output.out).read();
    check(reply.at("ok").flag(), output.out);
}

void expect_failure(const ProcessOutput& output, std::string_view diagnostic) {
    check(output.status != 0, "verification unexpectedly succeeded");
    check(output.out.find(diagnostic) != std::string::npos ||
          output.err.find(diagnostic) != std::string::npos,
          output.out + output.err);
}

} // namespace

int main(int argc, char** argv) {
    check(argc == 2, "usage: test_ui_verify_cli <keel-ui>");
    const fs::path cli = argv[1];
    const fs::path fixtures = fs::path(KEEL_UI_SOURCE_DIR) / "conformance/fixtures";
    Scratch scratch;
    const auto evidence = scratch.path / "ui-evidence.jsonl";
    const Arguments base{"verify", "--fixtures", fixtures.string(),
                         "--evidence", evidence.string(), "--format=json"};

    auto record = base;
    record.insert(record.end(), {"--record-host", "sim", "--require-hosts", "sim"});
    expect_success(run_process(cli, record));
    check(fs::exists(evidence), "verify did not write evidence");

    expect_success(run_process(cli, base));

    auto missing_credentials = base;
    missing_credentials.insert(missing_credentials.end(),
        {"--require-hosts", "sim,web"});
    expect_failure(run_process(cli, missing_credentials),
                   "missing host build credentials for publication: web");

    auto stale = read_text(evidence);
    const auto digest = stale.find("\"policy_digest\":\"");
    check(digest != std::string::npos, "evidence policy digest is missing");
    stale.replace(digest + std::string("\"policy_digest\":\"").size(), 64,
                  std::string(64, 'a'));
    write_text(evidence, stale);
    expect_failure(run_process(cli, base),
                   "stale approval evidence for policy change");

    auto malformed = base;
    malformed.insert(malformed.end(), {"--record-host", "web"});
    expect_failure(run_process(cli, malformed),
                   "missing host build credentials for --record-host web");
    return 0;
}
