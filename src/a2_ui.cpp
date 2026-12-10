#include "session.h"

#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <utility>

namespace huxerui::a2ui::detail {
namespace {

ReceiveResult Accepted() {
  return {.accepted = true, .diagnostics = {}};
}

Diagnostic Failure(std::string code, std::string message, std::string_view surface_id = {},
                   std::optional<std::string> path = {}) {
  Diagnostic result{.code = std::move(code), .message = std::move(message), .path = std::move(path)};
  if (!surface_id.empty()) result.surface_id = std::string(surface_id);
  return result;
}

const Json& CommonComponent() {
  return Member(Member(CommonTypes(), "$defs"), "ComponentCommon");
}

bool Accepts(const Json& rules, std::string_view key, std::string_view type) {
  const auto* allowed = Member(rules, key).Elements();
  return !allowed || std::ranges::any_of(*allowed, [&](const Json& entry) { return String(entry) == type; });
}

std::string CatalogId(const Json& component, const Surface& surface) {
  if (const auto* value = Member(component, "@catalogId").String()) return *value;
  return surface.catalog_id.value_or("");
}

std::optional<Diagnostic> InstallComponents(SessionState& session, Surface& surface, const Json& updates,
                                            const Names& allowed, std::string_view message_type) {
  Names updated;
  const auto& array = Elements(updates);
  if (array.size() > session.options.limits.maximum_components_per_surface) {
    return Failure("INTEGRITY_ERROR", "Component limit exceeded", surface.id);
  }
  for (std::size_t i = 0; i < array.size(); ++i) {
    const auto& value = array[i];
    const auto id = std::string(String(Member(value, "id")));
    const auto type = std::string(String(Member(value, "component")));
    const auto prefix = "/" + std::string(message_type) + "/components/" + std::to_string(i);
    if (!IsIdentifier(id)) return Failure("VALIDATION_FAILED", "Invalid component ID", surface.id, prefix + "/id");
    if (!updated.insert(id).second) return Failure("INTEGRITY_ERROR", "Duplicate component ID", surface.id);
    const auto catalog_id = CatalogId(value, surface);
    const auto catalog = session.catalogs.find(catalog_id);
    if (!allowed.contains(catalog_id) || catalog == session.catalogs.end()) {
      return Failure("VALIDATION_FAILED", "Component catalog was not negotiated", surface.id, prefix);
    }
    const auto* schema = Member(catalog->second.first->definition, "components").Find(type);
    if (!schema) return Failure("VALIDATION_FAILED", "Unknown catalog component", surface.id, prefix + "/component");
    if (const auto error = Validate(value, *schema, catalog->second.first->definition, &CommonComponent())) {
      return Failure("VALIDATION_FAILED", error->message, surface.id, prefix + error->path);
    }
    auto child_slots = ChildSlots(value, *schema, catalog->second.first->definition);
    for (const auto& [path, list] : child_slots) {
      const auto* slot = Lookup(value, path);
      if (list && slot && slot->Elements()) {
        const auto& children = *slot->Elements();
        if (children.size() > session.options.limits.maximum_children_per_list) {
          return Failure("INTEGRITY_ERROR", "Child count limit exceeded", surface.id);
        }
        Names seen;
        for (const auto& child : children) {
          if (!IsIdentifier(String(child)) || !seen.emplace(String(child)).second) {
            return Failure("VALIDATION_FAILED", "Invalid or duplicate child ID", surface.id, prefix + FormatPointer(path));
          }
        }
      } else if (slot) {
        const auto& child = list ? Member(*slot, "componentId") : *slot;
        if (!IsIdentifier(String(child)) || (list && !ParsePointer(String(Member(*slot, "path")), true))) {
          return Failure("VALIDATION_FAILED", "Invalid child reference", surface.id, prefix + FormatPointer(path));
        }
      }
    }
    const auto previous = surface.components.find(id);
    if (previous != surface.components.end() && previous->second->value == value &&
        previous->second->catalog == catalog->second.first && previous->second->allowed_catalogs == allowed) continue;
    surface.components.insert_or_assign(
        id, std::make_shared<const ComponentDefinition>(ComponentDefinition{
                type, catalog->second.first, value, allowed, std::move(child_slots)}));
  }
  if (surface.components.size() > session.options.limits.maximum_components_per_surface) {
    return Failure("INTEGRITY_ERROR", "Component limit exceeded", surface.id);
  }
  return {};
}

class GraphValidator {
public:
  GraphValidator(const Surface& surface, std::size_t maximum_depth) : surface_(surface), maximum_depth_(maximum_depth) {}

