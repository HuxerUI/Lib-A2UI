#include "protocol.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <regex>
#include <stdexcept>
#include <utility>

#include "date_time.h"
#include "specification/identifier_ranges.h"
#include "specification/schemas.h"

namespace huxerui::a2ui::detail {
namespace {

std::optional<std::size_t> Index(std::string_view part) {
  if (part.empty() || (part.size() > 1 && part.front() == '0')) return {};
  std::size_t index = 0;
  const auto end = part.data() + part.size();
  const auto parsed = std::from_chars(part.data(), end, index);
  if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
  return index;
}

std::optional<Json> Write(const Json* current, std::span<const std::string> path, const Json& value, bool erase) {
  if (path.empty()) return value;
  const auto& token = path.front();
  const bool leaf = path.size() == 1;
  if (current && current->Elements()) {
    auto array = *current->Elements();
    const auto index = Index(token);
    if (!index || *index > array.size()) return {};
    if (*index == array.size()) {
      if (erase) return *current;
      auto next = Write(nullptr, path.subspan(1), value, false);
      if (!next) return {};
      array.push_back(std::move(*next));
    } else if (leaf && erase) {
      array.erase(array.begin() + static_cast<std::ptrdiff_t>(*index));
    } else {
      auto updated = Write(&array[*index], path.subspan(1), value, erase);
      if (!updated) return {};
      array[*index] = std::move(*updated);
    }
    return Json(std::move(array));
  }
  if (current && !current->IsNull() && !current->Members()) return {};
  auto object = current ? Members(*current) : Json::Object{};
  const auto found = object.find(token);
  if (erase && found == object.end()) return current ? *current : Json(std::move(object));
  if (leaf && erase) {
    object.erase(found);
  } else {
    auto next = Write(found == object.end() ? nullptr : &found->second, path.subspan(1), value, erase);
    if (!next) return {};
    object.insert_or_assign(token, std::move(*next));
  }
  return Json(std::move(object));
}

unsigned NextCodePoint(std::string_view& value) {
  const auto lead = static_cast<unsigned char>(value.front());
  value.remove_prefix(1);
  if (lead < 0x80) return lead;
  const int count = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
  auto code = static_cast<unsigned>(lead & (0x7f >> count));
  for (int i = 1; i < count; ++i) {
    if (value.empty()) return 0xffffffff;
    code = (code << 6) | (static_cast<unsigned char>(value.front()) & 0x3f);
    value.remove_prefix(1);
  }
  return code;
}

bool InRanges(unsigned code, std::span<const std::pair<unsigned, unsigned>> ranges) {
  const auto found = std::lower_bound(ranges.begin(), ranges.end(), code, [](auto range, unsigned value) {
    return range.second < value;
  });
  return found != ranges.end() && found->first <= code;
}

std::size_t TextLength(std::string_view text) {
  return std::ranges::count_if(text, [](unsigned char c) { return (c & 0xc0) != 0x80; });
}

bool MatchesType(const Json& value, std::string_view type) {
  if (type == "object") return value.Members();
  if (type == "array") return value.Elements();
  if (type == "string") return value.String();
  if (type == "boolean") return value.Boolean().has_value();
  if (type == "number") return value.Number().has_value();
  if (type == "integer") {
    if (value.SignedInteger() || value.UnsignedInteger()) return true;
    const auto number = value.Number();
    return number && std::trunc(*number) == *number;
  }
  return type == "null" && value.IsNull();
}

bool MatchesPattern(std::string_view text, std::string_view pattern) {
  if (pattern.find("XID_Start") != std::string_view::npos) return IsIdentifier(text);
  if (pattern == "^@([^@]|$)") return text.starts_with('@') && !text.starts_with("@@");
  try {
    const std::regex compiled(pattern.begin(), pattern.end());
    return std::regex_search(text.begin(), text.end(), compiled);
  } catch (const std::regex_error&) {
    return false;
  }
}

struct Reference {
  const Json* schema = nullptr;
  const Json* root = nullptr;
};

Reference Resolve(std::string_view reference, const Json& root) {
  const auto hash = reference.find('#');
  const auto file = reference.substr(0, hash);
  const Json* document = &root;
  if (file == "common_types.json" || file == "https://a2ui.org/specification/v1_0/common_types.json") {
    document = &CommonTypes();
  } else if (file == "catalog_definition.json" || file == "https://a2ui.org/specification/v1_0/catalog_definition.json") {
    document = &CatalogSchema();
  } else if (!file.empty() && file != String(Member(root, "$id"))) {
    return {};
  }
  if (hash == std::string_view::npos) return {document, document};
  const auto path = ParsePointer(reference.substr(hash + 1));
  return {path ? Lookup(*document, *path) : nullptr, document};
}

/// @brief Records which members and items were evaluated at the current instance location.
struct Evaluated {
  Names properties;
  std::set<std::size_t> items;

