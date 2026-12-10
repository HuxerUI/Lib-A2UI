#include "protocol.h"

#include <utility>

namespace huxerui::a2ui {
namespace {

CatalogBuildResult InvalidCatalog(std::string path, std::string message) {
  return {{}, {{.code = "INVALID_CATALOG", .message = std::move(message), .path = std::move(path)}}};
}

std::optional<std::string> InvalidReference(const JsonValue& schema, std::string_view id, std::size_t depth = 0) {
  if (depth > 128) return "Catalog definition is too deep";
  if (detail::Member(schema, "$dynamicRef").String()) return "Dynamic schema references are unsupported in catalogs";
  if (const auto* reference = detail::Member(schema, "$ref").String()) {
    const auto hash = reference->find('#');
    const auto target = std::string_view(*reference).substr(0, hash);
    if (!target.empty() && target != id && target != "common_types.json" &&
        target != "https://a2ui.org/specification/v1_0/common_types.json") {
      return "Catalog references must resolve locally";
    }
    if (hash != std::string::npos && !detail::ParsePointer(std::string_view(*reference).substr(hash + 1))) {
      return "Catalog reference fragments must be JSON Pointers";
    }
  }
  for (const auto& [key, member] : detail::Members(schema)) {
    if (key == "metadata" || key == "default" || key == "const" || key == "enum" || key == "examples") continue;
    if (auto error = InvalidReference(member, id, depth + 1)) return error;
  }
  for (const auto& member : detail::Elements(schema)) {
    if (auto error = InvalidReference(member, id, depth + 1)) return error;
  }
  return {};
}

} // namespace

Catalog::Catalog(std::shared_ptr<const detail::CatalogData> data) : data_(std::move(data)) {}

CatalogBuildResult Catalog::Create(JsonValue definition, CatalogImplementations implementations) {
  const auto& schema = detail::CatalogSchema();
  if (const auto error = detail::Validate(definition, schema, schema)) {
    return InvalidCatalog(error->path, error->message);
  }
  const auto id = std::string(detail::String(detail::Member(definition, "catalogId")));
  if (id.empty()) return InvalidCatalog("/catalogId", "Catalog ID must not be empty");
  if (detail::String(detail::Member(definition, "protocolVersion")) != "1.0") {
    return InvalidCatalog("/protocolVersion", "Expected catalog protocolVersion 1.0");
  }
  if (const auto error = InvalidReference(definition, detail::String(detail::Member(definition, "$id")))) {
    return InvalidCatalog("", *error);
  }
  const auto& components = detail::Member(definition, "components");
  for (const auto& [name, component] : detail::Members(components)) {
    if (!detail::IsIdentifier(name)) return InvalidCatalog("/components", "Invalid component name");
    const auto factory = implementations.components.find(name);
    if (factory == implementations.components.end() || !factory->second) {
      return InvalidCatalog(detail::FormatPointer({"components", name}), "Component has no local factory");
    }
    for (const auto key : {"allowedParents", "allowedChildren"}) {
      for (const auto& type : detail::Elements(detail::Member(component, key))) {
        if (!detail::IsIdentifier(detail::String(type))) {
          return InvalidCatalog(detail::FormatPointer({"components", name, key}), "Invalid allowed component type");
        }
      }
    }
  }
  for (const auto& [name, factory] : implementations.components) {
    if (!components.Find(name)) return InvalidCatalog("/components", "Factory has no component definition");
  }
  const auto& functions = detail::Member(definition, "functions");
  for (const auto& [name, function] : detail::Members(functions)) {
    const auto& properties = detail::Member(function, "properties");
    if (!detail::IsIdentifier(name) || detail::String(detail::Member(detail::Member(properties, "@call"), "const")) != name) {
      return InvalidCatalog(detail::FormatPointer({"functions", name}), "Function name and @call must match");
    }
  }
  for (const auto& [name, handler] : implementations.functions) {
    if (!functions.Find(name) || !handler) {
      return InvalidCatalog("/functions", "Handler needs a matching function definition");
    }
  }
  return {Catalog(std::make_shared<detail::CatalogData>(
      detail::CatalogData{id, std::move(definition), std::move(implementations)})), {}};
}

std::string_view Catalog::Id() const noexcept {
  return data_->id;
}

JsonValue Catalog::Definition() const {
  return data_->definition;
}

} // namespace huxerui::a2ui
