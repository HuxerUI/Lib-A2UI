#include "session.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include <huxerui/lifecycle.h>
#include <huxerui/modifier.h>
#include <huxerui/semantics.h>

namespace huxerui::a2ui::detail {
namespace {

const Json* AtPointer(const Json& value, std::string_view pointer) {
  const auto path = ParsePointer(pointer);
  return path ? Lookup(value, *path) : nullptr;
}

bool HasSlot(const ComponentDefinition& component, const Path& slot, bool list) {
  return std::ranges::find(component.child_slots, std::pair(slot, list)) != component.child_slots.end();
}

/// @brief Resolves a child through the schema-declared slots of its parent.
/// @param session Session used to build the child instance.
/// @param parent Parent instance and its current surface snapshot.
/// @param pointer JSON Pointer to a single child slot in the parent definition.
/// @return The child instance if the slot is declared and its definition has arrived.
std::shared_ptr<ComponentInstance> FindDeclaredChild(SessionState& session,
                                                     const std::shared_ptr<const ComponentInstance>& parent,
                                                     std::string_view pointer) {
  const auto slot = ParsePointer(pointer);
  if (!slot || !HasSlot(*parent->definition, *slot, false)) return {};
  const auto* reference = Lookup(parent->definition->value, *slot);
  if (!reference || !reference->String()) return {};
  return session.FindChild(parent, *slot, *reference->String());
}

std::string ItemIdentity(const ComponentInstance& parent, const TemplateScope& item) {
  Json::Array tokens{Json(FormatPointer(item.collection))};
  if (item.key) {
    tokens.emplace_back(*item.key);
  } else {
    tokens.emplace_back(static_cast<std::uint64_t>(item.index));
    tokens.emplace_back(parent.surface->template_revision);
  }
  return Json(std::move(tokens)).ToJson();
}

std::shared_ptr<ComponentInstance> Root(SessionState& session, std::shared_ptr<const Surface> surface) {
  const auto found = surface->components.find("root");
  if (found == surface->components.end()) return {};
  auto instance = std::make_shared<ComponentInstance>();
  instance->session = session.weak_from_this();
  instance->surface = std::move(surface);
  instance->definition = found->second;
  instance->component_id = "root";
  instance->mount_key = "a2ui/" + std::to_string(instance->surface->generation) + "/" + found->second->type;
  return instance;
}

Semantics ComponentSemantics(SessionState& session, const std::shared_ptr<const ComponentInstance>& instance) {
  Semantics semantics;
  const auto& accessibility = Member(instance->definition->value, "@accessibility");
  const auto resolve = [&](std::string_view key, bool boolean = false) {
    return session.ResolveComponentValue(instance, accessibility.Find(key), FunctionOrigin::Property, boolean);
  };
  if (const auto label = resolve("label"); label.status == ResolutionStatus::Ready && label.value.String()) {
    semantics.label = *label.value.String();
  }
  if (const auto description = resolve("description");
      description.status == ResolutionStatus::Ready && description.value.String()) {
    semantics.hint = *description.value.String();
  }
  if (const auto hidden = resolve("hidden", true); hidden.status == ResolutionStatus::Ready) {
    semantics.hidden = CoerceBoolean(hidden.value);
  }
  const auto live = String(Member(accessibility, "live"));
  if (live == "off") semantics.live_region = SemanticLiveRegion::None;
  if (live == "polite") semantics.live_region = SemanticLiveRegion::Polite;
  if (live == "assertive") semantics.live_region = SemanticLiveRegion::Assertive;
  return semantics;
}

} // namespace

std::optional<std::string> SessionState::ItemKey(const ComponentInstance& parent, const Path& collection,
                                                std::size_t index, const Json& item) const {
  if (!options.template_item_key) return {};
  return options.template_item_key({parent.surface->id, parent.component_id, FormatPointer(collection), index, item});
}

View SessionState::RenderSurface(std::string_view id) {
  const auto surface = FindSurface(id);
  if (!surface) {
    static_cast<void>(surface_directory.Get());
    return {};
  }
  surface->revision->Observe();
  return Render(Root(*this, surface));
}

View SessionState::Render(std::shared_ptr<ComponentInstance> instance) {
  if (!instance) return {};
  const auto key = instance->mount_key;
  const auto number = Member(instance->definition->value, "weight").Number();
  auto view = Scope([weak = weak_from_this(), instance = std::move(instance)]() -> View {
    const auto session = weak.lock();
    if (!session || session->closed) return {};
    const auto& factory = instance->definition->catalog->implementations.components.at(instance->definition->type);
    const auto& revision = instance->surface->revision->value.Get();
    auto content = factory(ComponentContext(instance));
    Lifecycle([weak] {
      if (const auto current = weak.lock()) current->StartEvaluations();
    }, revision, session->evaluation_sequence);
    return content;
  }).Key(key);
  if (number && *number >= 0 && *number <= std::numeric_limits<float>::max()) {
    return std::move(view).With(Grow{static_cast<float>(*number)});
  }
  return view;
}

std::shared_ptr<ComponentInstance> SessionState::FindChild(std::shared_ptr<const ComponentInstance> parent,
                                                          const Path& slot, std::string id,
                                                          std::optional<TemplateScope> item) {
  if (!parent || parent->depth + 1 >= options.limits.maximum_component_depth) return {};
  const auto found = parent->surface->components.find(id);
  if (found == parent->surface->components.end()) return {};
  auto result = std::make_shared<ComponentInstance>();
  result->session = weak_from_this();
  result->surface = parent->surface;
  result->definition = found->second;
  result->parent = parent;
  result->component_id = std::move(id);
  result->parent_slot = slot;
  result->depth = parent->depth + 1;
  result->model_scope = parent->model_scope;
  result->index = parent->index;
  result->mount_key = parent->mount_key + FormatPointer({
      FormatPointer(slot), result->component_id, result->definition->type,
      item ? ItemIdentity(*parent, *item) : std::string{}
  });
  if (item) {
    result->index = item->index;
    result->model_scope = item->collection;
    result->model_scope.push_back(std::to_string(item->index));
    result->item = std::move(item);
  }
  return result;
}

std::shared_ptr<ComponentInstance> SessionState::Refresh(const ComponentInstance& old) {
  const auto surface = FindSurface(old.surface->id);
  if (!surface || surface->generation != old.surface->generation) return {};
  const auto definition = surface->components.find(old.component_id);
  if (definition == surface->components.end() || definition->second->type != old.definition->type) return {};
  if (!old.parent) return Root(*this, surface);
  const auto parent = Refresh(*old.parent);
  if (!parent) return {};
  const auto* reference = Lookup(parent->definition->value, old.parent_slot);
  if (!reference) return {};
  if (old.item) {
    if (String(Member(*reference, "componentId")) != old.component_id) return {};
    const auto path = ResolvePath(Member(*reference, "path"), parent->model_scope);
    const auto* collection = path ? Lookup(surface->model, *path) : nullptr;
    const auto* items = collection ? collection->Elements() : nullptr;
    if (!items || *path != old.item->collection) return {};
    auto item = *old.item;
    if (item.key) {
      std::optional<std::size_t> match;
      for (std::size_t i = 0; i < items->size(); ++i) {
        if (ItemKey(*parent, *path, i, (*items)[i]) != item.key) continue;
        if (match) return {};
        match = i;
      }
      if (!match) return {};
      item.index = *match;
    } else if (surface->template_revision != old.surface->template_revision || item.index >= items->size()) {
      return {};
    }
    return FindChild(parent, old.parent_slot, old.component_id, std::move(item));
  }
  if (const auto* entries = reference->Elements()) {
    if (std::ranges::none_of(*entries, [&](const Json& entry) { return String(entry) == old.component_id; })) return {};
  } else if (String(*reference) != old.component_id) {
    return {};
  }
  return FindChild(parent, old.parent_slot, old.component_id);
}

std::optional<ComponentContext> SessionState::FindChildContext(const ComponentContext& parent,
                                                               std::string_view pointer) {
  const auto session = parent.instance_->session.lock();
  if (!session) return {};
  auto child = FindDeclaredChild(*session, parent.instance_, pointer);
  if (!child) return {};
  return ComponentContext(std::move(child));
}

View SessionState::BuildLiveChild(const ComponentContext& parent, std::string pointer) {
  return Scope([instance = parent.instance_, pointer = std::move(pointer)] {
    const auto session = instance->session.lock();
    if (!session) return View{};
    // Presented content observes the surface independently of the component that opened it.
    instance->surface->revision->Observe();
    const auto latest = session->Refresh(*instance);
    return latest ? session->Render(FindDeclaredChild(*session, latest, pointer)) : View{};
  });
}

bool SessionState::Write(std::shared_ptr<const ComponentInstance> instance, const Path& property, Json value) {
  auto current = Refresh(*instance);
  if (!current) return false;
  const auto* original = Lookup(instance->definition->value, property);
  const auto* expression = Lookup(current->definition->value, property);
  if (!original || !expression || *original != *expression) return false;
  const auto* binding = expression->Find("@path");
  if (!binding || !expression->Members() || expression->Members()->size() != 1) return false;
  const auto path = ResolvePath(*binding, current->model_scope);
  if (!path || path->size() > options.limits.maximum_json_depth) return false;
  if (current->surface->agent_model_revision != instance->surface->agent_model_revision) {
    // Reject an edit if the Agent changed its bound value after the View was composed.
    const auto old_path = ResolvePath(*binding, instance->model_scope);
    const auto* old_value = old_path ? Lookup(instance->surface->model, *old_path) : nullptr;
    const auto* next_value = Lookup(current->surface->model, *path);
    if (static_cast<bool>(old_value) != static_cast<bool>(next_value) ||
        (old_value && next_value && *old_value != *next_value)) return false;
  }
  const auto& definition = *current->definition;
  const auto* schema = PropertySchema(definition.value, definition.Schema(), definition.catalog->definition, property);
  if (schema && Validate(value, *schema, definition.catalog->definition, nullptr, true)) return false;
  auto model = WriteValue(current->surface->model, *path, value, false);
  if (!model || (current->surface->send_model && !model->Members()) ||
      model->ToJson().size() > options.limits.maximum_model_bytes) return false;
  if (*model == current->surface->model) return true;
  auto surface = std::make_shared<Surface>(*current->surface);
  surface->model = std::move(*model);
  surfaces.insert_or_assign(surface->id, surface);
  surface->revision->Notify();
  return true;
}

} // namespace huxerui::a2ui::detail

