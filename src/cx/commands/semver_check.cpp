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
#include "cx/buildsys/ninja_gen.hpp"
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
#include <functional>
#include <iterator>
#include <map>
#include <memory>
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
    const std::string shown = without_locations(written != nullptr ? *written : "");
    return {shown, desugared != nullptr ? without_locations(*desugared) : shown};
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

bool is_header(const path& file) {
    constexpr std::array kHeaders{".h", ".hh", ".hpp", ".hxx", ".h++"};
    return std::ranges::contains(kHeaders, file.extension().string());
}

/// A function type up to `what` (" noexcept", " -> ") outside of parentheses.
std::string_view cut_at(std::string_view function_type, std::string_view what) {
    int depth = 0;
    for (std::size_t i = 0; i < function_type.size(); ++i) {
        depth += function_type[i] == '(' ? 1 : function_type[i] == ')' ? -1 : 0;
        if (depth == 0 && function_type.substr(i).starts_with(what)) {
            return function_type.substr(0, i);
        }
    }
    return function_type;
}

/// A function type without its exception specification, which stands before a trailing return type.
std::string without_noexcept(std::string_view function_type) {
    const auto head = cut_at(function_type, " noexcept");
    if (head.size() == function_type.size()) {
        return std::string{function_type};
    }
    const auto before_return = cut_at(function_type, " -> ");
    return std::string{head} + std::string{function_type.substr(before_return.size())};
}

