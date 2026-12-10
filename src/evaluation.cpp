#include "session.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace huxerui::a2ui::detail {
namespace {

FunctionError InvalidCall(std::string message) {
  return {"INVALID_FUNCTION_CALL", std::move(message)};
}

FunctionError ExpressionError(std::string message) {
  return {"EXPRESSION_ERROR", std::move(message)};
}

const Json& FunctionSchema(const CatalogData& catalog, std::string_view name) {
  return Member(Member(catalog.definition, "functions"), name);
}

std::string_view CallName(const Json& value) {
  return String(Member(value, "@call"));
}

std::string CatalogId(const Json& call, const EvaluationContext& context) {
  if (const auto* override_id = Member(call, "catalogId").String()) return *override_id;
  return context.catalog_id;
}

const CatalogData* FindCatalog(const SessionState& session, const EvaluationContext& context, std::string_view id) {
  const auto found = session.catalogs.find(id);
  return context.catalogs.contains(id) && found != session.catalogs.end() ? found->second.first.get() : nullptr;
}

std::optional<FunctionError> CheckCaller(const Json& schema, const EvaluationContext& context) {
  const auto caller = String(Member(schema, "allowedCallers"));
  const auto activation = Member(schema, "requiresUserActivation").Boolean().value_or(false);
  if (context.origin == FunctionOrigin::Agent) {
    if (activation || (caller != "agentOnly" && caller != "rendererOrAgent")) {
      return InvalidCall("Catalog function does not allow Agent invocation");
    }
  } else if (caller == "agentOnly" || (activation && !context.user_activated)) {
    return ExpressionError(activation ? "Function requires an active user gesture" :
                                         "Catalog function only allows Agent invocation");
  }
  return {};
}

bool HasFunction(const Json& value) {
  if (value.Find("@call")) return true;
  for (const auto& [name, child] : Members(value)) {
    if (HasFunction(child)) return true;
  }
  return std::ranges::any_of(Elements(value), HasFunction);
}

ResolvedValue Immediate(const Json& value, const EvaluationContext& context) {
  if (const auto* pointer = value.Find("@path")) {
    if (value.Members()->size() != 1) return {ResolutionStatus::Failed, {}};
    const auto path = ResolvePath(*pointer, context.model_scope);
    if (!path) return {ResolutionStatus::Failed, {}};
    const auto* found = context.surface ? Lookup(context.surface->model, *path) : nullptr;
    return found ? ResolvedValue{ResolutionStatus::Ready, *found} : ResolvedValue{};
  }
  if (value.Members()) {
    Json::Object object;
    for (const auto& [name, child] : *value.Members()) {
      if (name.starts_with('@') && !name.starts_with("@@")) return {ResolutionStatus::Failed, {}};
      auto result = Immediate(child, context);
      if (result.status == ResolutionStatus::Failed) return result;
      object.emplace(name.starts_with("@@") ? name.substr(1) : name, std::move(result.value));
    }
    return {ResolutionStatus::Ready, Json(std::move(object))};
  }
  if (value.Elements()) {
    Json::Array array;
    for (const auto& child : *value.Elements()) {
      auto result = Immediate(child, context);
      if (result.status == ResolutionStatus::Failed) return result;
      array.push_back(std::move(result.value));
    }
    return {ResolutionStatus::Ready, Json(std::move(array))};
  }
  return {ResolutionStatus::Ready, value};
}

void ReadDependencies(const Json& value, const EvaluationContext& context, Json::Array& values) {
  if (value.Find("@path")) {
    auto result = Immediate(value, context);
    values.emplace_back(Json::Array{Json(static_cast<std::int64_t>(result.status)), std::move(result.value)});
    return;
  }
  if (CallName(value) == "@index" && context.index) values.emplace_back(static_cast<std::uint64_t>(*context.index));
  if (CallName(value) == "formatString" && context.surface) values.push_back(context.surface->model);
  for (const auto& [name, item] : Members(value)) ReadDependencies(item, context, values);
  for (const auto& item : Elements(value)) ReadDependencies(item, context, values);
}

EvaluationContext ContextFor(const SessionState&, std::shared_ptr<const ComponentInstance> instance,
                             FunctionOrigin origin) {
  EvaluationContext context{
      .surface = instance->surface,
      .instance = instance,
      .model_scope = instance->model_scope,
      .index = instance->index,
      .catalogs = instance->definition->allowed_catalogs,
      .origin = origin,
      .catalog_id = instance->surface->catalog_id.value_or("")
  };
  return context;
}

FunctionResult CheckReturn(const Json& schema, FunctionResult result) {
  const auto* value = std::get_if<Json>(&result);
  if (!value) return result;
  const auto type = String(Member(schema, "returnType"));
  if (type == "void") return Json{};
  if (type.empty() || type == "any") return result;
  if ((type == "string" && value->String()) || (type == "number" && value->Number()) ||
      (type == "boolean" && value->Boolean()) || (type == "array" && value->Elements()) ||
      (type == "object" && value->Members())) return result;
  if (type == "validationResult" &&
      !Validate(*value, Member(Member(CatalogSchema(), "$defs"), "ValidationResult"), CatalogSchema())) return result;
  return FunctionError{"EXECUTION_ERROR", "Function returned a value outside its catalog return type"};
}

const Json* ArgumentSchema(const Json& schema) {
  return Member(schema, "properties").Find("args");
}

void ApplyDefaults(Json::Object& arguments, const Json* schema) {
  if (!schema) return;
  for (const auto& [name, property] : Members(Member(*schema, "properties"))) {
    if (const auto* fallback = property.Find("default")) arguments.try_emplace(name, *fallback);
  }
}

Json NormalizeArgument(Json value, const Json* schema) {
  if (!schema) return value;
  if (String(Member(*schema, "$ref")).ends_with("/DynamicBoolean")) return Json(CoerceBoolean(value));
  if (value.Elements()) {
    if (const auto* item = schema->Find("items")) {
      auto array = *value.Elements();
      for (auto& child : array) child = NormalizeArgument(std::move(child), item);
      return Json(std::move(array));
    }
  } else if (value.Members()) {
    auto object = *value.Members();
    for (auto& [key, child] : object) {
      child = NormalizeArgument(std::move(child), Member(*schema, "properties").Find(key));
    }
    ApplyDefaults(object, schema);
    return Json(std::move(object));
  }
  return value;
}

std::optional<FunctionError> CheckStaticCalls(const SessionState& session, const Json& value,
                                               const EvaluationContext& context, std::size_t depth) {
  if (depth > session.options.limits.maximum_json_depth) {
    return FunctionError{"EXECUTION_ERROR", "Argument evaluation depth exceeded"};
  }
  if (const auto name = CallName(value); !name.empty() && !name.starts_with('@')) {
    const auto* catalog = FindCatalog(session, context, CatalogId(value, context));
    if (!catalog) return InvalidCall("Unknown function catalog");
    const auto& schema = FunctionSchema(*catalog, name);
    if (schema.IsNull()) return InvalidCall("Unknown catalog function");
    if (auto error = CheckCaller(schema, context)) return error;
  }
  for (const auto& [name, child] : Members(value)) {
    if (auto error = CheckStaticCalls(session, child, context, depth + 1)) return error;
  }
  for (const auto& child : Elements(value)) {
    if (auto error = CheckStaticCalls(session, child, context, depth + 1)) return error;
  }
  return {};
}

std::string_view Trim(std::string_view text) {
  const auto start = text.find_first_not_of(" \t\r\n");
  if (start == std::string_view::npos) return {};
  return text.substr(start, text.find_last_not_of(" \t\r\n") - start + 1);
}

std::size_t Delimiter(std::string_view text, char delimiter) {
  std::size_t nesting = 0;
  char quote = 0;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const auto c = text[i];
    if (quote) {
      if (c == '\\' && i + 1 < text.size()) ++i;
      else if (c == quote) quote = 0;
    } else if (c == delimiter && nesting == 0) {
      return i;
    } else if (c == '\'' || c == '"') {
      quote = c;
    } else if (c == '(' || c == '{' || c == '[') {
      ++nesting;
    } else if (c == ')' || c == '}' || c == ']') {
      if (nesting) --nesting;
    }
  }
  return std::string_view::npos;
}