namespace huxerui::a2ui {

bool CheckState::CanActivate() const {
  return !pending && std::ranges::none_of(results, [](const CheckResult& check) {
    return !check.valid && check.severity == "error";
  });
}

std::size_t ComponentChildren::Size() const noexcept {
  return size_;
}

View ComponentChildren::Build(std::size_t index) const {
  return build_ && index < size_ ? build_(index) : View{};
}

ComponentContext::ComponentContext(std::shared_ptr<detail::ComponentInstance> instance)
    : instance_(std::move(instance)) {}

ResolvedValue ComponentContext::Property(std::string_view pointer) const {
  const auto session = instance_->session.lock();
  const auto path = detail::ParsePointer(pointer);
  if (!session || !path) return {};
  const auto& definition = *instance_->definition;
  const auto* value = detail::Lookup(definition.value, *path);
  const auto* schema = detail::PropertySchema(definition.value, definition.Schema(), definition.catalog->definition, *path);
  const bool boolean = schema && detail::String(detail::Member(*schema, "$ref")).ends_with("/DynamicBoolean");
  if (!value && schema) value = schema->Find("default");
  return session->ResolveComponentValue(instance_, value, FunctionOrigin::Property, boolean);
}

ValueBinding ComponentContext::BindValue(std::string_view pointer) const {
  ValueBinding result{.value = Property(pointer)};
  const auto path = detail::ParsePointer(pointer);
  const auto* value = path ? detail::Lookup(instance_->definition->value, *path) : nullptr;
  if (value && value->Find("@path") && value->Members()->size() == 1) {
    result.write = [instance = instance_, property = *path](JsonValue replacement) {
      const auto session = instance->session.lock();
      return session && session->Write(instance, property, std::move(replacement));
    };
  }
  return result;
}

View ComponentContext::BuildChild(std::string_view pointer) const {
  const auto session = instance_->session.lock();
  return session ? session->Render(detail::FindDeclaredChild(*session, instance_, pointer)) : View{};
}

ComponentChildren ComponentContext::Children(std::string_view pointer) const {
  ComponentChildren children;
  const auto session = instance_->session.lock();
  const auto slot = detail::ParsePointer(pointer);
  if (!session || !slot || !detail::HasSlot(*instance_->definition, *slot, true)) return children;
  const auto* reference = detail::Lookup(instance_->definition->value, *slot);
  if (!reference) return children;
  if (const auto* static_ids = reference->Elements()) {
    children.size_ = static_ids->size();
    children.build_ = [parent = instance_, slot = *slot, ids = *reference](std::size_t index) {
      const auto current = parent->session.lock();
      const auto& id = (*ids.Elements())[index];
      return current ? current->Render(current->FindChild(parent, slot, *id.String())) : View{};
    };
    return children;
  }
  const auto& id = detail::Member(*reference, "componentId");
  const auto collection = detail::ResolvePath(detail::Member(*reference, "path"), instance_->model_scope);
  const auto* bound = collection ? detail::Lookup(instance_->surface->model, *collection) : nullptr;
  const auto* items = bound ? bound->Elements() : nullptr;
  if (!items || !id.String()) return children;
  children.size_ = std::min(items->size(), session->options.limits.maximum_children_per_list);
  std::vector<std::optional<std::string>> keys(children.size_);
  std::map<std::string, std::size_t, std::less<>> count;
  if (session->options.template_item_key) {
    for (std::size_t i = 0; i < keys.size(); ++i) {
      keys[i] = session->ItemKey(*instance_, *collection, i, (*items)[i]);
      if (keys[i]) ++count[*keys[i]];
    }
    for (auto& key : keys) {
      if (key && count.at(*key) > 1) key.reset();
    }
  }
  children.build_ = [parent = instance_, slot = *slot, id = *id.String(), path = *collection,
                     keys = std::move(keys)](std::size_t index) {
    const auto current = parent->session.lock();
    if (!current) return View{};
    detail::TemplateScope scope{path, parent->component_id, keys[index], index};
    return current->Render(current->FindChild(parent, slot, id, std::move(scope)));
  };
  return children;
}

CheckState ComponentContext::Checks() const {
  const auto session = instance_->session.lock();
  return session ? session->Checks(instance_) : CheckState{};
}

ActionBinding ComponentContext::BindAction(std::string_view pointer) const {
  const auto path = detail::ParsePointer(pointer);
  const auto* value = path ? detail::Lookup(instance_->definition->value, *path) : nullptr;
  if (!value || (!value->Find("event") && !value->Find("functionCall"))) return {};
  return {Checks().CanActivate(), [instance = instance_, action = *path] {
    if (const auto session = instance->session.lock()) session->InvokeAction(instance, action);
  }};
}

View ComponentContext::WithAccessibility(View owner) const {
  if (!owner || !instance_->definition->value.Find("@accessibility")) return owner;
  const auto session = instance_->session.lock();
  return session ? std::move(owner).With(detail::ComponentSemantics(*session, instance_)) : std::move(owner);
}

std::optional<JsonValue> ComponentContext::Extension(std::string_view name) const {
  const auto& definition = *instance_->definition;
  if (const auto* value = detail::AtPointer(definition.value, "/@metadata/extensions")) {
    if (const auto* extension = value->Find(name)) return *extension;
  }
  if (const auto* value = detail::AtPointer(definition.Schema(), "/metadata/extensions")) {
    if (const auto* extension = value->Find(name)) return *extension;
  }
  return {};
}

} // namespace huxerui::a2ui