  std::optional<Diagnostic> Check() {
    const auto root = surface_.components.find("root");
    if (root != surface_.components.end() && !Accepts(root->second->Schema(), "allowedParents", "Surface")) {
      return Failure("UNALLOWED_PARENT", "Component cannot be the surface root", surface_.id, "/components/root");
    }
    for (const auto& [id, component] : surface_.components) {
      if (auto error = Visit(id, *component, 1)) return error;
    }
    return {};
  }

private:
  std::optional<Diagnostic> Visit(const std::string& id, const ComponentDefinition& parent, std::size_t depth) {
    if (depth > maximum_depth_) return Failure("INTEGRITY_ERROR", "Component depth limit exceeded", surface_.id);
    const auto [entry, inserted] = heights_.try_emplace(id, 0);
    if (!inserted) {
      if (!entry->second) return Failure("INTEGRITY_ERROR", "Component graph contains a cycle", surface_.id);
      if (depth + entry->second - 1 > maximum_depth_) {
        return Failure("INTEGRITY_ERROR", "Component depth limit exceeded", surface_.id);
      }
      return {};
    }
    std::size_t height = 1;
    for (const auto& [path, list] : parent.child_slots) {
      const auto& value = *Lookup(parent.value, path);
      const auto visit_child = [&](const Json& child) -> std::optional<Diagnostic> {
        const auto found = surface_.components.find(String(child));
        if (found == surface_.components.end()) return {};
        const auto location = FormatPointer({"components", id}) + FormatPointer(path);
        if (!Accepts(parent.Schema(), "allowedChildren", found->second->type)) {
          return Failure("UNALLOWED_CHILD", "Component cannot contain this child type", surface_.id, location);
        }
        if (!Accepts(found->second->Schema(), "allowedParents", parent.type)) {
          return Failure("UNALLOWED_PARENT", "Child cannot be placed under this parent type", surface_.id, location);
        }
        if (auto error = Visit(found->first, *found->second, depth + 1)) return error;
        height = std::max(height, heights_.at(found->first) + 1);
        return {};
      };
      if (list && value.Elements()) {
        for (const auto& child : *value.Elements()) {
          if (auto error = visit_child(child)) return error;
        }
      } else if (auto error = visit_child(list ? Member(value, "componentId") : value)) {
        return error;
      }
    }
    entry->second = height;
    return {};
  }

