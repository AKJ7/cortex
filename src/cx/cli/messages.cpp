#include "cx/cli/messages.hpp"

#include <cstdio>
#include <print>

namespace cx::messages {
namespace {

Format g_format = Format::Human;

std::string_view kind_name(ResolvedPackage::Kind kind) {
    switch (kind) {
    case ResolvedPackage::Kind::Native: return "cx";
    case ResolvedPackage::Kind::CMake: return "cmake";
    case ResolvedPackage::Kind::System: return "system";
    case ResolvedPackage::Kind::Vcpkg: return "vcpkg";
    case ResolvedPackage::Kind::Configure: return "configure";
    case ResolvedPackage::Kind::SCons: return "scons";
    case ResolvedPackage::Kind::Conan: return "conan";
    case ResolvedPackage::Kind::Xmake: return "xmake";
    }
    return "cx";
}

} // namespace

Result<Format> parse_format(std::string_view text) {
    if (text == "human") {
        return Format::Human;
    }
    if (text == "json") {
        return Format::Json;
    }
    return fail("invalid value `{}` for `--message-format` (expected `human` or `json`)", text);
}

void set_format(Format format) { g_format = format; }

bool json_mode() { return g_format == Format::Json; }

json::Value message(std::string_view reason) {
    json::Value out = json::Object{};
    out.set("reason", reason);
    out.set("format_version", kFormatVersion);
    return out;
}

void emit(const json::Value& message) {
    std::println(stdout, "{}", message.dump());
    std::fflush(stdout);
}

json::Value package(const ResolvedPackage& pkg, const Resolution& resolution) {
    json::Value out = json::Object{};
    out.set("name", pkg.name);
    out.set("version", pkg.version ? json::Value{pkg.version->to_string()} : json::Value{});
    const auto* locked = resolution.lockfile.find(pkg.name);
    out.set("source", locked != nullptr  ? json::Value{locked->source}
                      : pkg.is_external() ? json::Value{external_source_id(pkg.declaration)}
                                          : json::Value{});
    out.set("kind", kind_name(pkg.kind));
    if (!pkg.is_external()) {
        out.set("source_dir", pkg.source_dir.generic_string());
    }
    out.set("features", json::strings(pkg.features));
    out.set("dependencies", json::strings(pkg.dependencies));
    return out;
}

json::Value exited(int code, std::string_view kind) {
    auto out = message("exit");
    out.set("code", code);
    out.set("kind", kind);
    return out;
}

json::Value resolved(const Resolution& resolution) {
    json::Array packages;
    for (const auto& pkg : resolution.packages) {
        packages.push_back(package(pkg, resolution));
    }
    auto out = message("resolved");
    out.set("packages", std::move(packages));
    return out;
}

} // namespace cx::messages