  /// @brief Incorporates annotations from a successful schema at the same instance location.
  /// @param other Annotations to merge into this instance.
  void Merge(Evaluated&& other) {
    properties.merge(other.properties);
    items.merge(other.items);
  }
};

struct Validation {
  Evaluated evaluated;
  std::optional<SchemaError> error;
};

Validation Reject(std::string_view path, std::string message) {
  return {{}, SchemaError{std::string(path), std::move(message)}};
}

std::string ChildPath(std::string_view path, std::string_view name) {
  return std::string(path) + FormatPointer({std::string(name)});
}

class Validator {
public:
  explicit Validator(bool resolved) : resolved_(resolved) {}

  Validation Check(const Json& value, const Json& schema, const Json& root, std::string_view path,
                   std::size_t depth = 0, Evaluated evaluated = {}) {
    if (++visits_ > 1000000 || depth > 256) return Reject(path, "Schema evaluation limit exceeded");
    if (const auto enabled = schema.Boolean()) {
      return *enabled ? Validation{std::move(evaluated), {}} : Reject(path, "Value is not allowed");
    }
    if (!schema.Members()) return Reject(path, "Invalid schema");
    if (const auto* ref = Member(schema, "$ref").String()) {
      auto result = CheckReference(value, root, path, depth, *ref);
      if (result.error) return result;
      evaluated.Merge(std::move(result.evaluated));
    }
    if (const auto* type = schema.Find("type")) {
      const bool matches = type->String() ? MatchesType(value, *type->String()) :
          std::ranges::any_of(Elements(*type), [&](const Json& entry) { return MatchesType(value, String(entry)); });
      if (!matches) return Reject(path, "Unexpected value type");
    }
    if (const auto* constant = schema.Find("const"); constant && value != *constant) {
      return Reject(path, "Value does not match schema constant");
    }
    if (const auto* choices = Member(schema, "enum").Elements();
        choices && std::ranges::find(*choices, value) == choices->end()) {
      return Reject(path, "Value is outside the allowed enumeration");
    }
    for (const auto& part : Elements(Member(schema, "allOf"))) {
      auto result = Check(value, part, root, path, depth + 1);
      if (result.error) return result;
      evaluated.Merge(std::move(result.evaluated));
    }
    for (const auto key : {"anyOf", "oneOf"}) {
      const auto* alternatives = Member(schema, key).Elements();
      if (!alternatives) continue;
      std::size_t successes = 0;
      std::optional<SchemaError> best_error;
      // Every successful alternative contributes annotations used by the unevaluated keywords.
      for (const auto& alternative : *alternatives) {
        auto result = Check(value, alternative, root, path, depth + 1);
        if (result.error) {
          if (!best_error || result.error->path.size() > best_error->path.size()) best_error = std::move(result.error);
        } else {
          ++successes;
          evaluated.Merge(std::move(result.evaluated));
        }
      }
      if (!successes) return best_error ? Validation{{}, std::move(best_error)} : Reject(path, "No matching schema");
      if (successes != 1 && std::string_view(key) == "oneOf") return Reject(path, "More than one schema matches");
    }
    if (const auto* negation = schema.Find("not"); negation && !Check(value, *negation, root, path, depth + 1).error) {
      return Reject(path, "Value matches a prohibited schema");
    }
    if (const auto* condition = schema.Find("if")) {
      auto condition_result = Check(value, *condition, root, path, depth + 1);
      const bool matches = !condition_result.error;
      if (matches) evaluated.Merge(std::move(condition_result.evaluated));
      if (const auto* branch = schema.Find(matches ? "then" : "else")) {
        auto result = Check(value, *branch, root, path, depth + 1);
        if (result.error) return result;
        evaluated.Merge(std::move(result.evaluated));
      }
    }
    if (const auto* object = value.Members()) {
      if (auto error = CheckObject(value, *object, schema, root, path, depth, evaluated)) return {{}, std::move(error)};
    } else if (const auto* array = value.Elements()) {
      if (auto error = CheckArray(*array, schema, root, path, depth, evaluated.items)) return {{}, std::move(error)};
    } else if (const auto* text = value.String()) {
      if (const auto* pattern = Member(schema, "pattern").String(); pattern && !MatchesPattern(*text, *pattern)) {
        return Reject(path, "String does not match the required pattern");
      }
      const auto format = String(Member(schema, "format"));
      if (format == "date" || format == "time" || format == "date-time") {
        const auto date = ParseDateTime(*text);
        if (!date || date->date.has_value() != (format != "time") || date->time.has_value() != (format != "date")) {
          return Reject(path, "String is not in the required date or time format");
        }
      } else if (format == "uri") {
        try {
          static_cast<void>(Uri(*text));
        } catch (const std::invalid_argument&) {
          return Reject(path, "String is not a valid absolute URI");
        }
      }
      if (!InRange(TextLength(*text), schema, "minLength", "maxLength")) {
        return Reject(path, "String length is outside the allowed range");
      }
    } else if (const auto number = value.Number()) {
      if (!InRange(*number, schema, "minimum", "maximum") ||
          (Member(schema, "exclusiveMinimum").Number() && *number <= *Member(schema, "exclusiveMinimum").Number()) ||
          (Member(schema, "exclusiveMaximum").Number() && *number >= *Member(schema, "exclusiveMaximum").Number())) {
        return Reject(path, "Number is outside the allowed range");
      }
      if (const auto divisor = Member(schema, "multipleOf").Number();
          divisor && (*divisor <= 0 || std::abs(*number / *divisor - std::round(*number / *divisor)) > 1e-10)) {
        return Reject(path, "Number is not a multiple of the required divisor");
      }
    }
    return {std::move(evaluated), {}};
  }

private:
  static bool InRange(double number, const Json& schema, std::string_view min, std::string_view max) {
    const auto minimum = Member(schema, min).Number();
    const auto maximum = Member(schema, max).Number();
    return (!minimum || number >= *minimum) && (!maximum || number <= *maximum);
  }