  const Surface& surface_;
  std::size_t maximum_depth_;
  // Zero marks a node on the active visit path. A positive value caches its subtree height.
  std::map<std::string, std::size_t, std::less<>> heights_;
};

bool ReplacesCollection(const Json& model, Path path, const Json& replacement) {
  if (path.empty() || replacement.Elements()) return true;
  const auto* previous = Lookup(model, path);
  if (previous && (previous->Elements() || previous->Members())) return true;
  path.pop_back();
  const auto* parent = Lookup(model, path);
  return parent && parent->Elements();
}

} // namespace

const Json& ComponentDefinition::Schema() const {
  return Member(Member(catalog->definition, "components"), type);
}

SessionState::SessionState(TaskScope scope, RendererOptions configuration)
    : owner(std::move(scope)), options(std::move(configuration)) {
  const auto& limits = options.limits;
  if (!limits.maximum_message_bytes || !limits.maximum_json_depth || limits.maximum_json_depth > 256 ||
      !limits.maximum_surfaces || !limits.maximum_components_per_surface || !limits.maximum_children_per_list ||
      !limits.maximum_component_depth || limits.maximum_component_depth > 256 || !limits.maximum_pending_calls ||
      !limits.maximum_model_bytes || limits.function_timeout <= std::chrono::milliseconds::zero()) {
    throw std::invalid_argument("Invalid A2UI renderer limits");
  }
  for (const auto& registration : options.catalogs) {
    const auto& data = registration.catalog.data_;
    if (!data || !catalogs.emplace(data->id, std::pair(data, registration.advertise_inline)).second) {
      throw std::invalid_argument("Invalid or duplicate A2UI catalog registration");
    }
  }
  options.catalogs.clear();
}

ReceiveResult SessionState::Receive(const Json& envelope, const Names& allowed) {
  const auto reject = [&](Diagnostic diagnostic) {
    WireError(diagnostic);
    return ReceiveResult{false, {std::move(diagnostic)}};
  };
  if (closed) return reject(Failure("SESSION_CLOSED", "Renderer session is closed"));
  if (String(Member(envelope, "version")) != "1.0") {
    return reject(Failure("UNSUPPORTED_VERSION", "Expected A2UI version 1.0"));
  }
  const Json* payload = nullptr;
  std::string_view kind;
  if (envelope.Members() && envelope.Members()->size() == 2) {
    for (const auto& [key, value] : *envelope.Members()) {
      if (key != "version") {
        kind = key;
        payload = &value;
      }
    }
  }
  if (!payload) return reject(Failure("INVALID_MESSAGE", "Expected one A2UI message in the envelope"));
  const auto surface_id = String(Member(*payload, "surfaceId"));
  const auto call_id = String(Member(*payload, "functionCallId"));
  const char* schema_name = nullptr;
  if (kind == "createSurface") schema_name = "CreateSurfaceMessage";
  else if (kind == "updateComponents") schema_name = "UpdateComponentsMessage";
  else if (kind == "updateDataModel") schema_name = "UpdateDataModelMessage";
  else if (kind == "deleteSurface") schema_name = "DeleteSurfaceMessage";
  else if (kind == "callRendererFunction") schema_name = "CallRendererFunctionMessage";
  else if (kind == "agentFunctionResponse") schema_name = "AgentFunctionResponseMessage";
  if (!schema_name) return reject(Failure("INVALID_MESSAGE", "Unknown agent message", surface_id));
  if (const auto error = Validate(envelope, Member(Member(AgentSchema(), "$defs"), schema_name), AgentSchema())) {
    auto diagnostic = Failure("VALIDATION_FAILED", error->message, surface_id, error->path);
    if (kind == "callRendererFunction" && !call_id.empty()) {
      diagnostic.code = "INVALID_FUNCTION_CALL";
      diagnostic.surface_id.reset();
      diagnostic.function_call_id = std::string(call_id);
    }
    return reject(std::move(diagnostic));
  }
  if (kind == "callRendererFunction") {
    BeginRendererCall(*payload, allowed);
    return Accepted();
  }
  if (kind == "agentFunctionResponse") {
    const auto* value = payload->Find("value");
    const auto& error = Member(*payload, "error");
    CompleteAgentCall(call_id, value ? FunctionResult(*value) : FunctionResult(FunctionError{
        std::string(String(Member(error, "code"))), std::string(String(Member(error, "message")))}));
    return Accepted();
  }
  if (surface_id.empty()) return reject(Failure("INVALID_MESSAGE", "Surface ID must not be empty"));
  const auto found = surfaces.find(surface_id);
  if (kind == "createSurface") {
    if (found != surfaces.end()) return reject(Failure("INTEGRITY_ERROR", "Surface already exists", surface_id));
    if (surfaces.size() >= options.limits.maximum_surfaces) {
      return reject(Failure("INTEGRITY_ERROR", "Surface limit exceeded", surface_id));
    }
    auto surface = std::make_shared<Surface>();
    surface->id = surface_id;
    if (const auto* catalog = Member(*payload, "catalogId").String()) {
      if (!allowed.contains(*catalog)) {
        return reject(Failure("VALIDATION_FAILED", "Surface catalog was not negotiated", surface_id,
                              "/createSurface/catalogId"));
      }
      surface->catalog_id = *catalog;
    }
    surface->send_model = Member(*payload, "sendDataModel").Boolean().value_or(false);
    surface->metadata = Member(*payload, "metadata");
    if (const auto* model = payload->Find("dataModel")) surface->model = *model;
    if (surface->model.ToJson().size() > options.limits.maximum_model_bytes) {
      return reject(Failure("INTEGRITY_ERROR", "Data model size limit exceeded", surface_id));
    }
    if (auto error = InstallComponents(*this, *surface, Member(*payload, "components"), allowed, kind)) {
      return reject(std::move(*error));
    }
    if (auto error = GraphValidator(*surface, options.limits.maximum_component_depth).Check()) {
      return reject(std::move(*error));
    }
    surface->generation = ++generation;
    surfaces.emplace(surface->id, surface);
    surface_directory += std::uint64_t{1};
  } else {
    if (found == surfaces.end()) return reject(Failure("INTEGRITY_ERROR", "Surface does not exist", surface_id));
    if (kind == "deleteSurface") {
      const auto retired = found->second;
      surfaces.erase(found);
      retired->revision->Notify();
      surface_directory += std::uint64_t{1};
      Retire(retired->generation);
    } else {
      auto surface = std::make_shared<Surface>(*found->second);
      const bool was_ready = surface->components.contains("root");
      if (kind == "updateComponents") {
        if (auto error = InstallComponents(*this, *surface, Member(*payload, "components"), allowed, kind)) {
          return reject(std::move(*error));
        }
        if (auto error = GraphValidator(*surface, options.limits.maximum_component_depth).Check()) {
          return reject(std::move(*error));
        }
      } else {
        const auto pointer = String(Member(*payload, "path"));
        const auto path = pointer == "/" ? std::optional<Path>(Path{}) : ParsePointer(pointer);
        const auto& value = Member(*payload, "value");
        auto model = path && path->size() <= options.limits.maximum_json_depth ?
            WriteValue(surface->model, *path, value, true) : std::optional<Json>{};
        if (!model) {
          return reject(Failure("VALIDATION_FAILED", "Data model pointer cannot be written", surface_id,
                                "/updateDataModel/path"));
        }
        if (path->empty() && value.IsNull()) *model = Json(Json::Object{});
        if (surface->send_model && !model->Members()) {
          return reject(Failure("VALIDATION_FAILED", "A synchronized data model must be an object", surface_id,
                                "/updateDataModel/value"));
        }
        if (model->ToJson().size() > options.limits.maximum_model_bytes) {
          return reject(Failure("INTEGRITY_ERROR", "Data model size limit exceeded", surface_id));
        }
        if (*model == surface->model) return Accepted();
        if (ReplacesCollection(surface->model, *path, value)) ++surface->template_revision;
        surface->model = std::move(*model);
        ++surface->agent_model_revision;
      }
      found->second = surface;
      surface->revision->Notify();
      if (!was_ready && surface->components.contains("root")) surface_directory += std::uint64_t{1};
    }
  }
  return Accepted();
}

std::optional<Json> SessionState::Metadata(std::span<const std::string_view> ids) const {
  Json::Object models;
  for (const auto id : ids) {
    const auto surface = FindSurface(id);
    if (surface && surface->send_model) models.emplace(surface->id, surface->model);
  }
  if (models.empty()) return {};
  return Json(Json::Object{{"version", Json("1.0")}, {"surfaces", Json(std::move(models))}});
}

bool SessionState::Send(Json envelope, std::string_view surface_id) {
  if (closed || !options.send_message) return false;
  try {
    const auto send = options.send_message;
    return send({std::move(envelope), Metadata(std::span(&surface_id, 1))});
  } catch (...) {
    return false;
  }
}

void SessionState::Report(Diagnostic diagnostic) {
  WireError(diagnostic);
  if (!options.on_diagnostic) return;
  try {
    const auto callback = options.on_diagnostic;
    callback(std::move(diagnostic));
  } catch (...) {
    // Diagnostics cannot interrupt a committed update or coroutine completion.
  }
}

void SessionState::WireError(const Diagnostic& diagnostic) {
  if (!diagnostic.surface_id && !diagnostic.function_call_id) return;
  // The envelope uses one correlation identifier. The surface still selects any model metadata.
  Json::Object error{{"code", Json(diagnostic.code)}, {"message", Json(diagnostic.message)}};
  if (diagnostic.function_call_id) error.emplace("functionCallId", Json(*diagnostic.function_call_id));
  else if (diagnostic.surface_id) error.emplace("surfaceId", Json(*diagnostic.surface_id));
  if (diagnostic.path) error.emplace("path", Json(*diagnostic.path));
  Send(Json(Json::Object{{"version", Json("1.0")}, {"error", Json(std::move(error))}}),
       diagnostic.surface_id.value_or(""));
}

void SessionState::Close() {
  if (closed) return;
  closed = true;
  for (const auto& [id, surface] : surfaces) surface->revision->Notify();
  surfaces.clear();
  for (auto& [id, call] : agent_calls) {
    call.timeout.Cancel();
    call.completion.Complete(FunctionError{"SESSION_CLOSED", "Renderer session is closed"});
  }
  agent_calls.clear();
  for (auto& [id, call] : renderer_calls) {
    call.timeout.Cancel();
    call.task.Cancel();
  }
  renderer_calls.clear();
  for (auto& [surface, entries] : evaluations) {
    for (auto& [key, entry] : entries) {
      entry.work.task.Cancel();
      entry.work.timeout.Cancel();
    }
  }
  evaluations.clear();
  for (auto& [surface, entries] : action_tasks) {
    for (auto& [key, work] : entries) {
      work.task.Cancel();
      work.timeout.Cancel();
    }
  }
  action_tasks.clear();
  surface_directory += std::uint64_t{1};
  options.send_message = {};
  options.on_diagnostic = {};
  options.template_item_key = {};
}

void SessionState::Retire(std::uint64_t retired) {
  for (auto call = agent_calls.begin(); call != agent_calls.end();) {
    if (call->second.generation != retired) {
      ++call;
      continue;
    }
    call->second.timeout.Cancel();
    call->second.completion.Complete(FunctionError{"SURFACE_DELETED", "Surface was deleted"});
    call = agent_calls.erase(call);
  }
  Json::Array responses;
  for (auto call = renderer_calls.begin(); call != renderer_calls.end();) {
    if (call->second.generation != retired) {
      ++call;
      continue;
    }
    call->second.timeout.Cancel();
    call->second.task.Cancel();
    responses.emplace_back(Json::Object{
        {"functionCallId", Json(call->first)},
        {"error", Json(Json::Object{{"code", Json("EXECUTION_ERROR")}, {"message", Json("Surface was deleted")}})}});
    call = renderer_calls.erase(call);
  }
  if (const auto found = evaluations.find(retired); found != evaluations.end()) {
    for (auto& [key, entry] : found->second) {
      entry.work.task.Cancel();
      entry.work.timeout.Cancel();
    }
    evaluations.erase(found);
  }
  if (const auto found = action_tasks.find(retired); found != action_tasks.end()) {
    for (auto& [key, work] : found->second) {
      work.task.Cancel();
      work.timeout.Cancel();
    }
    action_tasks.erase(found);
  }
  for (auto& response : responses) {
    Send(Json(Json::Object{{"version", Json("1.0")}, {"rendererFunctionResponse", std::move(response)}}));
  }
}

std::shared_ptr<const Surface> SessionState::FindSurface(std::string_view id) const {
  const auto found = surfaces.find(id);
  return found == surfaces.end() ? nullptr : found->second;
}

std::optional<Path> ResolvePath(const Json& value, const Path& scope) {
  if (!value.String()) return {};
  const auto text = String(value);
  auto path = ParsePointer(text, true);
  if (path && !text.starts_with('/')) path->insert(path->begin(), scope.begin(), scope.end());
  return path;
}

std::string Timestamp() {
  using namespace std::chrono;
  const auto time = floor<seconds>(system_clock::now());
  const auto day = floor<days>(time);
  const year_month_day date(day);
  const hh_mm_ss clock(time - day);
  char output[32];
  std::snprintf(output, sizeof output, "%04d-%02u-%02uT%02d:%02d:%02dZ", int(date.year()), unsigned(date.month()),
                unsigned(date.day()), int(clock.hours().count()), int(clock.minutes().count()),
                int(clock.seconds().count()));
  return output;
}

} // namespace huxerui::a2ui::detail