std::optional<Json> ParseInterpolation(std::string_view text, std::size_t depth) {
  text = Trim(text);
  if (text.empty() || depth > 64) return {};
  if (text.starts_with("${") && text.ends_with('}')) return ParseInterpolation(text.substr(2, text.size() - 3), depth + 1);
  const auto open = Delimiter(text, '(');
  if (open != std::string_view::npos && text.ends_with(')')) {
    const auto name = Trim(text.substr(0, open));
    if (name != "@index" && !IsIdentifier(name)) return {};
    auto raw_args = Trim(text.substr(open + 1, text.size() - open - 2));
    Json::Object args;
    while (!raw_args.empty()) {
      const auto comma = Delimiter(raw_args, ',');
      const auto part = raw_args.substr(0, comma);
      const auto colon = Delimiter(part, ':');
      if (colon == std::string_view::npos) return {};
      const auto key = Trim(part.substr(0, colon));
      const auto value = ParseInterpolation(part.substr(colon + 1), depth + 1);
      if (!IsIdentifier(key) || !value || !args.emplace(key, *value).second) return {};
      if (comma == std::string_view::npos) break;
      raw_args = Trim(raw_args.substr(comma + 1));
      if (raw_args.empty()) return {};
    }
    return Json(Json::Object{{"@call", Json(name)}, {"args", Json(std::move(args))}});
  }
  if (text.starts_with('\'') && text.ends_with('\'') && text.size() >= 2) {
    text.remove_prefix(1);
    text.remove_suffix(1);
    std::string value;
    for (std::size_t i = 0; i < text.size(); ++i) {
      if (text[i] == '\\' && i + 1 < text.size() && (text[i + 1] == '\'' || text[i + 1] == '\\')) ++i;
      value += text[i];
    }
    return Json(value);
  }
  if (!text.starts_with('/')) {
    try {
      return Json::Parse(text, 64);
    } catch (const std::invalid_argument&) {
    }
  }
  return Json(Json::Object{{"@path", Json(text)}});
}