  Validation CheckReference(const Json& value, const Json& root, std::string_view path, std::size_t depth,
                            std::string_view reference) {
    if (reference == "https://json-schema.org/draft/2020-12/schema") {
      return value.Members() || value.Boolean() ? Validation{} : Reject(path, "Invalid schema definition");
    }
    if (reference == "catalog.json#/$defs/anyComponent") {
      Names names;
      for (const auto& [name, entry] : Members(value)) names.insert(name);
      return {{.properties = std::move(names)}, {}};
    }
    if (reference == "catalog.json#/$defs/anyFunction") {
      if (String(Member(value, "@call")).starts_with('@')) return Reject(path, "Unknown system function");
      if (const auto* args = value.Find("args"); args && !args->Members()) return Reject(path, "Expected an args object");
      return {{.properties = value.Find("args") ? Names{"args"} : Names{}}, {}};
    }
    if (resolved_ && reference.starts_with("common_types.json#/$defs/Dynamic")) {
      const auto name = reference.substr(std::string_view("common_types.json#/$defs/Dynamic").size());
      if (name == "Value") return {};
      if (name == "StringList" && value.Elements() &&
          std::ranges::all_of(*value.Elements(), [](const Json& item) { return item.String(); })) return {};
      if ((name == "String" && value.String()) || (name == "Number" && value.Number()) ||
          (name == "Boolean" && value.Boolean())) return {};
      return Reject(path, "Resolved argument has an unexpected type");
    }
    const auto target = Resolve(reference, root);
    if (!target.schema) return Reject(path, "Unknown schema reference");
    return Check(value, *target.schema, *target.root, path, depth + 1);
  }

