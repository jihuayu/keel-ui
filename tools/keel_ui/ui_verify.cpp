#include "ui_verify.hpp"

#include "evidence.hpp"
#include "settings_suite.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace keel::ui_tool {
namespace {

namespace fs = std::filesystem;
using conformance::EvidenceRecord;
using conformance::EvidenceValidation;
using conformance::SettingsConformance;

constexpr std::string_view kUsage =
    "usage: keel-ui verify [options]\n"
    "\n"
    "  --fixtures <dir>             Settings fixture directory\n"
    "  --evidence <file>            Evidence JSONL store (default: .keel-cache/ui-evidence.jsonl)\n"
    "  --record-host <host>         Generate/replace current evidence for an executed host\n"
    "  --record-case <case_id>      Limit --record-host to a case (repeatable)\n"
    "  --status <pass|fail>         Recorded case status (default: pass)\n"
    "  --mount-ops <n>              Recorded trace.mount_ops (default: 0)\n"
    "  --relayout-nodes <n>         Recorded trace.relayout_nodes (default: 0)\n"
    "  --host-binary <host=path>    Bind evidence to the exact host executable bytes\n"
    "  --host-build-digest <h=hex>  Supply an externally computed build digest\n"
    "  --require-hosts <list>       Publication gate: comma-separated host coverage\n"
    "  --format <text|json>         Output format (default: text)\n";

std::string json_quote(std::string_view value) {
    constexpr char hex[] = "0123456789abcdef";
    std::string result = "\"";
    for (const unsigned char ch : value) {
        switch (ch) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\b': result += "\\b"; break;
            case '\t': result += "\\t"; break;
            case '\n': result += "\\n"; break;
            case '\f': result += "\\f"; break;
            case '\r': result += "\\r"; break;
            default:
                if (ch < 32) {
                    result += "\\u00";
                    result += hex[ch >> 4];
                    result += hex[ch & 15];
                } else {
                    result += static_cast<char>(ch);
                }
        }
    }
    result += '"';
    return result;
}

std::string json_array(const auto& values, auto encode) {
    std::string result = "[";
    for (const auto& value : values) {
        if (result.size() != 1) result += ',';
        result += encode(value);
    }
    result += ']';
    return result;
}

uint64_t parse_unsigned(std::string_view value, std::string_view option) {
    uint64_t result = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
        throw std::invalid_argument("invalid " + std::string(option));
    return result;
}

std::vector<std::string> split_hosts(std::string_view value) {
    std::vector<std::string> hosts;
    while (!value.empty()) {
        const auto comma = value.find(',');
        auto host = value.substr(0, comma);
        value.remove_prefix(comma == std::string_view::npos ? value.size() : comma + 1);
        const auto first = host.find_first_not_of(" \t");
        const auto last = host.find_last_not_of(" \t");
        if (first == std::string_view::npos) continue;
        host = host.substr(first, last - first + 1);
        if (std::ranges::find(hosts, host) == hosts.end())
            hosts.emplace_back(host);
    }
    return hosts;
}

std::pair<std::string, std::string> parse_assignment(
    std::string_view value, std::string_view option) {
    const auto equals = value.find('=');
    if (equals == std::string_view::npos || equals == 0 || equals + 1 == value.size())
        throw std::invalid_argument("invalid " + std::string(option));
    return {std::string(value.substr(0, equals)),
            std::string(value.substr(equals + 1))};
}

std::string read_binary(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read host binary " + path.string());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::string fixture_root() {
#ifdef KEEL_UI_SOURCE_ROOT
    return std::string(KEEL_UI_SOURCE_ROOT) + "/conformance/fixtures";
#else
    return "conformance/fixtures";
#endif
}

std::string default_evidence_path() {
#ifdef KEEL_UI_SOURCE_ROOT
    return std::string(KEEL_UI_SOURCE_ROOT) + "/.keel-cache/ui-evidence.jsonl";
#else
    return ".keel-cache/ui-evidence.jsonl";
#endif
}

bool valid_status(std::string_view status) {
    return status == "pass" || status == "fail";
}

bool valid_digest(std::string_view digest) {
    return digest.size() == 64 &&
        std::ranges::all_of(digest, [](unsigned char ch) {
            return std::isdigit(ch) || (ch >= 'a' && ch <= 'f');
        });
}

bool valid_host(std::string_view host) {
    static constexpr std::array hosts{
        "sim", "web", "macos", "windows", "linux", "ios", "android",
    };
    return std::ranges::find(hosts, host) != hosts.end();
}

std::string host_digest(const std::string& host,
                        const std::map<std::string, std::string, std::less<>>& binaries,
                        const std::map<std::string, std::string, std::less<>>& digests,
                        const SettingsConformance& suite,
                        const fs::path& executable,
                        bool allow_sim_default) {
    if (const auto digest = digests.find(host); digest != digests.end())
        return digest->second;
    if (const auto binary = binaries.find(host); binary != binaries.end()) {
        const auto bytes = read_binary(binary->second);
        return conformance::compute_evidence_build_digest(
            host, std::span(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()),
            suite);
    }
    if (allow_sim_default && host == "sim") {
        const auto bytes = read_binary(executable);
        return conformance::compute_evidence_build_digest(
            host, std::span(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()),
            suite);
    }
    return {};
}

