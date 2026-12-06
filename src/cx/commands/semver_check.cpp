/**
 * @file semver_check.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading the API from Clang's JSON AST, comparing two versions and judging the bump.
 *
 * Clang's JSON writes a location's `file` only when it differs from the previous
 * location it wrote, so the reader follows every location in output order (but not
 * `includedFrom`, which doesn't count as one).
 */
#include "cx/commands/semver_check.hpp"

#include "cx/buildsys/cmake_gen.hpp"
#include "cx/formats/json.hpp"
#include "cx/project/layout.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <memory>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace cx::semver_check {
namespace {

using std::filesystem::path;

constexpr std::string_view kFileKey = "\"file\": \"";

/// Reads the JSON string whose opening quote is at `quote`; returns it and the position after it.
std::pair<std::string, std::size_t> read_string(std::string_view text, std::size_t quote) {
    std::string out;
    std::size_t i = quote + 1;
    for (; i < text.size() && text[i] != '"'; ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            ++i;
            switch (text[i]) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            default: out += text[i]; // \" \\ \/ (paths have no other escapes in practice)
            }
            continue;
        }
        out += text[i];
    }
    return {out, i + 1};
}

/// Whether the `"file"` key at `pos` belongs to an `includedFrom` object.
bool in_included_from(std::string_view text, std::size_t pos) {
    auto i = pos;
    const auto skip_space = [&] {
        while (i > 0 && (text[i - 1] == ' ' || text[i - 1] == '\n' || text[i - 1] == '\r' || text[i - 1] == '\t')) {
            --i;
        }
    };
    skip_space();
    if (i == 0 || text[i - 1] != '{') {
        return false;
    }
    --i;
    skip_space();
    constexpr std::string_view kKey = "\"includedFrom\":";
    return i >= kKey.size() && text.substr(i - kKey.size(), kKey.size()) == kKey;
}

/// The last location file written in `text`, if any.
std::optional<std::string> last_file(std::string_view text) {
    std::optional<std::string> out;
    for (auto pos = text.find(kFileKey); pos != std::string_view::npos; pos = text.find(kFileKey, pos + 1)) {
        if (!in_included_from(text, pos)) {
            out = read_string(text, pos + kFileKey.size() - 1).first;
        }
    }
    return out;
}

/// The end (one past the closing brace) of the object that starts at `open`.
std::size_t object_end(std::string_view text, std::size_t open) {
    int depth = 0;
    bool in_string = false;
    bool escape = false;
    for (auto i = open; i < text.size(); ++i) {
        const char c = text[i];
        if (in_string) {
            if (escape) {
                escape = false;
            } else if (c == '\\') {
                escape = true;
            } else if (c == '"') {
                in_string = false;
            }
        } else if (c == '"') {
            in_string = true;
        } else if (c == '{') {
            ++depth;
        } else if (c == '}' && --depth == 0) {
            return i + 1;
        }
    }
    return text.size();
}

/// The file of a top-level declaration's own `loc`, if it names one.
std::optional<std::string> own_file(std::string_view element) {
    const auto loc = element.find("\"loc\": {");
    if (loc == std::string_view::npos) {
        return std::nullopt;
    }
    const auto open = element.find('{', loc);
    return last_file(element.substr(open, object_end(element, open) - open));
}

const std::string* text_of(const json::Value& v, std::string_view key) {
    const auto* found = v.find(key);
    return found != nullptr ? found->as_string() : nullptr;
}

bool flag_of(const json::Value& v, std::string_view key) {
    const auto* found = v.find(key);
    return found != nullptr && found->as_bool().value_or(false);
}

/// A type as written, and with its typedefs resolved (what keys and comparisons use).
std::pair<std::string, std::string> type_of(const json::Value& node) {
    const auto* type = node.find("type");
    if (type == nullptr) {
        return {};
    }
    const auto* written = text_of(*type, "qualType");
    const auto* desugared = text_of(*type, "desugaredQualType");
    const std::string shown = written != nullptr ? *written : "";
    return {shown, desugared != nullptr ? *desugared : shown};
}

std::string qualify(const std::string& scope, std::string_view name) {
    return scope.empty() ? std::string{name} : scope + "::" + std::string{name};
}

std::string join(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& item : items) {
        out += (out.empty() ? "" : ", ") + item;
    }
    return out;
}

/// The qualifiers after a function type's parameters that change the signature: `const`,
/// `volatile`, `&` and `&&` (not `noexcept`).
std::string method_suffix(std::string_view function_type) {
    const auto close = function_type.rfind(')');
    if (close == std::string_view::npos) {
        return "";
    }
    std::string out;
    auto rest = function_type.substr(close + 1);
    while (!rest.empty()) {
        const auto start = rest.find_first_not_of(' ');
        if (start == std::string_view::npos) {
            break;
        }
        rest.remove_prefix(start);
        const auto end = rest.find(' ');
        const auto token = rest.substr(0, end);
        if (token == "const" || token == "volatile" || token == "&" || token == "&&") {
            out += " " + std::string{token};
        }
        rest.remove_prefix(end == std::string_view::npos ? rest.size() : end);
    }
    return out;
}