  std::optional<SchemaError> CheckObject(const Json& value, const Json::Object& object, const Json& schema,
                                         const Json& root, std::string_view path, std::size_t depth, Evaluated& evaluated) {
    if (!InRange(object.size(), schema, "minProperties", "maxProperties")) {
      return SchemaError{std::string(path), "Object member count is outside the allowed range"};
    }
    for (const auto& required : Elements(Member(schema, "required"))) {
      if (!value.Find(String(required))) return SchemaError{ChildPath(path, String(required)), "Required member is missing"};
    }
    for (const auto& [key, member] : object) {
      const auto member_path = ChildPath(path, key);
      if (const auto* names = schema.Find("propertyNames")) {
        auto result = Check(Json(key), *names, root, member_path, depth + 1);
        if (result.error) return std::move(result.error);
      }
      const auto* property = Member(schema, "properties").Find(key);
      bool matched = property;
      if (property) {
        auto result = Check(member, *property, root, member_path, depth + 1);
        if (result.error) return std::move(result.error);
      }
      for (const auto& [pattern, rule] : Members(Member(schema, "patternProperties"))) {
        if (!MatchesPattern(key, pattern)) continue;
        matched = true;
        auto result = Check(member, rule, root, member_path, depth + 1);
        if (result.error) return std::move(result.error);
      }
      if (!matched) {
        if (const auto* additional = schema.Find("additionalProperties")) {
          auto result = Check(member, *additional, root, member_path, depth + 1);
          if (result.error) return std::move(result.error);
          matched = true;
        }
      }
      if (matched) evaluated.properties.insert(key);
    }
    for (const auto& [key, requirements] : Members(Member(schema, "dependentRequired"))) {
      if (!value.Find(key)) continue;
      for (const auto& requirement : Elements(requirements)) {
        if (!value.Find(String(requirement))) {
          return SchemaError{ChildPath(path, String(requirement)), "Dependent member is missing"};
        }
      }
    }
    for (const auto& [key, dependency] : Members(Member(schema, "dependentSchemas"))) {
      if (!value.Find(key)) continue;
      auto result = Check(value, dependency, root, path, depth + 1);
      if (result.error) return std::move(result.error);
      evaluated.Merge(std::move(result.evaluated));
    }
    if (const auto* unevaluated = schema.Find("unevaluatedProperties")) {
      for (const auto& [key, member] : object) {
        if (evaluated.properties.contains(key)) continue;
        auto result = Check(member, *unevaluated, root, ChildPath(path, key), depth + 1);
        if (result.error) return std::move(result.error);
        evaluated.properties.insert(key);
      }
    }
    return {};
  }

  std::optional<SchemaError> CheckArray(const Json::Array& array, const Json& schema, const Json& root,
                                        std::string_view path, std::size_t depth, std::set<std::size_t>& evaluated) {
    if (!InRange(array.size(), schema, "minItems", "maxItems")) {
      return SchemaError{std::string(path), "Array length is outside the allowed range"};
    }
    std::set<std::string> unique;
    std::size_t count = 0;
    const auto* contains = schema.Find("contains");
    const auto& prefix = Elements(Member(schema, "prefixItems"));
    for (std::size_t i = 0; i < array.size(); ++i) {
      const auto item_path = ChildPath(path, std::to_string(i));
      if (Member(schema, "uniqueItems").Boolean().value_or(false) && !unique.insert(array[i].ToJson()).second) {
        return SchemaError{item_path, "Array element is not unique"};
      }
      if (const auto* item = i < prefix.size() ? &prefix[i] : schema.Find("items")) {
        auto result = Check(array[i], *item, root, item_path, depth + 1);
        if (result.error) return std::move(result.error);
        evaluated.insert(i);
      }
      if (contains && !Check(array[i], *contains, root, item_path, depth + 1).error) {
        ++count;
        evaluated.insert(i);
      }
    }
    if (contains && (count < Member(schema, "minContains").UnsignedInteger().value_or(1) ||
                     count > Member(schema, "maxContains").UnsignedInteger().value_or(array.size()))) {
      return SchemaError{std::string(path), "Array does not contain the required elements"};
    }
    if (const auto* unevaluated = schema.Find("unevaluatedItems")) {
      for (std::size_t i = 0; i < array.size(); ++i) {
        if (evaluated.contains(i)) continue;
        auto result = Check(array[i], *unevaluated, root, ChildPath(path, std::to_string(i)), depth + 1);
        if (result.error) return std::move(result.error);
        evaluated.insert(i);
      }
    }
    return {};
  }