void write_evidence_store(const fs::path& path,
                          const std::vector<EvidenceRecord>& records) {
    if (path.has_parent_path()) fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << conformance::serialize_evidence_jsonl(records);
    output.close();
    if (!output) throw std::runtime_error("cannot write evidence " + path.string());
}

void print_recorded_success(const SettingsConformance& suite,
                            const std::vector<std::string>& recorded_hosts,
                            const fs::path& evidence) {
    std::cout << "Settings conformance: PASS\n"
              << "view_digest: " << suite.view_digest << '\n'
              << "policy_digest: " << suite.policy_digest << '\n'
              << "cases: " << suite.cases.size() << '\n'
              << "recorded: " << json_array(recorded_hosts, json_quote) << '\n'
              << "evidence: " << evidence.string() << '\n';
}

void print_validation_success(const SettingsConformance& suite,
                              const fs::path& evidence,
                              size_t records,
                              const std::vector<std::string>& required_hosts) {
    std::cout << "Settings conformance: PASS\n"
              << "view_digest: " << suite.view_digest << '\n'
              << "policy_digest: " << suite.policy_digest << '\n'
              << "cases: " << suite.cases.size() << '\n';
    if (fs::exists(evidence))
        std::cout << "evidence: " << records << " record(s) at "
                  << evidence.string() << '\n';
    else
        std::cout << "evidence: not present\n";
    if (!required_hosts.empty())
        std::cout << "required_hosts: " << json_array(required_hosts, json_quote) << '\n';
}

std::string success_json(const SettingsConformance& suite,
                         const fs::path& evidence,
                         size_t records,
                         const std::vector<std::string>& required_hosts,
                         const std::vector<std::string>& recorded_hosts) {
    return "{\"ok\":true,\"suite\":\"settings_page\",\"view_digest\":" +
        json_quote(suite.view_digest) + ",\"policy_digest\":" +
        json_quote(suite.policy_digest) + ",\"input_digest\":" +
        json_quote(suite.input_digest) + ",\"cases\":" +
        json_array(suite.cases, [](const auto& item) {
            return json_quote(item.id);
        }) + ",\"hosts\":" + json_array(required_hosts, json_quote) +
        ",\"evidence\":{\"path\":" + json_quote(evidence.string()) +
        ",\"present\":" + (fs::exists(evidence) ? "true" : "false") +
        ",\"records\":" + std::to_string(records) + ",\"recorded_hosts\":" +
        json_array(recorded_hosts, json_quote) + "}}";
}

std::string failure_json(const SettingsConformance* suite,
                         const fs::path& evidence,
                         const std::vector<std::string>& errors) {
    std::string result = "{\"ok\":false";
    if (suite) {
        result += ",\"suite\":\"settings_page\",\"view_digest\":" +
            json_quote(suite->view_digest) + ",\"policy_digest\":" +
            json_quote(suite->policy_digest) + ",\"cases\":" +
            json_array(suite->cases, [](const auto& item) {
                return json_quote(item.id);
            });
    }
    result += ",\"evidence\":" + json_quote(evidence.string()) +
        ",\"errors\":" + json_array(errors, json_quote) + "}";
    return result;
}

} // namespace