enum class Access { Public, Protected, Private };

Access access_of(std::string_view text) {
    return text == "private" ? Access::Private : text == "protected" ? Access::Protected : Access::Public;
}

/// Builds the API from parsed declarations, following the location files in order.
class Walker {
public:
    Walker(Api& api, std::string include_prefix, path root, std::string current)
        : api_(api), include_(std::move(include_prefix)), root_(std::move(root)), current_(std::move(current)) {}

    void declaration(const json::Value& node, const std::string& scope) {
        handle(node, scope, nullptr, Access::Public);
    }

private:
    Api& api_;
    std::string include_;
    path root_;
    std::string current_;

    /// Follows every location in `v`, in order.
    void scan(const json::Value& v, bool included_from = false) {
        if (const auto* object = v.as_object()) {
            for (const auto& [key, value] : *object) {
                if (key == "file" && !included_from) {
                    if (const auto* s = value.as_string()) {
                        current_ = *s;
                    }
                } else {
                    scan(value, key == "includedFrom");
                }
            }
        } else if (const auto* array = v.as_array()) {
            for (const auto& item : *array) {
                scan(item);
            }
        }
    }

    void scan_key(const json::Value& node, std::string_view key) {
        if (const auto* v = node.find(key)) {
            scan(*v);
        }
    }

    [[nodiscard]] bool ours() const { return current_.starts_with(include_); }

    [[nodiscard]] std::string relative_file() const {
        return path{current_}.lexically_relative(root_).generic_string();
    }

    /// Parameters of a function: (keys, shown types, default arguments).
    static std::tuple<std::vector<std::string>, std::vector<std::string>, std::size_t> params(const json::Value& fn) {
        std::vector<std::string> keys;
        std::vector<std::string> shown;
        std::size_t defaults = 0;
        if (const auto* inner = fn.find("inner"); inner != nullptr && inner->as_array()) {
            for (const auto& child : *inner->as_array()) {
                if (const auto* kind = text_of(child, "kind"); kind == nullptr || *kind != "ParmVarDecl") {
                    continue;
                }
                auto [written, canonical] = type_of(child);
                keys.push_back(std::move(canonical));
                shown.push_back(std::move(written));
                defaults += child.find("init") != nullptr ? 1 : 0;
            }
        }
        return {keys, shown, defaults};
    }

    struct Class {
        Record record;
        std::string name;
    };

    void function(const json::Value& node, const std::string& scope, Class* cls, Access access, bool templated) {
        const auto* name = text_of(node, "name");
        const auto fn_type = type_of(node);
        if (name == nullptr || flag_of(node, "isImplicit")) {
            scan_key(node, "inner");
            return;
        }
        auto [keys, shown, defaults] = params(node);
        const auto suffix = method_suffix(fn_type.first);
        const auto signature = std::format("{}({}){}", *name, join(shown), suffix);
        if (cls != nullptr && flag_of(node, "virtual")) {
            cls->record.virtuals.push_back(signature); // private ones have vtable slots too
        }
        if (access != Access::Private && ours()) {
            const auto prefix = templated ? std::string{"template "} : std::string{};
            const auto key = prefix + std::format("{}({}){}", qualify(scope, *name), join(keys), suffix);
            api_.functions.try_emplace(key, Function{.display = prefix + qualify(scope, signature),
                                                     .type = templated ? "" : fn_type.second,
                                                     .defaults = defaults,
                                                     .file = relative_file()});
        }
        scan_key(node, "inner");
    }

