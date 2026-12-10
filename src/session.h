#pragma once

#include <huxerui/state.h>

#include "protocol.h"

namespace huxerui::a2ui::detail {

struct CapabilityData {
  std::weak_ptr<SessionState> session;
  Names catalogs;
  Json metadata;
};

struct ComponentDefinition {
  std::string type;
  std::shared_ptr<const CatalogData> catalog;
  Json value;
  Names allowed_catalogs;
  std::vector<std::pair<Path, bool>> child_slots;

  const Json& Schema() const;
};

struct SurfaceRevision {
  State<std::uint64_t> value;

  void Observe() {
    if (!value.IsValid()) value = State<std::uint64_t>{0};
    static_cast<void>(value.Get());
  }

  void Notify() {
    if (value.IsValid()) value += std::uint64_t{1};
  }
};

struct Surface {
  std::string id;
  std::optional<std::string> catalog_id;
  Json model{Json::Object{}};
  Json metadata;
  bool send_model = false;
  std::uint64_t generation = 0;
  std::shared_ptr<SurfaceRevision> revision = std::make_shared<SurfaceRevision>();
  std::uint64_t template_revision = 0;
  std::uint64_t agent_model_revision = 0;
  std::map<std::string, std::shared_ptr<const ComponentDefinition>, std::less<>> components;
};

struct TemplateScope {
  Path collection;
  std::string parent_id;
  std::optional<std::string> key;
  std::size_t index = 0;
};

struct ComponentInstance {
  std::weak_ptr<SessionState> session;
  std::shared_ptr<const Surface> surface;
  std::shared_ptr<const ComponentDefinition> definition;
  std::shared_ptr<const ComponentInstance> parent;
  std::string component_id;
  std::string mount_key;
  Path parent_slot;
  Path model_scope;
  std::optional<TemplateScope> item;
  std::optional<std::size_t> index;
  std::size_t depth = 0;
};

struct EvaluationContext {
  std::shared_ptr<const Surface> surface;
  std::shared_ptr<const ComponentInstance> instance;
  Path model_scope;
  std::optional<std::size_t> index;
  Names catalogs;
  FunctionOrigin origin = FunctionOrigin::Property;
  std::string catalog_id;
  std::optional<std::string> function_call_id;
  /// Outbound invocation shared by one evaluation and its deadline. A success clears the ID before evaluation
  /// continues. A failure preserves it until the evaluation reports the diagnostic.
  std::shared_ptr<std::optional<std::string>> agent_call_id;
  bool user_activated = false;

  /// @brief Reads the Agent invocation associated with a pending or failed evaluation.
  /// @return The outbound invocation ID when the evaluation has an associated Agent call.
  std::optional<std::string> AgentCallId() const {
    return agent_call_id ? *agent_call_id : std::nullopt;
  }
};

struct TaskWork {
  TaskHandle task;
  TaskHandle timeout;
};

struct EvaluationEntry {
  std::optional<FunctionResult> result;
  std::function<void()> start;
  TaskWork work;
};

struct AgentCall {
  std::optional<std::uint64_t> generation;
  CallbackCompletion<FunctionResult> completion;
  TaskHandle timeout;
};

struct RendererCall {
  std::optional<std::uint64_t> generation;
  TaskHandle task;
  TaskHandle timeout;
};

struct SessionState : std::enable_shared_from_this<SessionState> {
  SessionState(TaskScope scope, RendererOptions configuration);

  /// @brief Validates and dispatches a parsed Agent envelope.
  /// @param envelope Complete inbound message.
  /// @param allowed Catalogs advertised for this message.
  /// @return Synchronous acceptance and diagnostics. Surface mutations commit after validation succeeds.
  ReceiveResult Receive(const Json& envelope, const Names& allowed);

  std::optional<Json> Metadata(std::span<const std::string_view> ids) const;

  bool Send(Json envelope, std::string_view surface_id = {});

  void Report(Diagnostic diagnostic);

  void WireError(const Diagnostic& diagnostic);

  void Close();

  /// @brief Cancels work bound to a deleted surface and completes its inbound calls with an error.
  /// @param generation Retired surface generation.
  void Retire(std::uint64_t generation);

  std::shared_ptr<const Surface> FindSurface(std::string_view id) const;

  View RenderSurface(std::string_view id);

  View Render(std::shared_ptr<ComponentInstance> instance);

  std::shared_ptr<ComponentInstance> FindChild(std::shared_ptr<const ComponentInstance> parent, const Path& slot,
                                                std::string id, std::optional<TemplateScope> item = {});

  /// @brief Resolves a captured instance against the latest surface before handling input.
  /// @param old Instance captured when the View was composed.
  /// @return The current instance if its identity is still valid, or an empty pointer.
  std::shared_ptr<ComponentInstance> Refresh(const ComponentInstance& old);