  bool resolved_;
  std::size_t visits_ = 0;
};

void CollectSlots(const Json& value, const Json& schema, const Json& root, Path& path, std::size_t depth,
                  std::vector<std::pair<Path, bool>>& out) {
  if (depth > 128) return;
  if (const auto* ref = Member(schema, "$ref").String()) {
    const auto target = Resolve(*ref, root);
    if (target.schema && target.root == &CommonTypes()) {
      if (target.schema == CommonTypes().Find("$defs")->Find("ChildList")) {
        out.emplace_back(path, true);
        return;
      }
      if (target.schema == CommonTypes().Find("$defs")->Find("Child") ||
          target.schema == CommonTypes().Find("$defs")->Find("ComponentId")) {
        out.emplace_back(path, false);
        return;
      }
    }
    if (target.schema) CollectSlots(value, *target.schema, *target.root, path, depth + 1, out);
  }
  for (const auto key : {"allOf", "anyOf", "oneOf"}) {
    for (const auto& part : Elements(Member(schema, key))) {
      if (std::string_view(key) == "allOf" || !Validate(value, part, root)) {
        CollectSlots(value, part, root, path, depth + 1, out);
      }
    }
  }
  for (const auto& [name, dependency] : Members(Member(schema, "dependentSchemas"))) {
    if (value.Find(name)) CollectSlots(value, dependency, root, path, depth + 1, out);
  }
  for (const auto& [name, child] : Members(Member(schema, "properties"))) {
    if (const auto* field = value.Find(name)) {
      path.push_back(name);
      CollectSlots(*field, child, root, path, depth + 1, out);
      path.pop_back();
    }
  }
  if (const auto* item = schema.Find("items")) {
    const auto& array = Elements(value);
    for (std::size_t i = 0; i < array.size(); ++i) {
      path.push_back(std::to_string(i));
      CollectSlots(array[i], *item, root, path, depth + 1, out);
      path.pop_back();
    }
  }
}

const Json* FindPropertySchema(const Json& value, const Json& schema, const Json& root,
                               std::span<const std::string> path, std::size_t depth) {
  if (depth > 128) return nullptr;
  if (path.empty()) return &schema;
  if (const auto* child = Member(schema, "properties").Find(path.front())) {
    if (const auto* found = FindPropertySchema(Member(value, path.front()), *child, root, path.subspan(1), depth + 1)) {
      return found;
    }
  }
  if (const auto index = Index(path.front()); index && *index < Elements(value).size()) {
    if (const auto* item = schema.Find("items")) {
      if (const auto* found = FindPropertySchema(Elements(value)[*index], *item, root, path.subspan(1), depth + 1)) {
        return found;
      }
    }
  }
  for (const auto key : {"allOf", "anyOf", "oneOf"}) {
    for (const auto& part : Elements(Member(schema, key))) {
      if (const auto* found = FindPropertySchema(value, part, root, path, depth + 1)) return found;
    }
  }
  for (const auto& [name, dependency] : Members(Member(schema, "dependentSchemas"))) {
    if (!value.Find(name)) continue;
    if (const auto* found = FindPropertySchema(value, dependency, root, path, depth + 1)) return found;
  }
  if (const auto* reference = Member(schema, "$ref").String()) {
    const auto target = Resolve(*reference, root);
    if (target.schema) return FindPropertySchema(value, *target.schema, *target.root, path, depth + 1);
  }
  return nullptr;
}

} // namespace

const Json& Member(const Json& object, std::string_view key) {
  static const Json missing;
  const auto* value = object.Find(key);
  return value ? *value : missing;
}

std::string_view String(const Json& value) {
  const auto* text = value.String();
  return text ? std::string_view(*text) : std::string_view{};
}

const Json::Array& Elements(const Json& value) {
  static const Json::Array empty;
  const auto* elements = value.Elements();
  return elements ? *elements : empty;
}

const Json::Object& Members(const Json& value) {
  static const Json::Object empty;
  const auto* members = value.Members();
  return members ? *members : empty;
}

std::optional<Path> ParsePointer(std::string_view pointer, bool allow_relative) {
  Path path;
  if (pointer.empty()) return path;
  if (pointer.starts_with('/')) {
    pointer.remove_prefix(1);
  } else if (!allow_relative) {
    return {};
  }
  for (;;) {
    const auto slash = pointer.find('/');
    const auto part = pointer.substr(0, slash);
    std::string decoded;
    for (std::size_t i = 0; i < part.size(); ++i) {
      if (part[i] != '~') {
        decoded += part[i];
      } else {
        if (++i == part.size() || (part[i] != '0' && part[i] != '1')) return {};
        decoded += part[i] == '0' ? '~' : '/';
      }
    }
    path.push_back(std::move(decoded));
    if (slash == std::string_view::npos) return path;
    pointer.remove_prefix(slash + 1);
  }
}

std::string FormatPointer(const Path& path) {
  std::string pointer;
  for (const auto& token : path) {
    pointer += '/';
    for (const auto c : token) {
      if (c == '~') pointer += "~0";
      else if (c == '/') pointer += "~1";
      else pointer += c;
    }
  }
  return pointer;
}

const Json* Lookup(const Json& root, const Path& path) {
  const auto* value = &root;
  for (const auto& token : path) {
    if (const auto* array = value->Elements()) {
      const auto index = Index(token);
      value = index && *index < array->size() ? &(*array)[*index] : nullptr;
    } else {
      value = value->Find(token);
    }
    if (!value) return nullptr;
  }
  return value;
}

std::optional<Json> WriteValue(const Json& root, const Path& path, const Json& value, bool erase_null) {
  return Write(&root, path, value, erase_null && value.IsNull());
}

bool IsIdentifier(std::string_view text) {
  if (text.empty() || !InRanges(NextCodePoint(text), identifier_start)) return false;
  while (!text.empty()) {
    if (!InRanges(NextCodePoint(text), identifier_continue)) return false;
  }
  return true;
}

bool CoerceBoolean(const Json& value) {
  if (const auto flag = value.Boolean()) return *flag;
  if (const auto flag = Member(value, "valid").Boolean()) return *flag;
  if (const auto number = value.Number()) return *number != 0;
  auto text = String(value);
  return text.size() == 4 && (text[0] == 't' || text[0] == 'T') && (text[1] == 'r' || text[1] == 'R') &&
      (text[2] == 'u' || text[2] == 'U') && (text[3] == 'e' || text[3] == 'E');
}

std::string DisplayText(const Json& value) {
  if (const auto* text = value.String()) return *text;
  return value.IsNull() ? std::string{} : value.ToJson();
}

const Json& CommonTypes() {
  static const Json document = Json::Parse(common_types_json);
  return document;
}

const Json& AgentSchema() {
  static const Json document = Json::Parse(agent_to_renderer_json);
  return document;
}

const Json& BasicSchema() {
  static const Json document = Json::Parse(basic_catalog_json);
  return document;
}

const Json& CatalogSchema() {
  static const Json document = Json::Parse(catalog_definition_json);
  return document;
}

std::optional<SchemaError> Validate(const Json& value, const Json& schema, const Json& root,
                                    const Json* common, bool resolved) {
  Validator validator(resolved);
  Evaluated evaluated;
  if (common) {
    auto result = validator.Check(value, *common, CommonTypes(), "");
    if (result.error) return result.error;
    evaluated = std::move(result.evaluated);
  }
  auto result = validator.Check(value, schema, root, "", 0, std::move(evaluated));
  if (!result.error && common) {
    for (const auto& [name, member] : Members(value)) {
      if (!result.evaluated.properties.contains(name)) return SchemaError{ChildPath("", name), "Unknown component property"};
    }
  }
  return result.error;
}

std::vector<std::pair<Path, bool>> ChildSlots(const Json& value, const Json& schema, const Json& root) {
  std::vector<std::pair<Path, bool>> slots;
  Path path;
  CollectSlots(value, schema, root, path, 0, slots);
  std::ranges::sort(slots);
  slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
  return slots;
}

const Json* PropertySchema(const Json& instance, const Json& schema, const Json& root, const Path& path) {
  return FindPropertySchema(instance, schema, root, path, 0);
}

} // namespace huxerui::a2ui::detail
