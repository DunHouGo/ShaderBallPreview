// SPDX-License-Identifier: MIT
//
// sbp-cli: command-line front end.
//
// M0 scaffold: argument surface and error contract are fixed now so that the
// integration tests and the MCP server can be written against a stable shape.
// Command bodies land in M1 (detect) and M2 (render).

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "sbp/api.hpp"

namespace {

constexpr int kExitOk = 0;
constexpr int kExitUsage = 1;
constexpr int kExitNotImplemented = 3;

void print_usage() {
    std::printf(
        "%s %s - lightweight GPU shader-ball preview generator\n"
        "\n"
        "USAGE\n"
        "  sbp <command> [options]\n"
        "\n"
        "COMMANDS\n"
        "  detect <dir>        Scan a texture library and print/emit .pbr.json sidecars\n"
        "  render <dir|json>   Render one shader-ball preview\n"
        "  batch <dir>         Batch render every detected material set\n"
        "  backends            List usable render backends on this machine\n"
        "  version             Print version and build info\n"
        "\n"
        "COMMON OPTIONS\n"
        "  --profile <id>      Restrict detection to a profile (gsg|polygon|polyhaven|fab)\n"
        "  --refresh           Ignore cached .pbr.json and re-detect\n"
        "  --out <path>        Output file or directory\n"
        "  --width  <px>       Preview width  (default 512)\n"
        "  --height <px>       Preview height (default 512)\n"
        "  --spp    <n>        Accumulated samples (default 64)\n"
        "  --workers <n>       Batch worker threads (default: min(hw, 4))\n"
        "  --backend <name>    vulkan|metal|cpu (default: auto, GPU first)\n"
        "  --json              Print machine-readable JSON on stdout\n"
        "  --quiet             Suppress progress output\n"
        "  -h, --help          Show this help\n",
        sbp::kProjectName, sbp::kVersion);
}

struct Args {
    std::string command;
    std::vector<std::string> positional;
    std::string profile;
    std::string out;
    std::string backend;
    int width = 512;
    int height = 512;
    int spp = 64;
    int workers = 0;
    bool refresh = false;
    bool json = false;
    bool quiet = false;
};

bool parse_args(int argc, char** argv, Args& args) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: %s requires a value\n", name);
                std::exit(kExitUsage);
            }
            return argv[++i];
        };
        if (a == "-h" || a == "--help") {
            print_usage();
            std::exit(kExitOk);
        } else if (a == "--profile") {
            args.profile = next("--profile");
        } else if (a == "--out") {
            args.out = next("--out");
        } else if (a == "--backend") {
            args.backend = next("--backend");
        } else if (a == "--width") {
            args.width = std::stoi(next("--width"));
        } else if (a == "--height") {
            args.height = std::stoi(next("--height"));
        } else if (a == "--spp") {
            args.spp = std::stoi(next("--spp"));
        } else if (a == "--workers") {
            args.workers = std::stoi(next("--workers"));
        } else if (a == "--refresh") {
            args.refresh = true;
        } else if (a == "--json") {
            args.json = true;
        } else if (a == "--quiet") {
            args.quiet = true;
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "error: unknown option '%s'\n", a.c_str());
            return false;
        } else {
            if (args.command.empty()) {
                args.command = a;
            } else {
                args.positional.push_back(a);
            }
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    Args args;
    if (!parse_args(argc, argv, args)) {
        print_usage();
        return kExitUsage;
    }
    if (args.command.empty()) {
        print_usage();
        return kExitUsage;
    }

    if (args.command == "version" || args.command == "--version") {
        const auto info = sbp::version_info();
        if (args.json) {
            std::printf("{\"name\":\"%s\",\"version\":\"%s\",\"git_sha\":\"%s\",\"build_type\":\"%s\"}\n",
                        sbp::kProjectName, info.version.c_str(), info.git_sha.c_str(),
                        info.build_type.c_str());
        } else {
            std::printf("%s %s (%s, %s)\n", sbp::kProjectName, info.version.c_str(),
                        info.git_sha.c_str(), info.build_type.c_str());
        }
        return kExitOk;
    }

    if (args.command == "backends") {
        const auto names = sbp::available_backends();
        for (const auto& n : names) std::printf("%s\n", n.c_str());
        if (names.empty()) std::printf("cpu\n");
        return kExitOk;
    }

    if (args.command == "detect" || args.command == "render" || args.command == "batch") {
        if (args.positional.empty()) {
            std::fprintf(stderr, "error: '%s' requires a path argument\n", args.command.c_str());
            return kExitUsage;
        }
        std::fprintf(stderr,
                     "note: '%s' is scheduled for milestone %s and is not wired yet.\n"
                     "      Run 'sbp --help' for the accepted option surface.\n",
                     args.command.c_str(),
                     args.command == "detect" ? "M1" : "M2/M3");
        return kExitNotImplemented;
    }

    std::fprintf(stderr, "error: unknown command '%s'\n", args.command.c_str());
    print_usage();
    return kExitUsage;
}