  /// @brief Resolves a catalog-declared child slot for a factory that needs the child's properties.
  /// @param parent Context containing the child slot.
  /// @param pointer JSON Pointer to the slot within the parent definition.
  /// @return The child context when its definition is available.
  static std::optional<ComponentContext> FindChildContext(const ComponentContext& parent, std::string_view pointer);

  /// @brief Declares a child displayed outside its parent's ordinary View subtree.
  /// @param parent Context containing the child slot.
  /// @param pointer JSON Pointer to the slot within the parent definition.
  /// @return A scope that resolves the slot against the latest surface while mounted.
  static View BuildLiveChild(const ComponentContext& parent, std::string pointer);

  std::optional<std::string> ItemKey(const ComponentInstance& parent, const Path& collection,
                                     std::size_t index, const Json& item) const;

  /// @brief Reads a literal or binding and stages asynchronous function evaluation when needed.
  /// @param instance Component identity and model scope.
  /// @param expression Property or check expression, or nullptr when it is absent.
  /// @param origin Evaluation site used to enforce function caller rules.
  /// @param boolean Whether to coerce a ready value using DynamicBoolean rules.
  /// @return Current value and evaluation status. StartEvaluations() dispatches staged work.
  ResolvedValue ResolveComponentValue(std::shared_ptr<const ComponentInstance> instance, const Json* expression,
                                      FunctionOrigin origin, bool boolean = false);

  CheckState Checks(std::shared_ptr<const ComponentInstance> instance);

  /// @brief Dispatches staged evaluations outside composition.
  void StartEvaluations();

  /// @brief Revalidates the captured action before evaluating its function or event.
  /// @param instance Component instance captured by the activation callback.
  /// @param action_path Decoded pointer to the declared action.
  void InvokeAction(std::shared_ptr<const ComponentInstance> instance, Path action_path);

  /// @brief Applies a control edit to the latest model when the captured binding is still current.
  /// @param instance Component instance captured by the writer.
  /// @param property Decoded pointer to the bound property.
  /// @param value Proposed replacement.
  /// @return True if the value was accepted, including an unchanged value.
  bool Write(std::shared_ptr<const ComponentInstance> instance, const Path& property, Json value);

  /// @brief Evaluates a dynamic value and awaits any nested catalog functions.
  /// @param value Literal, binding, function call or structured expression.
  /// @param context Model scope, permitted catalogs and invocation origin.
  /// @param depth Current evaluation depth.
  /// @return A task yielding the resolved JSON value or a function failure.
  Task<FunctionResult> EvaluateExpression(Json value, EvaluationContext context, std::size_t depth = 0);

  /// @brief Validates and evaluates a catalog function using the allowed execution endpoint.
  /// @param call Function call expression from the Agent or a component.
  /// @param context Scope and caller information for evaluation.
  /// @param depth Current evaluation depth.
  /// @return A task yielding the function result or a failure.
  Task<FunctionResult> CallFunction(Json call, EvaluationContext context, std::size_t depth);

  void BeginRendererCall(const Json& envelope, const Names& allowed);

  /// @brief Removes a pending outbound invocation, cancels its timeout and delivers its result.
  /// @param id Identifier sent in the outbound call.
  /// @param result Agent response or transport failure.
  /// @return True if the invocation was still pending.
  bool CompleteAgentCall(std::string_view id, FunctionResult result);

  TaskScope owner;
  RendererOptions options;
  std::map<std::string, std::pair<std::shared_ptr<const CatalogData>, bool>, std::less<>> catalogs;
  std::map<std::string, std::shared_ptr<const Surface>, std::less<>> surfaces;
  State<std::uint64_t> surface_directory{0};
  std::map<std::string, AgentCall, std::less<>> agent_calls;
  std::map<std::string, RendererCall, std::less<>> renderer_calls;
  std::map<std::uint64_t, std::map<std::string, EvaluationEntry, std::less<>>> evaluations;
  std::map<std::uint64_t, std::map<std::uint64_t, TaskWork>> action_tasks;
  std::uint64_t generation = 0;
  std::uint64_t next_call = 0;
  std::uint64_t evaluation_sequence = 0;
  bool closed = false;
};

/// @brief Resolves an A2UI binding pointer against a model scope.
/// @param value JSON string holding an absolute or relative pointer.
/// @param scope Instance scope prepended to a relative pointer.
/// @return An absolute token path, or no value for an invalid pointer.
std::optional<Path> ResolvePath(const Json& value, const Path& scope);

std::string Timestamp();

} // namespace huxerui::a2ui::detail