Task<FunctionResult> Interpolate(std::shared_ptr<SessionState> session, std::string text,
                                 EvaluationContext context, std::size_t depth) {
  std::string output;
  for (std::size_t cursor = 0; cursor < text.size();) {
    const auto open = text.find("${", cursor);
    if (open == std::string::npos) {
      output.append(text, cursor);
      break;
    }
    if (open > cursor && text[open - 1] == '\\') {
      output.append(text, cursor, open - cursor - 1);
      output += "${";
      cursor = open + 2;
      continue;
    }
    output.append(text, cursor, open - cursor);
    const auto rest = std::string_view(text).substr(open + 2);
    const auto close = Delimiter(rest, '}');
    if (close == std::string_view::npos) co_return ExpressionError("Unterminated formatString expression");
    const auto expression = ParseInterpolation(rest.substr(0, close), 0);
    if (!expression) co_return ExpressionError("Invalid formatString expression");
    auto value = co_await session->EvaluateExpression(*expression, context, depth + 1);
    if (const auto* failure = std::get_if<FunctionError>(&value)) co_return *failure;
    output += DisplayText(std::get<Json>(value));
    if (output.size() > session->options.limits.maximum_model_bytes) {
      co_return ExpressionError("Formatted string exceeds the renderer value limit");
    }
    cursor = open + 3 + close;
  }
  co_return Json(output);
}

Task<void> AgentTimeout(std::weak_ptr<SessionState> weak, std::string id, std::chrono::milliseconds duration) {
  co_await Delay(duration);
  if (const auto session = weak.lock()) {
    const auto pending = session->agent_calls.find(id);
    if (pending == session->agent_calls.end()) co_return;
    auto callback = pending->second.completion;
    session->agent_calls.erase(pending);
    callback.Complete(FunctionError{"TIMEOUT", "Agent function did not respond"});
  }
}

