#pragma once

#include "protocol.h"

namespace huxerui::a2ui::detail {

/// @brief Builds the component factory table for the official Basic Catalog.
/// @param services Shared host callbacks retained by the factories that need them.
/// @return Factories indexed by A2UI component name.
std::map<std::string, ComponentFactory, std::less<>> BasicComponents(
    std::shared_ptr<const BasicCatalogServices> services);

/// @brief Builds the host-backed and local Basic Catalog function handlers.
/// @param services Shared host callbacks and locale used by the handlers.
/// @return Handlers indexed by A2UI function name.
std::map<std::string, FunctionHandler, std::less<>> BasicFunctions(
    std::shared_ptr<const BasicCatalogServices> services);

} // namespace huxerui::a2ui::detail