int run_verify(const Arguments& args, const fs::path& executable) {
    if (args.size() == 1 && (args[0] == "--help" || args[0] == "-h")) {
        std::cout << kUsage;
        return 0;
    }
    fs::path fixtures = fixture_root();
    fs::path evidence = default_evidence_path();
    std::vector<std::string> record_hosts;
    std::vector<std::string> record_cases;
    std::vector<std::string> required_hosts;
    std::map<std::string, std::string, std::less<>> binaries;
    std::map<std::string, std::string, std::less<>> build_digests;
    std::string status = "pass";
    uint64_t mount_ops = 0;
    uint64_t relayout_nodes = 0;
    std::string format = "text";

    for (size_t i = 0; i < args.size(); ++i) {
        auto arg = std::string_view(args[i]);
        std::optional<std::string_view> inline_value;
        if (arg.starts_with("--")) {
            const auto equals = arg.find('=');
            if (equals != std::string_view::npos) {
                inline_value = arg.substr(equals + 1);
                arg = arg.substr(0, equals);
            }
        }
        const auto value = [&](std::string_view option) -> std::string {
            if (inline_value) return std::string(*inline_value);
            if (++i == args.size())
                throw std::invalid_argument("missing value for " + std::string(option));
            return args[i];
        };
        if (arg == "--fixtures") {
            fixtures = value(arg);
        } else if (arg == "--evidence") {
            evidence = value(arg);
        } else if (arg == "--record-host") {
            record_hosts.push_back(value(arg));
        } else if (arg == "--record-case") {
            record_cases.push_back(value(arg));
        } else if (arg == "--status") {
            status = value(arg);
        } else if (arg == "--mount-ops") {
            mount_ops = parse_unsigned(value(arg), arg);
        } else if (arg == "--relayout-nodes") {
            relayout_nodes = parse_unsigned(value(arg), arg);
        } else if (arg == "--host-binary") {
            auto [host, path] = parse_assignment(value(arg), arg);
            binaries[std::move(host)] = std::move(path);
        } else if (arg == "--host-build-digest") {
            auto [host, digest] = parse_assignment(value(arg), arg);
            if (!valid_digest(digest))
                throw std::invalid_argument(
                    "--host-build-digest must be lowercase SHA-256");
            build_digests[std::move(host)] = std::move(digest);
        } else if (arg == "--require-hosts") {
            for (auto host : split_hosts(value(arg))) {
                if (std::ranges::find(required_hosts, host) == required_hosts.end())
                    required_hosts.push_back(std::move(host));
            }
        } else if (arg == "--format") {
            format = value(arg);
        } else {
            throw std::invalid_argument("unknown verify option '" + std::string(arg) + "'");
        }
    }
    if (!valid_status(status))
        throw std::invalid_argument("--status must be pass or fail");
    if (format != "text" && format != "json")
        throw std::invalid_argument("--format must be text or json");
    for (const auto& host : record_hosts)
        if (!valid_host(host))
            throw std::invalid_argument("unknown evidence host '" + host + "'");
    for (const auto& host : required_hosts)
        if (!valid_host(host))
            throw std::invalid_argument("unknown evidence host '" + host + "'");
    if (!record_cases.empty() && record_hosts.empty())
        throw std::invalid_argument("--record-case requires --record-host");

    std::optional<SettingsConformance> suite;
    try {
        suite = conformance::verify_settings_suite(fixtures);
        if (!record_cases.empty())
            for (const auto& case_id : record_cases)
                if (std::ranges::find(suite->cases, case_id, &conformance::SettingsCase::id) ==
                    suite->cases.end())
                    throw std::runtime_error("unknown Settings case '" + case_id + "'");

        std::vector<EvidenceRecord> records;
        if (fs::exists(evidence))
            records = conformance::read_evidence_file(evidence);

        std::vector<std::string> recorded_hosts;
        for (const auto& host : record_hosts) {
            auto digest = host_digest(host, binaries, build_digests, *suite, executable,
                                      host == "sim");
            if (digest.empty())
                throw std::runtime_error(
                    "missing host build credentials for --record-host " + host);
            std::erase_if(records, [&](const auto& record) {
                return record.host == host;
            });
            for (const auto& item : suite->cases) {
                if (!record_cases.empty() &&
                    std::ranges::find(record_cases, item.id) == record_cases.end())
                    continue;
                records.push_back(conformance::make_evidence_record(
                    host, item.id, status,
                    status == "pass" ? item.expected_approval : "not_observed",
                    digest, *suite,
                    mount_ops, relayout_nodes));
            }
            recorded_hosts.push_back(host);
        }
        std::ranges::sort(records, [](const auto& left, const auto& right) {
            if (left.host != right.host) return left.host < right.host;
            return left.case_id < right.case_id;
        });
        if (!record_hosts.empty())
            write_evidence_store(evidence, records);

        auto coverage = required_hosts;
        if (coverage.empty()) coverage = recorded_hosts;
        std::set<std::string> contextual_hosts(coverage.begin(), coverage.end());
        for (const auto& record : records) contextual_hosts.insert(record.host);

        std::map<std::string, std::string, std::less<>> expected_builds;
        std::vector<std::string> errors;
        for (const auto& host : contextual_hosts) {
            const auto digest = host_digest(host, binaries, build_digests, *suite,
                                            executable, host == "sim");
            if (digest.empty()) {
                if (std::ranges::find(coverage, host) == coverage.end())
                    errors.push_back(
                        "missing host build credentials for publication: " + host);
                continue;
            }
            expected_builds.emplace(host, digest);
        }
        if (!coverage.empty() || !records.empty()) {
            auto validation = conformance::validate_evidence(
                records, *suite, expected_builds, coverage);
            errors.insert(errors.end(), validation.errors.begin(),
                          validation.errors.end());
        }
        if (!errors.empty()) {
            if (format == "json") {
                std::cout << failure_json(&*suite, evidence, errors) << '\n';
            } else {
                std::cerr << "Settings conformance: FAIL\n";
                for (const auto& error : errors)
                    std::cerr << "  " << error << '\n';
            }
            return 1;
        }
        if (format == "json") {
            std::cout << success_json(*suite, evidence, records.size(), coverage,
                                      recorded_hosts) << '\n';
        } else if (!recorded_hosts.empty()) {
            print_recorded_success(*suite, recorded_hosts, evidence);
        } else {
            print_validation_success(*suite, evidence, records.size(), coverage);
        }
        return 0;
    } catch (const std::runtime_error& error) {
        if (format == "json") {
            std::cout << failure_json(suite ? &*suite : nullptr, evidence,
                                      {error.what()}) << '\n';
            return 1;
        }
        throw;
    }
}

} // namespace keel::ui_tool
