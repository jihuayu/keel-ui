#include "settings_suite.hpp"

#include "keel/common/sha256.hpp"

#include <algorithm>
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

void check(bool condition, std::string_view message = {},
           const std::source_location at = std::source_location::current()) {
    if (condition) return;
    std::cerr << at.file_name() << ':' << at.line() << ": "
              << (message.empty() ? "check failed" : message) << '\n';
    std::exit(EXIT_FAILURE);
}

std::string read_text(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    check(input.is_open(), "open fixture");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void write_text(const fs::path& path, std::string_view contents) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    output.close();
    check(output.good(), "write fixture");
}

std::string replace_once(std::string text, std::string_view from, std::string_view to) {
    const auto position = text.find(from);
    check(position != std::string::npos, "fixture mutation target is absent");
    text.replace(position, from.size(), to);
    return text;
}

class FixtureCopy {
public:
    FixtureCopy() {
        std::random_device random;
        for (int attempt = 0; attempt < 32; ++attempt) {
            path = fs::temp_directory_path() /
                ("keel-ui-conformance-" + std::to_string(random()) + "-" +
                 std::to_string(random()));
            if (fs::create_directory(path)) break;
        }
        check(!path.empty() && fs::is_directory(path), "create fixture copy");
        fs::copy(fs::path(KEEL_UI_SOURCE_DIR) / "conformance/fixtures", path,
                 fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    }
    ~FixtureCopy() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }

    FixtureCopy(const FixtureCopy&) = delete;
    FixtureCopy& operator=(const FixtureCopy&) = delete;

    fs::path fixture(std::string_view name) const { return path / name; }
    fs::path path;
};

void expect_failure(const fs::path& path, std::string_view diagnostic) {
    try {
        (void)keel::conformance::verify_settings_suite(path);
    } catch (const std::runtime_error& error) {
        check(std::string_view(error.what()).find(diagnostic) != std::string_view::npos,
              error.what());
        return;
    }
    check(false, "mutated suite unexpectedly verified");
}

void test_policy_change_invalidates_sidecar() {
    {
        FixtureCopy copy;
        const auto view_path = copy.fixture("settings_page.view.json");
        auto view = read_text(view_path);
        view = replace_once(std::move(view),
            R"("kind": "input", "label": "Project name", "value": "Keel UI")",
            R"("kind": "input", "label": "Project name", "policy": "Confirm", "confirmation_prompt": "Change project name?", "value": "Keel UI")");
        write_text(view_path, view);
        const auto manifest_path = copy.fixture("settings_page.agent.v1.json");
        auto manifest = read_text(manifest_path);
        manifest = replace_once(std::move(manifest),
            "54f05a663e2b70fa9242235aecf2a9d877d0ef825cbd47b355ce734b16870208",
            keel::common::sha256_hex(view));
        write_text(manifest_path, manifest);
        expect_failure(copy.path, "policy differs for d:2:1");
    }
    {
        FixtureCopy copy;
        const auto view_path = copy.fixture("settings_page.view.json");
        auto view = read_text(view_path);
        view = replace_once(std::move(view),
            R"("kind": "input", "label": "Billing email", "policy": "Redact")",
            R"("kind": "input", "label": "Billing email", "policy": "Secret")");
        write_text(view_path, view);
        const auto manifest_path = copy.fixture("settings_page.agent.v1.json");
        auto manifest = read_text(manifest_path);
        manifest = replace_once(std::move(manifest),
            "54f05a663e2b70fa9242235aecf2a9d877d0ef825cbd47b355ce734b16870208",
            keel::common::sha256_hex(view));
        write_text(manifest_path, manifest);
        expect_failure(copy.path, "policy differs for d:2:3");
    }
    {
        FixtureCopy copy;
        const auto manifest_path = copy.fixture("settings_page.agent.v1.json");
        auto manifest = read_text(manifest_path);
        manifest = replace_once(std::move(manifest),
            R"("policy_kind": "Allow")", R"("policy_kind": "Secret")");
        write_text(manifest_path, manifest);
        expect_failure(copy.path, "schema_digest mismatch");
    }
}

} // namespace

int main() {
    using namespace keel::conformance;
    const auto suite = verify_settings_suite(
        std::filesystem::path(KEEL_UI_SOURCE_DIR) / "conformance/fixtures");
    check(suite.view_digest ==
          "54f05a663e2b70fa9242235aecf2a9d877d0ef825cbd47b355ce734b16870208");
    check(suite.policy_digest ==
          "2f579a47b814b23c0ad0ff71015ce0215fab8bcdcceb25629e14b5ebe299ede5");
    check(suite.cases.size() == 7);
    check(suite.cases.front().id == "settings_page.snapshot");
    check(suite.cases.back().id == "settings_page.switch_trace");
    check(std::ranges::any_of(suite.cases, [](const auto& item) {
        return item.id == "settings_page.approve_and_undo" && item.requires_human_approval;
    }));
    check(suite.required_hosts ==
          std::vector<std::string>{"sim", "web", "macos", "windows"});
    test_policy_change_invalidates_sidecar();
    std::cout << "Settings conformance suite verified: "
              << suite.policy_digest << '\n';
}