    void enumeration(const json::Value& node, const std::string& scope, Access access) {
        const auto* name = text_of(node, "name");
        const bool named = name != nullptr && !name->empty();
        const auto key = named ? qualify(scope, *name) : scope;
        const bool visible = access != Access::Private && ours();
        if (named && visible) {
            std::string underlying;
            if (const auto* fixed = node.find("fixedUnderlyingType")) {
                if (const auto* t = text_of(*fixed, "qualType")) {
                    underlying = *t;
                }
            }
            api_.types.try_emplace(key, Entity{.kind = "enum", .detail = underlying, .file = relative_file()});
        }
        std::optional<std::int64_t> next = 0;
        const auto* inner = node.find("inner");
        if (inner == nullptr || inner->as_array() == nullptr) {
            return;
        }
        for (const auto& child : *inner->as_array()) {
            scan_key(child, "loc");
            scan_key(child, "range");
            const auto* kind = text_of(child, "kind");
            const auto* constant = text_of(child, "name");
            if (kind == nullptr || *kind != "EnumConstantDecl" || constant == nullptr) {
                scan_key(child, "inner");
                continue;
            }
            std::optional<std::string> explicit_value;
            if (const auto* values = child.find("inner"); values != nullptr && values->as_array()) {
                for (const auto& v : *values->as_array()) {
                    if (const auto* value = text_of(v, "value")) {
                        explicit_value = *value;
                        break;
                    }
                }
            }
            std::string value;
            if (explicit_value) {
                value = *explicit_value;
                std::int64_t parsed = 0;
                const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), parsed);
                next =
                    ec == std::errc{} && ptr == value.data() + value.size() ? std::optional{parsed + 1} : std::nullopt;
            } else {
                value = next ? std::to_string(*next) : "?";
                next = next ? std::optional{*next + 1} : std::nullopt;
            }
            if (visible) {
                api_.enumerators.try_emplace(qualify(key, *constant),
                                             Entity{.kind = "enumerator", .detail = value, .file = relative_file()});
            }
            scan_key(child, "inner");
        }
    }

    void record(const json::Value& node, const std::string& scope, Access access) {
        const auto* name = text_of(node, "name");
        if (name == nullptr || name->empty() || flag_of(node, "isImplicit") || access == Access::Private) {
            scan_key(node, "inner");
            return;
        }
        const auto key = qualify(scope, *name);
        const auto* tag = text_of(node, "tagUsed");
        const std::string kind = tag != nullptr ? *tag : "struct";
        const bool visible = ours();
        if (!flag_of(node, "completeDefinition")) {
            if (visible) {
                api_.types.try_emplace(key, Entity{.kind = kind, .detail = "", .file = relative_file()});
            }
            scan_key(node, "inner");
            return;
        }
        Class cls{.record = Record{.kind = kind, .file = relative_file()}, .name = key};
        if (const auto* bases = node.find("bases"); bases != nullptr && bases->as_array()) {
            for (const auto& base : *bases->as_array()) {
                const auto* how = text_of(base, "access");
                const auto [written, canonical] = type_of(base);
                cls.record.bases.push_back(std::format("{}{}{}", how != nullptr ? *how : "public",
                                                       flag_of(base, "isVirtual") ? " virtual " : " ", canonical));
            }
        }
        Access current = kind == "class" ? Access::Private : Access::Public;
        if (const auto* inner = node.find("inner"); inner != nullptr && inner->as_array()) {
            for (const auto& child : *inner->as_array()) {
                const auto* child_kind = text_of(child, "kind");
                const std::string k = child_kind != nullptr ? *child_kind : "";
                if (k == "AccessSpecDecl") {
                    scan(child);
                    if (const auto* a = text_of(child, "access")) {
                        current = access_of(*a);
                    }
                } else if (k == "FieldDecl") {
                    scan(child);
                    const auto* field = text_of(child, "name");
                    if (field != nullptr && !flag_of(child, "isImplicit")) {
                        cls.record.fields.push_back(
                            {.name = *field, .type = type_of(child).second, .is_public = current != Access::Private});
                    }
                } else {
                    handle(child, key, &cls, current);
                }
            }
        }
        if (visible) {
            api_.types.insert_or_assign(key, Entity{.kind = kind, .detail = "", .file = cls.record.file});
            api_.records.insert_or_assign(key, std::move(cls.record));
        }
    }

    void handle(const json::Value& node, const std::string& scope, Class* cls, Access access) {
        scan_key(node, "loc");
        scan_key(node, "range");
        const auto* kind_text = text_of(node, "kind");
        const std::string kind = kind_text != nullptr ? *kind_text : "";
        const auto* name = text_of(node, "name");
        if (kind == "NamespaceDecl") {
            // Anonymous and `detail` namespaces are not part of the API.
            if (name == nullptr || name->empty() || *name == "detail") {
                scan_key(node, "inner");
                return;
            }
            children(node, qualify(scope, *name));
        } else if (kind == "LinkageSpecDecl" || kind == "ExportDecl") {
            children(node, scope);
        } else if (kind == "FunctionDecl" || kind == "CXXMethodDecl" || kind == "CXXConstructorDecl" ||
                   kind == "CXXDestructorDecl" || kind == "CXXConversionDecl") {
            function(node, scope, cls, access, false);
        } else if (kind == "FunctionTemplateDecl") {
            // Template definitions are not compared, only the declaration's signature.
            const auto* inner = node.find("inner");
            bool found = false;
            if (inner != nullptr && inner->as_array()) {
                for (const auto& child : *inner->as_array()) {
                    const auto* child_kind = text_of(child, "kind");
                    if (!found && child_kind != nullptr &&
                        (*child_kind == "FunctionDecl" || *child_kind == "CXXMethodDecl" ||
                         *child_kind == "CXXConstructorDecl" || *child_kind == "CXXConversionDecl")) {
                        found = true;
                        scan_key(child, "loc");
                        scan_key(child, "range");
                        function(child, scope, nullptr, access, true);
                    } else {
                        scan(child);
                    }
                }
            }
        } else if (kind == "CXXRecordDecl" || kind == "RecordDecl") {
            record(node, scope, access);
        } else if (kind == "EnumDecl") {
            enumeration(node, scope, access);
        } else if ((kind == "ClassTemplateDecl" || kind == "TypeAliasTemplateDecl" || kind == "ConceptDecl" ||
                    kind == "VarTemplateDecl") &&
                   name != nullptr) {
            if (access != Access::Private && ours()) {
                const auto what = kind == "ClassTemplateDecl"       ? "class template"
                                  : kind == "TypeAliasTemplateDecl" ? "alias template"
                                  : kind == "ConceptDecl"           ? "concept"
                                                                    : "variable template";
                api_.types.try_emplace(qualify(scope, *name) + (kind == "ConceptDecl" ? "" : "<>"),
                                       Entity{.kind = what, .detail = "", .file = relative_file()});
            }
            scan_key(node, "inner");
        } else if ((kind == "TypedefDecl" || kind == "TypeAliasDecl") && name != nullptr) {
            if (!flag_of(node, "isImplicit") && access != Access::Private && ours()) {
                api_.types.try_emplace(
                    qualify(scope, *name),
                    Entity{.kind = "alias", .detail = type_of(node).second, .file = relative_file()});
            }
            scan_key(node, "inner");
        } else if (kind == "VarDecl" && name != nullptr) {
            if (access != Access::Private && ours()) {
                api_.variables.try_emplace(
                    qualify(scope, *name),
                    Entity{.kind = "variable", .detail = type_of(node).second, .file = relative_file()});
            }
            scan_key(node, "inner");
        } else {
            // Everything else only moves the current file along.
            if (const auto* object = node.as_object()) {
                for (const auto& [key, value] : *object) {
                    if (key != "loc" && key != "range") {
                        scan(value);
                    }
                }
            }
        }
    }

    void children(const json::Value& node, const std::string& scope) {
        if (const auto* inner = node.find("inner"); inner != nullptr && inner->as_array()) {
            for (const auto& child : *inner->as_array()) {
                handle(child, scope, nullptr, Access::Public);
            }
        }
    }
};

