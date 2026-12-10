#pragma once

#include <huxerui/a2ui.h>

#include <set>

namespace huxerui::a2ui::detail {

using Json = JsonValue;
using Path = std::vector<std::string>;
using Names = std::set<std::string, std::less<>>;

struct CatalogData {
  std::string id;
  Json definition;
  CatalogImplementations implementations;
};

struct SchemaError {
  std::string path;
  std::string message;
};

const Json& Member(const Json& object, std::string_view key);

std::string_view String(const Json& value);

const Json::Array& Elements(const Json& value);

const Json::Object& Members(const Json& value);

/// @brief Decodes the tokens of a JSON Pointer.
/// @param pointer Pointer text. The empty string selects the root. "/" selects a member with an empty name.
/// @param allow_relative Whether to also accept nonempty pointers without a leading slash.
/// @return Decoded tokens, or no value for invalid syntax.
std::optional<Path> ParsePointer(std::string_view pointer, bool allow_relative = false);

/// @brief Serializes path tokens as an absolute JSON Pointer.
/// @param path Decoded tokens in traversal order.
/// @return An escaped pointer, or the empty string for the root.
std::string FormatPointer(const Path& path);

/// @brief Traverses object members and array indices.
/// @param root Value to start at.
/// @param path Decoded tokens relative to the root.
/// @return A borrowed value, or nullptr if traversal fails.
const Json* Lookup(const Json& root, const Path& path);

/// @brief Builds an updated model while sharing values outside the modified path.
/// @param root Current model.
/// @param path Decoded path to the value. An empty path replaces the root.
/// @param value Replacement value.
/// @param erase_null Whether a null replacement deletes a non-root member or array element.
/// @return The updated model, or no value if traversal encounters an incompatible value or array index.
std::optional<Json> WriteValue(const Json& root, const Path& path, const Json& value, bool erase_null);

/// @brief Checks the Unicode identifier rules used by A2UI catalog entities.
/// @param text UTF-8 identifier.
/// @return True if the text is an allowed identifier.
bool IsIdentifier(std::string_view text);

/// @brief Converts a resolved DynamicBoolean value using A2UI coercion rules.
/// @param value Value after binding or function evaluation.
/// @return The coerced flag, including the valid member of a validation result when present.
bool CoerceBoolean(const Json& value);

std::string DisplayText(const Json& value);

const Json& CommonTypes();

const Json& AgentSchema();

const Json& BasicSchema();

const Json& CatalogSchema();

/// @brief Checks a value against an embedded protocol or catalog schema.
/// @param value Instance to validate.
/// @param schema Schema at the entry point for this value.
/// @param root Document used to resolve local schema references.
/// @param common Optional common component schema. Its evaluated fields count toward the catalog validation.
/// @param resolved Whether dynamic types should accept already evaluated values.
/// @return A validation error with an instance path, or no value on success.
std::optional<SchemaError> Validate(const Json& value, const Json& schema, const Json& root,
                                    const Json* common = nullptr, bool resolved = false);

/// @brief Collects the child references declared by a component schema for an installed instance.
/// @param value Component definition sent by the Agent.
/// @param schema Catalog schema for this component type.
/// @param root Catalog document used to resolve local references.
/// @return Unique slot paths with a flag indicating whether each slot is a child list.
std::vector<std::pair<Path, bool>> ChildSlots(const Json& value, const Json& schema, const Json& root);

/// @brief Finds the schema used for a property of a component instance.
/// @param instance Component definition sent by the Agent.
/// @param schema Catalog schema for its component type.
/// @param root Catalog document used to resolve local references.
/// @param path Decoded path to the property.
/// @return A borrowed schema, or nullptr if the property schema is unavailable.
const Json* PropertySchema(const Json& instance, const Json& schema, const Json& root, const Path& path);

} // namespace huxerui::a2ui::detail