Task<FunctionResult> RequestAgent(std::shared_ptr<SessionState> session, EvaluationContext context,
                                   std::string catalog, std::string name, Json arguments) {
  if (!context.surface || !context.agent_call_id) co_return InvalidCall("Agent functions require a surface evaluation");
  auto result = co_await AwaitCallback<FunctionResult>(
      [weak = session->weak_from_this(), generation = context.surface->generation, surface_id = context.surface->id,
       agent_call_id = context.agent_call_id, catalog = std::move(catalog), name = std::move(name),
       arguments = std::move(arguments)](
          CallbackCompletion<FunctionResult> callback) -> std::function<void()> {
        const auto current = weak.lock();
        if (!current || current->closed || current->agent_calls.size() >= current->options.limits.maximum_pending_calls) {
          callback.Complete(FunctionError{"EXECUTION_ERROR", "Agent function limit reached or session closed"});
          return {};
        }
        const auto id = "a2ui_" + std::to_string(++current->next_call);
        *agent_call_id = id;
        const auto timer = current->owner.Launch(AgentTimeout(weak, id, current->options.limits.function_timeout));
        current->agent_calls.emplace(id, AgentCall{generation, callback, timer});
        Json payload(Json::Object{
            {"surfaceId", Json(surface_id)}, {"functionCallId", Json(id)},
            {"callFunction", Json(Json::Object{
                 {"@call", Json(name)}, {"catalogId", Json(catalog)}, {"args", arguments}})}
        });
        if (!current->Send(Json(Json::Object{{"version", Json("1.0")}, {"callAgentFunction", std::move(payload)}}),
                           surface_id)) {
          current->CompleteAgentCall(id, FunctionError{"TRANSPORT_ERROR", "Transport rejected Agent function"});
        }
        return [weak, id] {
          if (const auto self = weak.lock()) {
            const auto found = self->agent_calls.find(id);
            if (found == self->agent_calls.end()) return;
            found->second.timeout.Cancel();
            self->agent_calls.erase(found);
          }
        };
      });
  co_return result;
}

Json RendererResponse(std::string id, FunctionResult result) {
  Json::Object payload{{"functionCallId", Json(id)}};
  if (auto* value = std::get_if<Json>(&result)) {
    payload.emplace("value", std::move(*value));
  } else {
    const auto& error = std::get<FunctionError>(result);
    payload.emplace("error", Json(Json::Object{{"code", Json(error.code)}, {"message", Json(error.message)}}));
  }
  return Json(Json::Object{{"version", Json("1.0")}, {"rendererFunctionResponse", Json(std::move(payload))}});
}

Task<void> RendererTimeout(std::weak_ptr<SessionState> weak, std::string id, std::string surface,
                           std::chrono::milliseconds duration) {
  co_await Delay(duration);
  if (const auto self = weak.lock()) {
    const auto found = self->renderer_calls.find(id);
    if (found == self->renderer_calls.end()) co_return;
    const auto task = found->second.task;
    self->renderer_calls.erase(found);
    task.Cancel();
    self->Send(RendererResponse(id, FunctionError{"EXECUTION_ERROR", "Renderer function timed out"}), surface);
  }
}

Task<void> DispatchRendererCall(std::shared_ptr<SessionState> session, std::string id, Json call,
                                 EvaluationContext context) {
  auto result = co_await session->CallFunction(std::move(call), context, 0);
  const auto found = session->renderer_calls.find(id);
  if (found == session->renderer_calls.end()) co_return;
  found->second.timeout.Cancel();
  session->renderer_calls.erase(found);
  session->Send(RendererResponse(std::move(id), std::move(result)), context.surface ? context.surface->id : "");
}

Task<void> PublishEvaluation(std::shared_ptr<SessionState> session, std::string key,
                              Json expression, EvaluationContext context) {
  auto result = co_await session->EvaluateExpression(std::move(expression), context);
  const auto surface = session->evaluations.find(context.surface->generation);
  if (surface == session->evaluations.end()) co_return;
  const auto found = surface->second.find(key);
  if (found == surface->second.end()) co_return;
  found->second.work.timeout.Cancel();
  found->second.result = result;
  if (const auto* failure = std::get_if<FunctionError>(&result)) {
    session->Report({.code = "EXPRESSION_ERROR", .message = failure->message, .surface_id = context.surface->id,
                     .component_id = context.instance->component_id, .function_call_id = context.AgentCallId()});
  }
  context.surface->revision->Notify();
}

Task<void> EvaluationTimeout(std::weak_ptr<SessionState> weak, std::string key, EvaluationContext context,
                             std::chrono::milliseconds duration) {
  co_await Delay(duration);
  const auto session = weak.lock();
  if (!session) co_return;
  const auto entries = session->evaluations.find(context.surface->generation);
  if (entries == session->evaluations.end()) co_return;
  const auto found = entries->second.find(key);
  if (found == entries->second.end() || found->second.result) co_return;
  found->second.work.task.Cancel();
  found->second.result = FunctionError{"TIMEOUT", "Function evaluation timed out"};
  context.surface->revision->Notify();
  session->Report({.code = "EXPRESSION_ERROR", .message = "Function evaluation timed out",
                   .surface_id = context.surface->id, .component_id = context.instance->component_id,
                   .function_call_id = context.AgentCallId()});
}