std::string_view level_order(Level level) {
    switch (level) {
    case Level::Api: return "0";
    case Level::Abi: return "1";
    case Level::Addition: return "2";
    }
    return "3";
}

/// Changes to the members, bases and virtual functions of a class defined in both versions.
void compare_records(const std::string& name, const Record& before, const Record& after, std::vector<Change>& out) {
    const auto shown = std::format("`{} {}`", after.kind, name);
    const auto find = [](const Record& r, const std::string& field) {
        return std::ranges::find(r.fields, field, &Field::name);
    };
    for (const auto& f : before.fields) {
        const auto now = find(after, f.name);
        if (now == after.fields.end()) {
            out.push_back({.level = f.is_public ? Level::Api : Level::Abi,
                           .what = "removed",
                           .text = std::format("the member `{}` of {}", f.name, shown),
                           .file = after.file});
        } else if (now->type != f.type) {
            out.push_back(
                {.level = f.is_public && now->is_public ? Level::Api : Level::Abi,
                 .what = "changed",
                 .text = std::format("the member `{}` of {} is now `{}` (was `{}`)", f.name, shown, now->type, f.type),
                 .file = after.file});
        } else if (f.is_public && !now->is_public) {
            out.push_back({.level = Level::Api,
                           .what = "changed",
                           .text = std::format("the member `{}` of {} is no longer public", f.name, shown),
                           .file = after.file});
        }
    }
    // Layout: a member added before an existing one, or members in another order.
    bool inserted = false;
    for (std::size_t i = 0; i < after.fields.size(); ++i) {
        const auto& f = after.fields[i];
        if (find(before, f.name) != before.fields.end()) {
            continue;
        }
        const auto later = std::find_if(after.fields.begin() + static_cast<std::ptrdiff_t>(i) + 1, after.fields.end(),
                                        [&](const Field& g) { return find(before, g.name) != before.fields.end(); });
        if (later != after.fields.end()) {
            if (!inserted) {
                out.push_back({.level = Level::Abi,
                               .what = "changed",
                               .text = std::format("{} gained a member before `{}`", shown, later->name),
                               .file = after.file});
            }
            inserted = true;
        } else {
            out.push_back({.level = Level::Abi,
                           .what = "changed",
                           .text = std::format("{} gained the member `{}`, so its size changed", shown, f.name),
                           .file = after.file});
        }
        if (f.is_public) {
            out.push_back({.level = Level::Addition,
                           .what = "added",
                           .text = std::format("the member `{}` of {}", f.name, shown),
                           .file = after.file});
        }
    }
    std::vector<std::string> kept_before;
    std::vector<std::string> kept_after;
    for (const auto& f : before.fields) {
        if (find(after, f.name) != after.fields.end()) {
            kept_before.push_back(f.name);
        }
    }
    for (const auto& f : after.fields) {
        if (find(before, f.name) != before.fields.end()) {
            kept_after.push_back(f.name);
        }
    }
    if (kept_before != kept_after) {
        out.push_back({.level = Level::Abi,
                       .what = "changed",
                       .text = std::format("{} has its members in another order", shown),
                       .file = after.file});
    }
    for (const auto& base : before.bases) {
        if (!std::ranges::contains(after.bases, base)) {
            out.push_back({.level = Level::Api,
                           .what = "changed",
                           .text = std::format("{} no longer derives from `{}`", shown, base),
                           .file = after.file});
        }
    }
    for (const auto& base : after.bases) {
        if (!std::ranges::contains(before.bases, base)) {
            out.push_back({.level = Level::Abi,
                           .what = "changed",
                           .text = std::format("{} now derives from `{}`", shown, base),
                           .file = after.file});
        }
    }
    if (before.virtuals != after.virtuals) {
        const bool appended = after.virtuals.size() > before.virtuals.size() &&
                              std::equal(before.virtuals.begin(), before.virtuals.end(), after.virtuals.begin());
        std::string text;
        if (appended) {
            std::vector<std::string> added(after.virtuals.begin() + static_cast<std::ptrdiff_t>(before.virtuals.size()),
                                           after.virtuals.end());
            text =
                std::format("{} gained the virtual function{} `{}`", shown, added.size() == 1 ? "" : "s", join(added));
        } else {
            text = std::format("{} has other virtual functions, or in another order", shown);
        }
        out.push_back({.level = Level::Abi, .what = "changed", .text = text, .file = after.file});
    }
}