namespace huxerui::a2ui {

RendererCapabilities::RendererCapabilities(std::shared_ptr<const detail::CapabilityData> data) : data_(std::move(data)) {}

JsonValue RendererCapabilities::Metadata() const {
  return data_->metadata;
}

RendererSession::RendererSession(std::shared_ptr<detail::SessionState> state) : state_(std::move(state)) {}

RendererSession RendererSession::Create(TaskScope owner, RendererOptions options) {
  return RendererSession(std::make_shared<detail::SessionState>(std::move(owner), std::move(options)));
}

RendererCapabilities RendererSession::Capabilities(CapabilityOptions options) const {
  auto data = std::make_shared<detail::CapabilityData>();
  data->session = state_;
  JsonValue::Array ids;
  JsonValue::Array inline_catalogs;
  for (const auto& [id, catalog] : state_->catalogs) {
    if (options.catalog_ids && std::ranges::find(*options.catalog_ids, id) == options.catalog_ids->end()) continue;
    if (catalog.second) {
      if (!options.peer_accepts_inline_catalogs) continue;
      inline_catalogs.push_back(catalog.first->definition);
    } else {
      ids.emplace_back(id);
    }
    data->catalogs.insert(id);
  }
  JsonValue::Object caps{{"supportedCatalogIds", JsonValue(std::move(ids))}};
  if (!inline_catalogs.empty()) caps.emplace("inlineCatalogs", JsonValue(std::move(inline_catalogs)));
  data->metadata = JsonValue(JsonValue::Object{{"1.0", JsonValue(std::move(caps))}});
  return RendererCapabilities(std::move(data));
}

ReceiveResult RendererSession::ReceiveMessage(std::string_view json, const RendererCapabilities& capabilities) const {
  static_cast<void>(state_->surface_directory.Get());
  if (capabilities.data_->session.lock() != state_) {
    return {false, {{.code = "INVALID_CAPABILITIES", .message = "Capabilities belong to a different renderer"}}};
  }
  if (json.size() > state_->options.limits.maximum_message_bytes) {
    return {false, {{.code = "INVALID_MESSAGE", .message = "Message size limit exceeded"}}};
  }
  JsonValue envelope;
  try {
    envelope = JsonValue::Parse(json, state_->options.limits.maximum_json_depth);
  } catch (const std::invalid_argument& error) {
    return {false, {{.code = "INVALID_MESSAGE", .message = error.what()}}};
  }
  return state_->Receive(envelope, capabilities.data_->catalogs);
}

std::vector<SurfaceInfo> RendererSession::Surfaces() const {
  static_cast<void>(state_->surface_directory.Get());
  std::vector<SurfaceInfo> info;
  info.reserve(state_->surfaces.size());
  for (const auto& [id, surface] : state_->surfaces) {
    info.push_back({id, surface->catalog_id, surface->components.contains("root"), surface->metadata});
  }
  return info;
}

std::optional<JsonValue> RendererSession::DataModelMetadata(std::span<const std::string_view> surface_ids) const {
  static_cast<void>(state_->surface_directory.Get());
  return state_->Metadata(surface_ids);
}

bool RendererSession::FailAgentCall(std::string_view function_call_id, FunctionError error) const {
  static_cast<void>(state_->surface_directory.Get());
  return state_->CompleteAgentCall(function_call_id, std::move(error));
}

void RendererSession::Close() const {
  static_cast<void>(state_->surface_directory.Get());
  state_->Close();
}

View SurfaceView(RendererSession session, std::string_view surface_id) {
  return Scope([state = session.state_, id = std::string(surface_id)] { return state->RenderSurface(id); });
}

} // namespace huxerui::a2ui