void ActionFailure(SessionState& session, const EvaluationContext& context, const FunctionError& failure) {
  if (!session.FindSurface(context.surface->id) || session.closed) return;
  const auto call_id = context.AgentCallId();
  session.Report({
      .code = call_id || failure.code == "EXPRESSION_ERROR" ? "EXPRESSION_ERROR" : "EXECUTION_ERROR",
      .message = failure.message,
      .surface_id = context.surface->id,
      .component_id = context.instance->component_id,
      .function_call_id = call_id,
  });
}

void EmitAction(SessionState& session, const EvaluationContext& context, const Json& event, Json values, Json message) {
  if (!session.Refresh(*context.instance)) return;
  Json::Object payload{{"name", Member(event, "name")}, {"surfaceId", Json(context.surface->id)},
                       {"sourceComponentId", Json(context.instance->component_id)}, {"timestamp", Json(Timestamp())},
                       {"context", values.Members() ? std::move(values) : Json(Json::Object{})}};
  if (message.String()) payload.emplace("userMessage", std::move(message));
  if (!session.Send(Json(Json::Object{{"version", Json("1.0")}, {"action", Json(std::move(payload))}}),
                    context.surface->id)) {
    ActionFailure(session, context, {"TRANSPORT_ERROR", "Transport rejected user action"});
  }
}

Task<void> FinishAction(std::shared_ptr<SessionState> session, std::uint64_t id,
                         Json action, EvaluationContext context, std::optional<Task<FunctionResult>> started = {}) {
  const auto generation = context.surface->generation;
  const auto& event = Member(action, "event");
  if (!event.IsNull()) {
    auto values = co_await session->EvaluateExpression(Member(event, "context"), context);
    if (const auto* failure = std::get_if<FunctionError>(&values)) {
      ActionFailure(*session, context, *failure);
    } else {
      auto message = co_await session->EvaluateExpression(Member(event, "userMessage"), context);
      if (const auto* error = std::get_if<FunctionError>(&message)) {
        ActionFailure(*session, context, *error);
      } else {
        EmitAction(*session, context, event, std::get<Json>(std::move(values)), std::get<Json>(std::move(message)));
      }
    }
  } else {
    try {
      auto result = started ? co_await std::move(*started) :
          co_await session->CallFunction(Member(action, "functionCall"), context, 0);
      if (const auto* failure = std::get_if<FunctionError>(&result)) ActionFailure(*session, context, *failure);
    } catch (const std::exception&) {
      ActionFailure(*session, context, {"EXECUTION_ERROR", "Renderer function failed"});
    }
  }
  if (const auto found = session->action_tasks.find(generation); found != session->action_tasks.end()) {
    if (const auto work = found->second.find(id); work != found->second.end()) work->second.timeout.Cancel();
    found->second.erase(id);
    if (found->second.empty()) session->action_tasks.erase(found);
  }
}

Task<void> ActionTimeout(std::weak_ptr<SessionState> weak, std::uint64_t id, EvaluationContext context,
                         std::chrono::milliseconds duration) {
  co_await Delay(duration);
  const auto session = weak.lock();
  if (!session) co_return;
  const auto actions = session->action_tasks.find(context.surface->generation);
  if (actions == session->action_tasks.end()) co_return;
  const auto found = actions->second.find(id);
  if (found == actions->second.end()) co_return;
  found->second.task.Cancel();
  actions->second.erase(found);
  if (actions->second.empty()) session->action_tasks.erase(actions);
  ActionFailure(*session, context, {"TIMEOUT", "Action timed out"});
}

} // namespace

Task<FunctionResult> SessionState::EvaluateExpression(Json value, EvaluationContext context, std::size_t depth) {
  if (closed || depth > options.limits.maximum_json_depth) co_return ExpressionError("Expression evaluation limit exceeded");
  if (!HasFunction(value)) {
    auto resolved = Immediate(value, context);
    if (resolved.status == ResolutionStatus::Failed) co_return ExpressionError("Invalid data binding or dynamic key");
    co_return std::move(resolved.value);
  }
  if (value.Find("@call")) co_return co_await CallFunction(std::move(value), std::move(context), depth + 1);
  if (value.Elements()) {
    Json::Array result;
    for (const auto& item : *value.Elements()) {
      auto child = co_await EvaluateExpression(item, context, depth + 1);
      if (const auto* failure = std::get_if<FunctionError>(&child)) co_return *failure;
      result.push_back(std::get<Json>(std::move(child)));
    }
    co_return Json(std::move(result));
  }
  Json::Object result;
  for (const auto& [name, item] : Members(value)) {
    if (name.starts_with('@') && !name.starts_with("@@")) co_return ExpressionError("Unknown dynamic key");
    auto child = co_await EvaluateExpression(item, context, depth + 1);
    if (const auto* failure = std::get_if<FunctionError>(&child)) co_return *failure;
    result.emplace(name.starts_with("@@") ? name.substr(1) : name, std::get<Json>(std::move(child)));
  }
  co_return Json(std::move(result));
}