/// Entities that are only compared by name and detail.
void compare_entities(const std::map<std::string, Entity>& before, const std::map<std::string, Entity>& after,
                      Level detail_level, std::vector<Change>& out) {
    for (const auto& [key, old] : before) {
        const auto now = after.find(key);
        if (now == after.end()) {
            out.push_back({.level = Level::Api,
                           .what = "removed",
                           .text = std::format("{} `{}`", old.kind, key),
                           .file = old.file});
        } else if (now->second.kind != old.kind) {
            out.push_back(
                {.level = Level::Api,
                 .what = "changed",
                 .text = std::format(
                     "`{}` is now {} {} (was {} {})", key,
                     now->second.kind.starts_with('a') || now->second.kind.starts_with('e') ? "an" : "a",
                     now->second.kind, old.kind.starts_with('a') || old.kind.starts_with('e') ? "an" : "a", old.kind),
                 .file = now->second.file});
        } else if (now->second.detail != old.detail && old.detail != "?" && now->second.detail != "?") {
            out.push_back(
                {.level = detail_level,
                 .what = "changed",
                 .text = std::format("{} `{}` is now `{}` (was `{}`)", old.kind, key, now->second.detail, old.detail),
                 .file = now->second.file});
        }
    }
    for (const auto& [key, now] : after) {
        if (!before.contains(key)) {
            out.push_back({.level = Level::Addition,
                           .what = "added",
                           .text = std::format("{} `{}`", now.kind, key),
                           .file = now.file});
        }
    }
}

/// The qualified name of a function key: "ns::f(int)" -> "ns::f".
std::string function_name(std::string_view key) { return std::string{key.substr(0, key.find('('))}; }

} // namespace

struct AstReader::State {
    std::string include;
    path root;
    int depth = 0;
    bool in_string = false;
    bool escape = false;
    bool in_inner = false;
    bool collecting = false;
    std::string element;
    std::string file; // the location file Clang wrote last
    Api api;
    std::optional<Error> error;

    void process() {
        const auto own = own_file(element);
        const auto before = file;
        const auto decl_file = own.value_or(before);
        if (auto last = last_file(element)) {
            file = std::move(*last);
        }
        if (error || !decl_file.starts_with(include)) {
            return;
        }
        auto parsed = json::parse(element);
        if (!parsed) {
            error = parsed.error();
            return;
        }
        Walker{api, include, root, before}.declaration(*parsed, "");
    }
};

AstReader::AstReader(path include_dir) : state_(std::make_unique<State>()) {
    auto prefix = include_dir.lexically_normal().generic_string();
    if (!prefix.ends_with('/')) {
        prefix += '/';
    }
    state_->include = std::move(prefix);
    state_->root = include_dir.lexically_normal().parent_path();
    if (state_->root.filename().empty()) {
        state_->root = state_->root.parent_path();
    }
}