/// The qualifiers after a function type's parameters that change the signature: `const`,
/// `volatile`, `&` and `&&` (not `noexcept`).
std::string method_suffix(std::string_view function_type) {
    // A trailing return type and a `noexcept(...)` may have parentheses of their own.
    function_type = cut_at(cut_at(function_type, " -> "), " noexcept");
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

bool is_identifier(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/// Replaces whole identifiers in a type, but not the ones a `::` or `.` puts in another scope
/// (`typename T::type`).
std::string replace_names(std::string_view text, const std::map<std::string, std::string, std::less<>>& names) {
    if (names.empty()) {
        return std::string{text};
    }
    std::string out;
    for (std::size_t i = 0; i < text.size();) {
        if (!is_identifier(text[i])) {
            out += text[i++];
            continue;
        }
        const auto start = i;
        while (i < text.size() && is_identifier(text[i])) {
            ++i;
        }
        const auto word = text.substr(start, i - start);
        const bool member = start > 0 && (text[start - 1] == ':' || text[start - 1] == '.');
        const auto found = member ? names.end() : names.find(word);
        out += found != names.end() ? std::string_view{found->second} : word;
    }
    return out;
}

bool is_function(std::string_view kind) {
    return kind == "FunctionDecl" || kind == "CXXMethodDecl" || kind == "CXXConstructorDecl" ||
           kind == "CXXDestructorDecl" || kind == "CXXConversionDecl";
}

/// Builds the API from parsed declarations, following the location files in order.
class Walker {
public:
    /** With `module`, the declarations of a module unit: only the exported ones are read. */
    Walker(Api& api, std::string include_prefix, path root, std::string current, bool module)
        : api_(api), include_(std::move(include_prefix)), root_(std::move(root)), current_(std::move(current)),
          module_(module) {}

    void declaration(const json::Value& node, const std::string& scope) {
        handle(node, scope, nullptr, Access::Public);
    }

private:
    Api& api_;
    std::string include_;
    path root_;
    std::string current_;
    bool module_;
    /** Inside `export`. */
    bool exported_ = false;

    using Names = std::map<std::string, std::string, std::less<>>;
    /// The template parameters in scope, by name: `T` is `type-parameter-0-0`, as Clang names it
    /// in canonical types. So renaming one is no change.
    Names parameters_;
    /// The class being read is a template, or inside one.
    bool in_class_template_ = false;

    /// Adds a template's parameters to the scope until it's destroyed.
    class TemplateScope {
    public:
        TemplateScope(Walker& walker, const json::Value& node) : walker_(walker), saved_(walker.parameters_) {
            const auto* inner = node.find("inner");
            if (inner == nullptr || inner->as_array() == nullptr) {
                return;
            }
            for (const auto& child : *inner->as_array()) {
                const auto* kind = text_of(child, "kind");
                const auto* name = text_of(child, "name");
                const auto* depth = child.find("depth");
                const auto* index = child.find("index");
                if (kind == nullptr || name == nullptr || depth == nullptr || index == nullptr ||
                    (*kind != "TemplateTypeParmDecl" && *kind != "NonTypeTemplateParmDecl" &&
                     *kind != "TemplateTemplateParmDecl")) {
                    continue;
                }
                walker.parameters_.insert_or_assign(*name,
                                                    std::format("type-parameter-{}-{}", depth->as_integer().value_or(0),
                                                                index->as_integer().value_or(0)));
            }
        }
        ~TemplateScope() { walker_.get().parameters_ = std::move(saved_); }
        TemplateScope(const TemplateScope&) = delete;
        TemplateScope& operator=(const TemplateScope&) = delete;
        TemplateScope(TemplateScope&&) = delete;
        TemplateScope& operator=(TemplateScope&&) = delete;

    private:
        std::reference_wrapper<Walker> walker_;
        Names saved_;
    };

    /// A type or name as compared: template parameters by position.
    [[nodiscard]] std::string canonical(std::string_view text) const { return replace_names(text, parameters_); }

    /// The same for people: positions Clang wrote itself get the parameters' names back.
    [[nodiscard]] std::string readable(std::string text) const {
        for (const auto& [name, position] : parameters_) {
            for (auto at = text.find(position); at != std::string::npos; at = text.find(position, at + name.size())) {
                const auto end = at + position.size();
                if (end == text.size() || !is_identifier(text[end])) {
                    text.replace(at, position.size(), name);
                }
            }
        }
        return text;
    }

    /// An alias, variable or data member whose type is its detail.
    [[nodiscard]] Entity typed_entity(std::string kind, const json::Value& node) const {
        const auto type = type_of(node).second;
        auto compared = canonical(type);
        const bool same = compared == type;
        return Entity{.kind = std::move(kind),
                      .detail = std::move(compared),
                      .file = relative_file(),
                      .shown_detail = same ? std::nullopt : std::optional{type}};
    }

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

    /** An exported declaration belongs to the module wherever it's written (`export { #include "x.hpp" }`). */
    [[nodiscard]] bool ours() const { return module_ ? exported_ : current_.starts_with(include_); }

    [[nodiscard]] std::string relative_file() const {
        return path{current_}.lexically_relative(root_).generic_string();
    }

    /// Parameters of a function: (keys, shown types, default arguments).
    [[nodiscard]] std::tuple<std::vector<std::string>, std::vector<std::string>, std::size_t>
    params(const json::Value& fn) const {
        std::vector<std::string> keys;
        std::vector<std::string> shown;
        std::size_t defaults = 0;
        if (const auto* inner = fn.find("inner"); inner != nullptr && inner->as_array()) {
            for (const auto& child : *inner->as_array()) {
                if (const auto* kind = text_of(child, "kind"); kind == nullptr || *kind != "ParmVarDecl") {
                    continue;
                }
                auto [written, resolved] = type_of(child);
                keys.push_back(canonical(resolved));
                shown.push_back(std::move(written));
                defaults += child.find("init") != nullptr ? 1 : 0;
            }
        }
        return {keys, shown, defaults};
    }

    /// The class whose members are read.
    struct Class {
        Record record;
        /// Its name without scope and template arguments: what its constructors are called.
        std::string name;
    };

    void function(const json::Value& node, const std::string& scope, Class* cls, Access access, bool templated) {
        const auto* declared_name = text_of(node, "name");
        const auto* kind = text_of(node, "kind");
        // A member defined outside of its class was read inside of it.
        const bool out_of_class = cls == nullptr && kind != nullptr && *kind != "FunctionDecl";
        if (declared_name == nullptr || flag_of(node, "isImplicit") || out_of_class) {
            scan_key(node, "inner");
            return;
        }
        auto fn_type = type_of(node);
        if (in_class_template_) {
            // It often depends on the parameters, spelled as the expression it was written as.
            fn_type = {without_noexcept(fn_type.first), without_noexcept(fn_type.second)};
        }
        // Clang names a class template's constructors with the parameters: `Result<T, E>`.
        std::string name = *declared_name;
        if (cls != nullptr && *kind == "CXXConstructorDecl") {
            name = cls->name;
        } else if (cls != nullptr && *kind == "CXXDestructorDecl") {
            name = "~" + cls->name;
        }
        auto [keys, shown, defaults] = params(node);
        const auto suffix = method_suffix(fn_type.first);
        const auto signature = std::format("{}({}){}", name, join(shown), suffix);
        if (cls != nullptr && flag_of(node, "virtual")) {
            cls->record.virtuals.push_back(signature); // private ones have vtable slots too
        }
        if (access != Access::Private && ours()) {
            const auto prefix = templated ? std::string{"template "} : std::string{};
            // A conversion function's name is a type.
            const auto key_name = *kind == "CXXConversionDecl" ? canonical(name) : name;
            const auto key = prefix + std::format("{}({}){}", qualify(scope, key_name), join(keys), suffix);
            const auto type = templated ? std::string{} : fn_type.second;
            const auto [it, added] =
                api_.functions.try_emplace(key, Function{.display = readable(prefix + qualify(scope, signature)),
                                                         .name = prefix + qualify(scope, key_name),
                                                         .types = {{canonical(type), type}},
                                                         .defaults = defaults,
                                                         .file = relative_file()});
            if (!added && in_class_template_) {
                // Overloads that only their `requires` clauses tell apart, in any order.
                it->second.types.try_emplace(canonical(type), type);
                it->second.defaults = std::max(it->second.defaults, defaults);
            }
        }
        scan_key(node, "inner");
    }

    void enumeration(const json::Value& node, const std::string& scope, Access access) {
        const auto* name = text_of(node, "name");
        const bool has_name = name != nullptr && !name->empty();
        const auto key = has_name ? qualify(scope, *name) : scope;
        const bool visible = access != Access::Private && ours();
        if (has_name && visible) {
            std::string underlying;
            if (const auto* fixed = node.find("fixedUnderlyingType")) {
                if (const auto* t = text_of(*fixed, "qualType")) {
                    underlying = *t;
                }
            }
            api_.types.try_emplace(key,
                                   named(Entity{.kind = "enum", .detail = underlying, .file = relative_file()}, key));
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
                const auto constant_key = qualify(key, *constant);
                api_.enumerators.try_emplace(
                    constant_key,
                    named(Entity{.kind = "enumerator", .detail = value, .file = relative_file()}, constant_key));
            }
            scan_key(child, "inner");
        }
    }

    /// A class, or with `arguments` (`<>`, `<T, void>`) the pattern of a class template or of a
    /// partial specialization, whose own entry the caller makes.
    void record(const json::Value& node, const std::string& scope, Access access,
                const std::optional<std::string>& arguments = std::nullopt) {
        const auto* name = text_of(node, "name");
        if (name == nullptr || name->empty() || flag_of(node, "isImplicit") || access == Access::Private) {
            scan_key(node, "inner");
            return;
        }
        const auto key = qualify(scope, *name) + arguments.value_or("");
        const auto* tag = text_of(node, "tagUsed");
        const std::string kind = tag != nullptr ? *tag : "struct";
        const bool visible = ours();
        if (!flag_of(node, "completeDefinition")) {
            if (visible && !arguments) {
                api_.types.try_emplace(key, class_entity(kind, key, relative_file()));
            }
            scan_key(node, "inner");
            return;
        }
        const bool was_in_template = std::exchange(in_class_template_, in_class_template_ || arguments.has_value());
        Class cls{.record = Record{.kind = kind, .file = relative_file()}, .name = *name};
        if (const auto* bases = node.find("bases"); bases != nullptr && bases->as_array()) {
            for (const auto& base : *bases->as_array()) {
                const auto* how = text_of(base, "access");
                const auto resolved = type_of(base).second;
                cls.record.bases.push_back(std::format("{}{}{}", how != nullptr ? *how : "public",
                                                       flag_of(base, "isVirtual") ? " virtual " : " ", resolved));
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
                        if (in_class_template_ && current != Access::Private && ours()) {
                            api_.variables.try_emplace(qualify(key, *field),
                                                       named(typed_entity("member", child), qualify(key, *field)));
                        }
                        cls.record.fields.push_back(
                            {.name = *field, .type = type_of(child).second, .is_public = current != Access::Private});
                    }
                } else {
                    handle(child, key, &cls, current);
                }
            }
        }
        // Without a layout in templates: it depends on the arguments.
        if (visible && !arguments) {
            api_.types.insert_or_assign(key, class_entity(kind, key, cls.record.file));
            if (!in_class_template_) {
                api_.records.insert_or_assign(key, std::move(cls.record));
            }
        }
        in_class_template_ = was_in_template;
    }

    /// Shows an entity by `key` with the template parameters' names.
    [[nodiscard]] Entity named(Entity entity, const std::string& key) const {
        if (auto shown = readable(key); shown != key) {
            entity.shown_name = std::move(shown);
        }
        return entity;
    }

    [[nodiscard]] Entity class_entity(const std::string& kind, const std::string& key, std::string file) const {
        return named(Entity{.kind = kind, .detail = "", .file = std::move(file)}, key);
    }

    /// A class template: the members of its pattern. The specializations Clang lists in it are
    /// instantiations, which depend on what the headers happen to use.
    void class_template(const json::Value& node, const std::string& scope, Access access) {
        const TemplateScope parameters{*this, node};
        const auto* inner = node.find("inner");
        if (inner == nullptr || inner->as_array() == nullptr) {
            return;
        }
        bool found = false;
        for (const auto& child : *inner->as_array()) {
            const auto* kind = text_of(child, "kind");
            if (!found && kind != nullptr && *kind == "CXXRecordDecl") {
                found = true;
                scan_key(child, "loc");
                scan_key(child, "range");
                record(child, scope, access, "<>");
            } else {
                scan(child);
            }
        }
    }

    /// A partial specialization, by the arguments it's for: `ns::Result<T, void>`.
    void partial_specialization(const json::Value& node, const std::string& scope, Access access) {
        const TemplateScope parameters{*this, node};
        std::vector<std::string> arguments;
        if (const auto* inner = node.find("inner"); inner != nullptr && inner->as_array()) {
            for (const auto& child : *inner->as_array()) {
                if (const auto* kind = text_of(child, "kind"); kind != nullptr && *kind == "TemplateArgument") {
                    arguments.push_back(template_argument(child));
                }
            }
        }
        const auto* name = text_of(node, "name");
        // An expression as an argument has no text in the dump, so such specializations can't be told apart.
        if (name == nullptr || arguments.empty() || std::ranges::contains(arguments, std::string{})) {
            scan_key(node, "inner");
            return;
        }
        const auto list = std::format("<{}>", join(arguments));
        if (access != Access::Private && ours()) {
            const auto key = qualify(scope, *name) + list;
            api_.types.try_emplace(key, class_entity("class template specialization", key, relative_file()));
        }
        record(node, scope, access, list);
    }

    /// A template argument as text, or "" when the dump doesn't have it.
    [[nodiscard]] std::string template_argument(const json::Value& argument) const {
        if (argument.find("type") != nullptr) {
            return canonical(type_of(argument).second);
        }
        if (const auto* value = argument.find("value")) {
            if (const auto* text = value->as_string()) {
                return *text;
            }
            return value->as_integer() ? std::to_string(*value->as_integer()) : std::string{};
        }
        return {};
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
        } else if (kind == "ExportDecl") {
            const bool outer = std::exchange(exported_, true);
            children(node, scope);
            exported_ = outer;
        } else if (kind == "UsingDecl" && module_ && cls == nullptr && name != nullptr) {
            // `export using lib::f;`: how a module exports what a header declares.
            if (ours()) {
                const auto colon = name->rfind("::");
                const auto key = qualify(scope, colon == std::string::npos ? *name : name->substr(colon + 2));
                api_.types.try_emplace(key, class_entity("name", key, relative_file()));
            }
            scan_key(node, "inner");
        } else if (kind == "LinkageSpecDecl") {
            children(node, scope);
        } else if (is_function(kind)) {
            function(node, scope, cls, access, false);
        } else if (kind == "FunctionTemplateDecl") {
            // Template definitions are not compared, only the declaration's signature.
            const TemplateScope parameters{*this, node};
            const auto* inner = node.find("inner");
            bool found = false;
            if (inner != nullptr && inner->as_array()) {
                for (const auto& child : *inner->as_array()) {
                    const auto* child_kind = text_of(child, "kind");
                    if (!found && child_kind != nullptr && is_function(*child_kind)) {
                        found = true;
                        scan_key(child, "loc");
                        scan_key(child, "range");
                        function(child, scope, cls, access, true);
                    } else {
                        scan(child);
                    }
                }
            }
        } else if (kind == "CXXRecordDecl" || kind == "RecordDecl") {
            record(node, scope, access);
        } else if (kind == "ClassTemplatePartialSpecializationDecl") {
            partial_specialization(node, scope, access);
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
                const auto key = qualify(scope, *name) + (kind == "ConceptDecl" ? "" : "<>");
                api_.types.try_emplace(key, class_entity(what, key, relative_file()));
            }
            if (kind == "ClassTemplateDecl") {
                class_template(node, scope, access);
            } else {
                scan_key(node, "inner");
            }
        } else if ((kind == "TypedefDecl" || kind == "TypeAliasDecl") && name != nullptr) {
            if (!flag_of(node, "isImplicit") && access != Access::Private && ours()) {
                const auto key = qualify(scope, *name);
                api_.types.try_emplace(key, named(typed_entity("alias", node), key));
            }
            scan_key(node, "inner");
        } else if (kind == "VarDecl" && name != nullptr) {
            if (access != Access::Private && ours()) {
                const auto key = qualify(scope, *name);
                api_.variables.try_emplace(key, named(typed_entity("variable", node), key));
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
    const auto detail = [](const Entity& e) { return e.shown_detail.value_or(e.detail); };
    for (const auto& [key, old] : before) {
        const auto now = after.find(key);
        const auto name = old.shown_name.value_or(key);
        if (now == after.end()) {
            out.push_back({.level = Level::Api,
                           .what = "removed",
                           .text = std::format("{} `{}`", old.kind, name),
                           .file = old.file});
        } else if (now->second.kind != old.kind) {
            out.push_back(
                {.level = Level::Api,
                 .what = "changed",
                 .text = std::format(
                     "`{}` is now {} {} (was {} {})", name,
                     now->second.kind.starts_with('a') || now->second.kind.starts_with('e') ? "an" : "a",
                     now->second.kind, old.kind.starts_with('a') || old.kind.starts_with('e') ? "an" : "a", old.kind),
                 .file = now->second.file});
        } else if (now->second.detail != old.detail && old.detail != "?" && now->second.detail != "?") {
            out.push_back({.level = detail_level,
                           .what = "changed",
                           .text = std::format("{} `{}` is now `{}` (was `{}`)", old.kind, name, detail(now->second),
                                               detail(old)),
                           .file = now->second.file});
        }
    }
    for (const auto& [key, now] : after) {
        if (!before.contains(key)) {
            out.push_back({.level = Level::Addition,
                           .what = "added",
                           .text = std::format("{} `{}`", now.kind, now.shown_name.value_or(key)),
                           .file = now.file});
        }
    }
}

} // namespace