Task<FunctionResult> SessionState::CallFunction(Json call, EvaluationContext context, std::size_t depth) {
  if (closed || depth > options.limits.maximum_json_depth) co_return InvalidCall("Function evaluation limit exceeded");
  const auto name = CallName(call);
  const auto& args = Member(call, "args");
  if (name == "@index") {
    if (!context.index) co_return FunctionError{"EXECUTION_ERROR", "@index requires a template scope"};
    auto offset = co_await EvaluateExpression(Member(args, "offset"), context, depth + 1);
    if (const auto* failure = std::get_if<FunctionError>(&offset)) co_return *failure;
    const auto index = static_cast<double>(*context.index) + std::get<Json>(offset).Number().value_or(0);
    if (!std::isfinite(index)) co_return ExpressionError("Template index is outside the numeric range");
    co_return Json(index);
  }
  const auto catalog_id = CatalogId(call, context);
  const auto* catalog = FindCatalog(*this, context, catalog_id);
  if (!catalog) co_return InvalidCall("Unknown function catalog");
  const auto& schema = FunctionSchema(*catalog, name);
  if (schema.IsNull()) co_return InvalidCall("Unknown catalog function");
  if (const auto authorization = CheckCaller(schema, context)) co_return *authorization;
  if (const auto error = Validate(call, schema, catalog->definition)) co_return InvalidCall(error->message);
  if (context.origin == FunctionOrigin::Agent) {
    if (const auto error = CheckStaticCalls(*this, args, context, depth + 1)) co_return *error;
  }
  const auto* definition = ArgumentSchema(schema);
  Json::Object evaluated;
  for (const auto& [key, value] : Members(args)) {
    auto argument = co_await EvaluateExpression(value, context, depth + 1);
    if (const auto* failure = std::get_if<FunctionError>(&argument)) co_return *failure;
    auto resolved = std::get<Json>(std::move(argument));
    evaluated.emplace(key, std::move(resolved));
  }
  Json arguments = NormalizeArgument(Json(std::move(evaluated)), definition);
  if (definition) {
    if (const auto error = Validate(arguments, *definition, catalog->definition, nullptr, true)) {
      co_return InvalidCall(error->message);
    }
  }
  if (name == "formatString" && catalog->id == String(Member(BasicSchema(), "catalogId"))) {
    context.catalog_id = catalog_id;
    co_return co_await Interpolate(shared_from_this(), DisplayText(Member(arguments, "value")), context, depth);
  }
  const auto found = catalog->implementations.functions.find(name);
  if (found == catalog->implementations.functions.end()) {
    if (context.origin == FunctionOrigin::Agent) co_return InvalidCall("Catalog function has no renderer implementation");
    auto result = co_await RequestAgent(shared_from_this(), context, catalog_id, std::string(name), std::move(arguments));
    result = CheckReturn(schema, std::move(result));
    if (context.agent_call_id && std::holds_alternative<Json>(result)) context.agent_call_id->reset();
    co_return result;
  }
  FunctionContext function_context{context.origin, catalog_id,
      context.surface ? std::optional(context.surface->id) : std::nullopt,
      context.instance ? std::optional(context.instance->component_id) : std::nullopt,
      context.function_call_id, context.user_activated};
  try {
    auto execution = found->second(function_context, arguments);
    if (auto* result = std::get_if<FunctionResult>(&execution)) co_return CheckReturn(schema, std::move(*result));
    auto result = co_await std::get<Task<FunctionResult>>(std::move(execution));
    co_return CheckReturn(schema, std::move(result));
  } catch (const std::exception&) {
    co_return FunctionError{"EXECUTION_ERROR", "Renderer function failed"};
  }
}