AstReader::~AstReader() = default;
AstReader::AstReader(AstReader&&) noexcept = default;
AstReader& AstReader::operator=(AstReader&&) noexcept = default;

void AstReader::feed(std::string_view chunk) {
    auto& s = *state_;
    std::size_t start = 0; // where the part of `chunk` that belongs to the element begins
    for (std::size_t i = 0; i < chunk.size(); ++i) {
        const char c = chunk[i];
        if (s.in_string) {
            if (s.escape) {
                s.escape = false;
            } else if (c == '\\') {
                s.escape = true;
            } else if (c == '"') {
                s.in_string = false;
            }
            continue;
        }
        if (c == '"') {
            s.in_string = true;
        } else if (c == '{' || c == '[') {
            // The translation unit is the object at depth 1; its only array is `inner`.
            if (s.depth == 1 && c == '[') {
                s.in_inner = true;
            } else if (s.in_inner && s.depth == 2 && c == '{') {
                s.collecting = true;
                s.element.clear();
                start = i;
            }
            ++s.depth;
        } else if (c == '}' || c == ']') {
            --s.depth;
            if (s.collecting && s.depth == 2) {
                s.element.append(chunk.substr(start, i + 1 - start));
                s.collecting = false;
                s.process();
                s.element.clear();
            } else if (s.depth == 1 && c == ']') {
                s.in_inner = false;
            }
        }
    }
    if (s.collecting) {
        s.element.append(chunk.substr(start));
    }
}

Result<Api> AstReader::finish() {
    if (state_->error) {
        return std::unexpected(*state_->error);
    }
    return std::move(state_->api);
}

Result<Api> read_api(std::string_view dump, const path& include_dir) {
    AstReader reader{include_dir};
    reader.feed(dump);
    return reader.finish();
}

std::vector<Change> compare(const Api& before, const Api& after) {
    std::vector<Change> out;
    // Functions, with a signature that changed reported as one change.
    std::map<std::string, std::vector<std::string>> removed_by_name;
    std::map<std::string, std::vector<std::string>> added_by_name;
    for (const auto& [key, fn] : before.functions) {
        if (!after.functions.contains(key)) {
            removed_by_name[function_name(key)].push_back(key);
        }
    }
    for (const auto& [key, fn] : after.functions) {
        if (!before.functions.contains(key)) {
            added_by_name[function_name(key)].push_back(key);
        }
    }
    for (const auto& [name, removed] : removed_by_name) {
        const auto added = added_by_name.find(name);
        if (removed.size() == 1 && added != added_by_name.end() && added->second.size() == 1) {
            const auto& old = before.functions.find(removed.front())->second;
            const auto& now = after.functions.find(added->second.front())->second;
            out.push_back({.level = Level::Api,
                           .what = "changed",
                           .text = std::format("`{}` is now `{}`", old.display, now.display),
                           .file = now.file});
            added_by_name.erase(added);
            continue;
        }
        for (const auto& key : removed) {
            const auto& old = before.functions.find(key)->second;
            out.push_back(
                {.level = Level::Api, .what = "removed", .text = std::format("`{}`", old.display), .file = old.file});
        }
    }
    for (const auto& [name, added] : added_by_name) {
        for (const auto& key : added) {
            const auto& now = after.functions.find(key)->second;
            out.push_back({.level = Level::Addition,
                           .what = "added",
                           .text = std::format("`{}`", now.display),
                           .file = now.file});
        }
    }
    for (const auto& [key, old] : before.functions) {
        const auto now = after.functions.find(key);
        if (now == after.functions.end()) {
            continue;
        }
        if (now->second.type != old.type) {
            out.push_back({.level = Level::Api,
                           .what = "changed",
                           .text = std::format("the type of `{}` is now `{}` (was `{}`)", old.display, now->second.type,
                                               old.type),
                           .file = now->second.file});
        }
        if (now->second.defaults < old.defaults) {
            out.push_back({.level = Level::Api,
                           .what = "changed",
                           .text = std::format("`{}` lost a default argument", old.display),
                           .file = now->second.file});
        } else if (now->second.defaults > old.defaults) {
            out.push_back({.level = Level::Addition,
                           .what = "added",
                           .text = std::format("a default argument of `{}`", now->second.display),
                           .file = now->second.file});
        }
    }
    compare_entities(before.types, after.types, Level::Api, out);
    compare_entities(before.variables, after.variables, Level::Api, out);
    compare_entities(before.enumerators, after.enumerators, Level::Abi, out);
    for (const auto& [name, old] : before.records) {
        if (const auto now = after.records.find(name); now != after.records.end()) {
            compare_records(name, old, now->second, out);
        } else if (after.types.contains(name)) {
            out.push_back({.level = Level::Api,
                           .what = "changed",
                           .text = std::format("`{} {}` is only declared now, no longer defined", old.kind, name),
                           .file = after.types.find(name)->second.file});
        }
    }
    std::ranges::sort(out, [](const Change& a, const Change& b) {
        return std::tuple{level_order(a.level), a.file, a.text} < std::tuple{level_order(b.level), b.file, b.text};
    });
    return out;
}