std::string without_locations(std::string_view type) {
    // "(lambda at <path>:<line>:<column>)". The path may have spaces and parentheses, so the end is
    // the first `:<line>:<column>)`, not the first `)`; a type may have several.
    const auto location_end = [&](std::size_t from) {
        const auto digits = [&](std::size_t i) {
            while (i < type.size() && type[i] >= '0' && type[i] <= '9') {
                ++i;
            }
            return i;
        };
        for (auto colon = type.find(':', from); colon != std::string_view::npos; colon = type.find(':', colon + 1)) {
            const auto line = digits(colon + 1);
            if (line == colon + 1 || line >= type.size() || type[line] != ':') {
                continue;
            }
            const auto column = digits(line + 1);
            if (column > line + 1 && column < type.size() && type[column] == ')') {
                return column;
            }
        }
        return std::string_view::npos;
    };
    std::string out;
    std::size_t i = 0;
    while (i < type.size()) {
        const auto rest = type.substr(i);
        if (rest.starts_with("(lambda at ") || rest.starts_with("(unnamed ") || rest.starts_with("(anonymous ")) {
            // " at " right after "(lambda", or after the kind: "(unnamed struct at ".
            const auto at = rest.find(" at ");
            const auto end =
                at == std::string_view::npos || rest.substr(1, at - 1).find_first_of("()") != std::string_view::npos
                    ? std::string_view::npos
                    : location_end(i + at + 4);
            if (end != std::string_view::npos) {
                out += rest.substr(0, at);
                i = end; // the closing parenthesis
                continue;
            }
        }
        out += type[i++];
    }
    return out;
}