ResolvedValue SessionState::ResolveComponentValue(
    std::shared_ptr<const ComponentInstance> instance, const Json* expression, FunctionOrigin origin, bool boolean) {
  if (!expression) return {};
  auto context = ContextFor(*this, std::move(instance), origin);
  if (!HasFunction(*expression)) {
    auto result = Immediate(*expression, context);
    if (boolean && result.status == ResolutionStatus::Ready) result.value = Json(CoerceBoolean(result.value));
    return result;
  }
  Json::Array fingerprint{Json(context.instance->mount_key), Json(static_cast<std::int64_t>(origin)), *expression,
                          Json(context.catalog_id)};
  Json::Array allowed;
  for (const auto& id : context.catalogs) allowed.emplace_back(id);
  fingerprint.emplace_back(std::move(allowed));
  ReadDependencies(*expression, context, fingerprint);
  const auto key = Json(std::move(fingerprint)).ToJson();
  const auto generation = context.surface->generation;
  auto& entries = evaluations[generation];
  if (const auto found = entries.find(key); found != entries.end()) {
    if (!found->second.result) return {ResolutionStatus::Pending, {}};
    if (const auto* result = std::get_if<Json>(&*found->second.result)) {
      return {ResolutionStatus::Ready, boolean ? Json(CoerceBoolean(*result)) : *result};
    }
    return {ResolutionStatus::Failed, {}};
  }
  const auto limit = 2 * options.limits.maximum_components_per_surface;
  if (entries.size() >= limit) {
    const auto settled = std::ranges::find_if(entries, [](const auto& entry) { return entry.second.result.has_value(); });
    if (settled == entries.end()) return {ResolutionStatus::Failed, {}};
    entries.erase(settled);
  }
  auto& entry = entries[key];
  ++evaluation_sequence;
  context.agent_call_id = std::make_shared<std::optional<std::string>>();
  entry.start = [weak = weak_from_this(), key, expression = *expression, context = std::move(context), generation] {
    const auto session = weak.lock();
    if (!session || session->closed) return;
    const auto surface = session->evaluations.find(generation);
    if (surface == session->evaluations.end()) return;
    const auto found = surface->second.find(key);
    if (found == surface->second.end()) return;
    found->second.work.task = session->owner.Launch(PublishEvaluation(session, key, expression, context));
    found->second.work.timeout = session->owner.Launch(
        EvaluationTimeout(weak, key, context, session->options.limits.function_timeout));
  };
  return {ResolutionStatus::Pending, {}};
}

void SessionState::StartEvaluations() {
  std::vector<std::function<void()>> pending;
  for (auto& [generation, entries] : evaluations) {
    for (auto& [key, entry] : entries) {
      if (entry.start) pending.push_back(std::move(entry.start));
    }
  }
  for (auto& start : pending) start();
}

CheckState SessionState::Checks(std::shared_ptr<const ComponentInstance> instance) {
  CheckState state;
  for (const auto& check : Elements(Member(instance->definition->value, "@checks"))) {
    const auto result = ResolveComponentValue(instance, check.Find("condition"), FunctionOrigin::Check);
    if (result.status == ResolutionStatus::Pending) {
      state.pending = true;
      continue;
    }
    const auto& value = result.value;
    CheckResult entry{.valid = value.Boolean().value_or(Member(value, "valid").Boolean().value_or(false)),
                      .code = DisplayText(Member(value, "code")),
                      .message = DisplayText(Member(value, "message")), .severity = "error"};
    if (const auto* severity = Member(value, "severity").String();
        severity && (*severity == "info" || *severity == "warning")) entry.severity = *severity;
    if (!entry.valid && entry.message.empty()) entry.message = DisplayText(Member(check, "message"));
    state.results.push_back(std::move(entry));
  }
  return state;
}