Verdict judge(std::string_view package, const Version& from, const Version& to, const std::vector<Change>& changes,
              bool abi_matters) {
    enum class Allowed { Anything, Additions, Nothing };
    Allowed allowed = Allowed::Nothing;
    if (to.is_prerelease() || to.major != from.major ||
        (from.major == 0 && (from.minor == 0 || to.minor != from.minor))) {
        allowed = Allowed::Anything;
    } else if (from.major == 0 || to.minor != from.minor) {
        allowed = Allowed::Additions;
    }
    const bool breaking = std::ranges::any_of(
        changes, [&](const Change& c) { return c.level == Level::Api || (c.level == Level::Abi && abi_matters); });
    const bool additions = std::ranges::any_of(changes, [](const Change& c) { return c.level == Level::Addition; });
    Verdict verdict;
    verdict.needed = breaking ? "a major" : additions ? "a minor" : "no";
    verdict.ok = allowed == Allowed::Anything || (allowed == Allowed::Additions && !breaking) ||
                 (allowed == Allowed::Nothing && !breaking && !additions);
    if (verdict.ok) {
        return verdict;
    }
    const auto kind = to.major == from.major && to.minor == from.minor ? "patch" : "minor";
    std::string& text = verdict.headline;
    std::string& help = verdict.help;
    if (breaking) {
        const auto next = from.major > 0   ? Version{from.major + 1, 0, 0, {}, {}}
                          : from.minor > 0 ? Version{0, from.minor + 1, 0, {}, {}}
                                           : Version{0, 0, from.patch + 1, {}, {}};
        text = std::format("`{}` {} has breaking changes for a {} release", package, to, kind);
        help = std::format("help: publish it as {}, or restore the declarations", next);
    } else {
        text = std::format("`{}` {} adds to the API, which a patch release can't", package, to);
        help = std::format("help: publish it as {}", Version{from.major, from.minor + 1, 0, {}, {}});
    }
    std::vector<Change> shown;
    std::ranges::copy_if(changes, std::back_inserter(shown), [&](const Change& c) {
        return breaking ? (c.level == Level::Api || (c.level == Level::Abi && abi_matters))
                        : c.level == Level::Addition;
    });
    verdict.message = text;
    for (const auto& line : describe(shown, abi_matters)) {
        verdict.message += "\n" + line;
    }
    verdict.message += "\n  " + help;
    return verdict;
}

std::vector<std::string> describe(const std::vector<Change>& changes, bool abi_matters) {
    std::vector<std::string> out;
    for (const auto& c : changes) {
        std::string note;
        if (c.level == Level::Abi) {
            note = abi_matters ? " (ABI)" : " (ABI only: not counted, the library is static)";
        }
        out.push_back(
            std::format("  {:<9} {}{}{}", c.what + ":", c.text, c.file.empty() ? "" : " (" + c.file + ")", note));
    }
    return out;
}

Result<path> find_clang(Language language, const std::optional<path>& compiler) {
    if (compiler && compiler->filename().string().find("clang") != std::string::npos &&
        compiler->filename().string().find("clang-cl") == std::string::npos) {
        return *compiler;
    }
    const auto name = language == Language::C ? "clang" : "clang++";
    if (auto found = process::find_program(name)) {
        return *found;
    }
    return fail("the API check needs Clang, and there is no `{}` in PATH; install Clang, or use a managed one with "
                "`[toolchain] compiler = \"clang@22\"`",
                name);
}