struct AstReader::State {
    std::string include;
    path root;
    bool module = false;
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
        Walker{api, include, root, before, module}.declaration(*parsed, "");
    }
};

AstReader::AstReader(path dir, Source source) : state_(std::make_unique<State>()) {
    auto prefix = dir.lexically_normal().generic_string();
    if (!prefix.ends_with('/')) {
        prefix += '/';
    }
    state_->include = std::move(prefix);
    state_->module = source == Source::ModuleUnit;
    auto root = path{state_->include}.parent_path(); // without the slash
    state_->root = state_->module ? root : root.parent_path();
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

Result<Api> read_api(std::string_view dump, const path& dir, AstReader::Source source) {
    AstReader reader{dir, source};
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
            removed_by_name[fn.name].push_back(key);
        }
    }
    for (const auto& [key, fn] : after.functions) {
        if (!before.functions.contains(key)) {
            added_by_name[fn.name].push_back(key);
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
        if (now->second.types.size() == 1 && old.types.size() == 1) {
            if (now->second.types.begin()->first != old.types.begin()->first) {
                out.push_back({.level = Level::Api,
                               .what = "changed",
                               .text = std::format("the type of `{}` is now `{}` (was `{}`)", old.display,
                                                   now->second.types.begin()->second, old.types.begin()->second),
                               .file = now->second.file});
            }
        } else {
            for (const auto& [type, shown] : old.types) {
                if (!now->second.types.contains(type)) {
                    out.push_back({.level = Level::Api,
                                   .what = "removed",
                                   .text = std::format("the overload of `{}` with the type `{}`", old.display, shown),
                                   .file = now->second.file});
                }
            }
            for (const auto& [type, shown] : now->second.types) {
                if (!old.types.contains(type)) {
                    out.push_back({.level = Level::Addition,
                                   .what = "added",
                                   .text = std::format("an overload of `{}` with the type `{}`", old.display, shown),
                                   .file = now->second.file});
                }
            }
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

namespace {

/** What a command prints: its first lines, indented. */
std::string first_errors(const std::vector<std::string>& command) {
    std::string errors;
    (void)process::run(command, {.on_output = [&](std::string_view chunk) {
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
    return first;
}

/** Runs a compile command with `-ast-dump=json` and reads the dump; the error is Clang's first lines. */
Result<Api> dump_api(const std::vector<std::string>& command, AstReader reader) {
    auto dump = command;
    dump.insert(dump.end() - 1, {"-Xclang", "-ast-dump=json"});
    auto run = process::run(dump, {.on_output = [&](std::string_view chunk) { reader.feed(chunk); }});
    if (!run) {
        return forward_error(run);
    }
    if (run->exit_code == 0) {
        return reader.finish();
    }
    // Run again for the errors alone (the dump drowned them).
    return fail("{}", first_errors(command));
}

/** @brief A module unit and what its declarations say. */
struct ModuleUnit {
    ModuleSource source;
    ninja_gen::ModuleInfo info;
    /** The package's own: its exports are the API. */
    bool own = false;
};

Result<ModuleUnit> read_unit(ModuleSource source, bool own) {
    return fs::read_file(source.file).transform([&](const std::string& text) {
        return ModuleUnit{.source = std::move(source), .info = ninja_gen::scan_modules(text), .own = own};
    });
}

/** The package's module units: `src/`'s, and `[lib] modules` whose features are on. */
Result<std::vector<ModuleUnit>> module_units(const Manifest& package, const std::vector<std::string>& features) {
    auto layout = scan_layout(package);
    if (!layout) {
        return forward_error(layout);
    }
    add_optional_module_units(*layout, package, features);
    std::vector<ModuleUnit> out;
    for (const auto& file : layout->module_units) {
        auto unit = read_unit({.file = file, .include_dir = package.root / "src"}, true);
        if (!unit) {
            return forward_error(unit);
        }
        out.push_back(std::move(*unit));
    }
    return out;
}

/** Compiles the package's module interface units, and what they import before them, and reads their exports. */
class ModuleReader {
public:
    ModuleReader(const Manifest& package, std::map<std::string, ModuleUnit> units, std::vector<std::string> args,
                 path work_dir)
        : package_(package), units_(std::move(units)), args_(std::move(args)), work_dir_(std::move(work_dir)) {}

    /** Compiles a module once, its imports first. Modules nobody here provides are left to Clang's own error. */
    Result<void> compile(const std::string& name) {
        const auto found = units_.find(name);
        if (found == units_.end() || !started_.insert(name).second) {
            return {};
        }
        const auto& unit = found->second;
        for (const auto& import : unit.info.imports) {
            if (auto imported = compile(import); !imported) {
                return imported;
            }
        }
        auto command = args_;
        command.insert(command.end(), {"-I", unit.source.include_dir.string()});
        for (const auto& [module, bmi] : bmis_) {
            command.push_back(std::format("-fmodule-file={}={}", module, bmi.string()));
        }
        command.insert(command.end(), {"-x", "c++-module"});
        auto file_name = name;
        std::ranges::replace(file_name, ':', '-');
        const auto bmi = work_dir_ / (file_name + ".pcm");
        auto precompile = command;
        precompile.insert(precompile.end(), {"--precompile", "-o", bmi.string(), unit.source.file.string()});
        auto run = process::run(precompile, {.on_output = [](std::string_view) {}});
        if (!run) {
            return forward_error(run);
        }
        if (run->exit_code != 0) {
            return fail("the module `{}` that `{}` v{} needs doesn't compile with `{}`:{}", name, package_.get().name,
                        package_.get().version, args_.front(), first_errors(precompile));
        }
        bmis_.emplace_back(name, bmi);
        if (!unit.own || !unit.info.interface) {
            return {};
        }
        command.insert(command.end(), {"-fsyntax-only", unit.source.file.string()});
        auto exported = dump_api(command, AstReader{package_.get().root, AstReader::Source::ModuleUnit});
        if (!exported) {
            return forward_error(exported);
        }
        api_.functions.merge(exported->functions);
        api_.types.merge(exported->types);
        api_.variables.merge(exported->variables);
        api_.enumerators.merge(exported->enumerators);
        api_.records.merge(exported->records);
        if (!name.contains(':')) {
            // Importers name it, so the module itself is API (a partition isn't: only its module sees it).
            api_.types.try_emplace(
                std::format("import {};", name),
                Entity{.kind = "module",
                       .detail = "",
                       .file = unit.source.file.lexically_relative(package_.get().root).generic_string(),
                       .shown_name = name});
        }
        return {};
    }

    Api take() { return std::move(api_); }

private:
    std::reference_wrapper<const Manifest> package_;
    std::map<std::string, ModuleUnit> units_;
    std::vector<std::string> args_;
    path work_dir_;
    std::set<std::string> started_;
    std::vector<std::pair<std::string, path>> bmis_;
    Api api_;
};

/** The API of the package's module interface units. */
Result<Api> module_apis(const Manifest& package, const std::vector<ModuleUnit>& own, const HeaderSetup& setup,
                        const std::vector<std::string>& args, const path& work_dir) {
    std::map<std::string, ModuleUnit> units;
    std::vector<std::string> wanted;
    for (const auto& unit : own) {
        if (unit.info.provides) {
            units.emplace(*unit.info.provides, unit);
            if (unit.info.interface) {
                wanted.push_back(*unit.info.provides);
            }
        }
    }
    for (const auto& source : setup.module_sources) {
        auto unit = read_unit(source, false);
        if (!unit) {
            return forward_error(unit);
        }
        if (unit->info.provides) {
            units.emplace(*unit->info.provides, std::move(*unit));
        }
    }
    if (auto made = fs::create_directories(work_dir); !made) {
        return forward_error(made);
    }
    ModuleReader reader{package, std::move(units), args, work_dir};
    for (const auto& name : wanted) {
        if (auto compiled = reader.compile(name); !compiled) {
            return forward_error(compiled);
        }
    }
    return reader.take();
}

} // namespace

std::vector<std::string> unmatched_excludes(const Manifest& package) {
    std::vector<std::string> out = package.metadata_cx.semver_check_exclude;
    const auto files = fs::list_files(package.root / "include", true);
    std::erase_if(out, [&](const std::string& glob) {
        return files && std::ranges::any_of(*files, [&](const path& f) {
                   return is_header(f) && fs::glob_match(glob, f.lexically_relative(package.root).generic_string());
               });
    });
    return out;
}

Result<Api> extract(const Manifest& package, const std::vector<std::string>& features, const HeaderSetup& setup,
                    const path& work_dir) {
    const auto include = package.root / "include";
    auto files = fs::list_files(include, true);
    if (!files) {
        return forward_error(files);
    }
    std::string tu;
    const auto excluded = [&](const path& f) {
        const auto relative = f.lexically_relative(package.root).generic_string();
        return std::ranges::any_of(setup.exclude,
                                   [&](const std::string& glob) { return fs::glob_match(glob, relative); });
    };
    for (const auto& f : *files) {
        if (is_header(f) && !excluded(f)) {
            tu += std::format("#include \"{}\"\n", f.generic_string());
        }
    }
    auto units = module_units(package, features);
    if (!units) {
        return forward_error(units);
    }
    if (tu.empty() && units->empty()) {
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
    // What the headers promise to need: a dependent may compile them with nothing newer.
    std::string standard = std::to_string(package.public_standard());
    if (!c && package.public_standard() == 26) {
        standard = "2c";
    }
    std::vector<std::string> args{setup.clang.string()};
    args.insert(args.end(), {std::format("-std={}{}", c ? "c" : "c++", standard), "-w", "-I", include.string(), "-I",
                             export_dir.string()});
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
    for (const auto& [name, bmi] : setup.std_modules) {
        args.push_back(std::format("-fmodule-file={}={}", name, bmi.string()));
    }
    Api api;
    if (!tu.empty()) {
        const auto tu_file = work_dir / (c ? "api.c" : "api.cpp");
        if (auto written = fs::write_if_changed(tu_file, tu); !written) {
            return forward_error(written);
        }
        auto command = args;
        command.insert(command.end(), {"-fsyntax-only", "-x", c ? "c" : "c++", tu_file.string()});
        auto headers = dump_api(command, AstReader{include});
        if (!headers) {
            return fail("the public headers of `{}` v{} don't compile on their own with `{}`:{}", package.name,
                        package.version, setup.clang.string(), headers.error().message());
        }
        api = std::move(*headers);
    }
    return units->empty() ? std::move(api)
                          : module_apis(package, *units, setup, args, work_dir / "modules").transform([&](Api modules) {
                                api.functions.merge(modules.functions);
                                api.types.merge(modules.types);
                                api.variables.merge(modules.variables);
                                api.enumerators.merge(modules.enumerators);
                                api.records.merge(modules.records);
                                return std::move(api);
                            });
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