void SessionState::InvokeAction(std::shared_ptr<const ComponentInstance> instance, Path action_path) {
  auto current = Refresh(*instance);
  if (!current) return;
  const auto checks = Checks(current);
  StartEvaluations();
  if (!checks.CanActivate()) return;
  const auto* original = Lookup(instance->definition->value, action_path);
  const auto* action = Lookup(current->definition->value, action_path);
  if (!original || !action || *original != *action) return;
  auto context = ContextFor(*this, current, FunctionOrigin::Action);
  const auto& event = Member(*action, "event");
  if (!event.IsNull() && !HasFunction(event)) {
    const auto values = Immediate(Member(event, "context"), context);
    const auto message = Immediate(Member(event, "userMessage"), context);
    if (values.status == ResolutionStatus::Failed || message.status == ResolutionStatus::Failed) {
      ActionFailure(*this, context, ExpressionError("Action contains an invalid binding"));
    } else {
      EmitAction(*this, context, event, values.value, message.value);
    }
    return;
  }
  std::optional<Task<FunctionResult>> started;
  const auto& call = Member(*action, "functionCall");
  const auto& args = Member(call, "args");
  if (const auto* catalog = FindCatalog(*this, context, CatalogId(call, context)); catalog && !HasFunction(args)) {
    const auto name = CallName(call);
    const auto found = catalog->implementations.functions.find(name);
    const auto& schema = FunctionSchema(*catalog, name);
    if (found != catalog->implementations.functions.end() &&
        Member(schema, "requiresUserActivation").Boolean().value_or(false)) {
      context.user_activated = true;
      auto values = Immediate(args, context);
      if (values.status == ResolutionStatus::Failed || Validate(call, schema, catalog->definition)) {
        ActionFailure(*this, context, InvalidCall("Invalid activated function arguments"));
        return;
      }
      const auto* definition = ArgumentSchema(schema);
      Json resolved = NormalizeArgument(values.value.IsNull() ? Json(Json::Object{}) : values.value, definition);
      if (definition && Validate(resolved, *definition, catalog->definition, nullptr, true)) {
        ActionFailure(*this, context, InvalidCall("Invalid activated function arguments"));
        return;
      }
      try {
        auto execution = found->second({.origin = FunctionOrigin::Action, .catalog_id = catalog->id,
                                       .surface_id = current->surface->id, .component_id = current->component_id,
                                       .user_activated = true}, resolved);
        if (const auto* result = std::get_if<FunctionResult>(&execution)) {
          auto outcome = CheckReturn(schema, *result);
          if (const auto* failure = std::get_if<FunctionError>(&outcome)) ActionFailure(*this, context, *failure);
          return;
        }
        started = std::get<Task<FunctionResult>>(std::move(execution));
      } catch (const std::exception&) {
        ActionFailure(*this, context, {"EXECUTION_ERROR", "Activated renderer function failed"});
        return;
      }
    }
  }
  context.user_activated = false;
  const auto id = ++next_call;
  auto& tasks = action_tasks[current->surface->generation];
  if (tasks.size() >= options.limits.maximum_pending_calls) {
    ActionFailure(*this, context, {"EXECUTION_ERROR", "Action limit exceeded"});
    return;
  }
  context.agent_call_id = std::make_shared<std::optional<std::string>>();
  tasks.emplace(id, TaskWork{
      owner.Launch(FinishAction(shared_from_this(), id, *action, context, std::move(started))),
      owner.Launch(ActionTimeout(weak_from_this(), id, context, options.limits.function_timeout)),
  });
}

void SessionState::BeginRendererCall(const Json& envelope, const Names& allowed) {
  const auto id = std::string(String(Member(envelope, "functionCallId")));
  const auto surface_id = String(Member(envelope, "surfaceId"));
  const auto surface = FindSurface(surface_id);
  if (id.empty() || renderer_calls.contains(id) || renderer_calls.size() >= options.limits.maximum_pending_calls ||
      (envelope.Find("surfaceId") && !surface)) {
    Send(RendererResponse(id, InvalidCall("Invalid, duplicate, or over-limit renderer function call")), surface_id);
    return;
  }
  EvaluationContext context{.surface = surface, .catalogs = allowed, .origin = FunctionOrigin::Agent,
                            .function_call_id = id};
  const auto& call = Member(envelope, "callFunction");
  auto& pending = renderer_calls[id];
  if (surface) pending.generation = surface->generation;
  pending.task = owner.Launch(DispatchRendererCall(shared_from_this(), id, call, context));
  pending.timeout = owner.Launch(RendererTimeout(weak_from_this(), id, std::string(surface_id),
                                                options.limits.function_timeout));
}

bool SessionState::CompleteAgentCall(std::string_view id, FunctionResult result) {
  const auto found = agent_calls.find(id);
  if (found == agent_calls.end()) return false;
  auto completion = found->second.completion;
  found->second.timeout.Cancel();
  agent_calls.erase(found);
  completion.Complete(std::move(result));
  return true;
}

} // namespace huxerui::a2ui::detail