Result<Api> extract(const Manifest& package, const std::vector<std::string>& features, const HeaderSetup& setup,
                    const path& work_dir) {
    const auto include = package.root / "include";
    auto files = fs::list_files(include, true);
    if (!files) {
        return forward_error(files);
    }
    constexpr std::array kHeaders{".h", ".hh", ".hpp", ".hxx", ".h++"};
    std::string tu;
    for (const auto& f : *files) {
        if (std::ranges::contains(kHeaders, f.extension().string())) {
            tu += std::format("#include \"{}\"\n", f.generic_string());
        }
    }
    if (tu.empty()) {
        return Api{};
    }
    // Stand-ins for the `<name>/export.h(pp)` headers CMake generates: the macros, empty.
    const auto export_dir = work_dir / "export";
    std::vector<std::string> exporting = setup.export_headers;
    exporting.push_back(package.name);
    for (const auto& name : exporting) {
        std::string id;
        for (const char c : to_identifier(name)) {
            id += static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
        }
        std::string text = "#pragma once\n";
        for (const auto* suffix :
             {"_EXPORT", "_NO_EXPORT", "_DEPRECATED", "_DEPRECATED_EXPORT", "_DEPRECATED_NO_EXPORT"}) {
            text += std::format("#define {}{}\n", id, suffix);
        }
        for (const auto* ext : {"h", "hpp"}) {
            if (auto written = fs::write_if_changed(export_dir / name / std::format("export.{}", ext), text);
                !written) {
                return forward_error(written);
            }
        }
    }
    const bool c = package.language == Language::C;
    const auto tu_file = work_dir / (c ? "api.c" : "api.cpp");
    if (auto written = fs::write_if_changed(tu_file, tu); !written) {
        return forward_error(written);
    }
    std::string standard = std::to_string(package.standard);
    if (!c && package.standard == 26) {
        standard = "2c";
    }
    std::vector<std::string> args{setup.clang.string()};
    if (c) {
        args.insert(args.end(), {"-x", "c"});
    }
    args.insert(args.end(), {std::format("-std={}{}", c ? "c" : "c++", standard), "-fsyntax-only", "-w", "-I",
                             include.string(), "-I", export_dir.string()});
    for (const auto& dir : package.build.include_dirs) {
        args.insert(args.end(), {"-I", (package.root / dir).string()});
    }
    if (const auto gen = generated_dir(package.target_dir(), package.name); fs::is_directory(gen)) {
        args.insert(args.end(), {"-I", gen.string()});
    }
    for (const auto& dir : setup.include_dirs) {
        args.insert(args.end(), {"-isystem", dir.string()});
    }
    for (const auto& define : package.build.defines) {
        args.push_back("-D" + define);
    }
    for (const auto& feature : features) {
        args.push_back(std::format("-D{}=1", feature_macro(package.name, feature)));
    }
    args.insert(args.end(), setup.defines.begin(), setup.defines.end());
    args.push_back(tu_file.string());
    auto dump = args;
    dump.insert(dump.end() - 1, {"-Xclang", "-ast-dump=json"});
    AstReader reader{include};
    auto run = process::run(dump, {.on_output = [&](std::string_view chunk) { reader.feed(chunk); }});
    if (!run) {
        return forward_error(run);
    }
    if (run->exit_code != 0) {
        // Run again for the errors alone (the dump drowned them).
        std::string errors;
        (void)process::run(args, {.on_output = [&](std::string_view chunk) {
                               if (errors.size() < 4000) {
                                   errors.append(chunk);
                               }
                           }});
        std::string first;
        std::size_t lines = 0;
        for (std::size_t pos = 0; pos < errors.size() && lines < 10; ++lines) {
            const auto end = errors.find('\n', pos);
            first += "\n    " + errors.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            pos = end == std::string::npos ? errors.size() : end + 1;
        }
        return fail("the public headers of `{}` v{} don't compile on their own with `{}`:{}", package.name,
                    package.version, setup.clang.string(), first);
    }
    return reader.finish();
}

std::string abidiff_summary(std::string_view report) {
    std::string out;
    while (!report.empty()) {
        const auto newline = report.find('\n');
        auto line = report.substr(0, newline);
        report.remove_prefix(newline == std::string_view::npos ? report.size() : newline + 1);
        const auto start = line.find_first_not_of(" \t");
        if (start == std::string_view::npos || line.find("changes summary:") == std::string_view::npos) {
            continue;
        }
        line.remove_prefix(start);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.remove_suffix(1);
        }
        out += (out.empty() ? "" : "; ") + std::string{line};
    }
    return out;
}

Result<std::optional<Level>> abidiff_level(int status, std::string_view report) {
    if ((status & 3) != 0) {
        return fail("abidiff failed (exit status {})", status);
    }
    if ((status & 8) != 0) {
        return std::optional{Level::Abi};
    }
    if ((status & 4) == 0) {
        return std::optional<Level>{};
    }
    // "N Removed" and "N Changed" in the summary lines (not "(N filtered out)").
    const auto summary = abidiff_summary(report);
    for (const std::string_view word : {" Removed", " Changed"}) {
        for (auto pos = summary.find(word); pos != std::string::npos; pos = summary.find(word, pos + 1)) {
            auto begin = pos;
            while (begin > 0 && summary[begin - 1] >= '0' && summary[begin - 1] <= '9') {
                --begin;
            }
            if (begin < pos && std::string_view{summary}.substr(begin, pos - begin).find_first_not_of('0') !=
                                   std::string_view::npos) {
                return std::optional{Level::Abi};
            }
        }
    }
    return std::optional{Level::Addition};
}

} // namespace cx::semver_check
