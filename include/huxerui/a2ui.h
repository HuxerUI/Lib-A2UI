#pragma once

/// @file
/// @brief A2UI 1.0 renderer, catalog registration, and hosted HuxerUI surfaces.
///
/// Include <huxerui/a2ui.h> and link HuxerUI::A2UI, or import the huxerui.a2ui module. Register the catalogs shared with
/// the Agent, advertise their capability metadata through RendererCapabilities::Metadata(), and deliver complete
/// envelopes in transport order.
/// The host owns message framing and delivery. Use SurfaceView() to place a surface in the application View tree.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <huxerui/data.h>
#include <huxerui/resource.h>
#include <huxerui/task.h>
#include <huxerui/view.h>

namespace huxerui::a2ui {

namespace detail {
struct CatalogData;
struct CapabilityData;
struct ComponentInstance;
struct SessionState;
} // namespace detail

/// @brief An immutable, owning JSON value. Copies share storage.
///
/// Pointers from String(), Elements(), Members() and Find() borrow that storage. Keep an owning copy alive while
/// using a borrowed pointer.
class JsonValue final {
public:
  /// Ordered JSON elements.
  using Array = std::vector<JsonValue>;
  /// JSON members indexed by their case-sensitive UTF-8 names.
  using Object = std::map<std::string, JsonValue, std::less<>>;

  /// @brief Constructs JSON null.
  JsonValue() noexcept = default;

  /// @brief Constructs a JSON boolean.
  /// @param value Boolean value.
  explicit JsonValue(bool value);

  /// @brief Constructs a signed integer.
  /// @param value Integer preserved without floating-point conversion.
  explicit JsonValue(std::int64_t value);

  /// @brief Constructs an unsigned integer.
  /// @param value Integer preserved without floating-point conversion.
  explicit JsonValue(std::uint64_t value);

  /// @brief Constructs a JSON number.
  /// @param value Finite number.
  /// @throws std::invalid_argument If the number is not finite.
  explicit JsonValue(double value);

  /// @brief Constructs a JSON string.
  /// @param value UTF-8 text, copied into the value.
  /// @throws std::invalid_argument If the text is not valid UTF-8.
  explicit JsonValue(std::string_view value);

  /// @brief Constructs a JSON string from a C string.
  /// @param value Non-null, null-terminated UTF-8 text.
  /// @throws std::invalid_argument If the pointer is null or the text is not valid UTF-8.
  explicit JsonValue(const char* value);

  /// @brief Constructs a JSON array.
  /// @param values Ordered elements transferred into the value.
  explicit JsonValue(Array values);

  /// @brief Constructs a JSON object.
  /// @param members UTF-8 member names and their values.
  /// @throws std::invalid_argument If a member name is not valid UTF-8.
  explicit JsonValue(Object members);

  /// @brief Parses one complete JSON value.
  /// @param text UTF-8 JSON text.
  /// @param maximum_depth Maximum allowed container nesting.
  /// @return The parsed value.
  /// @throws std::invalid_argument If the text is malformed, contains duplicate keys, or exceeds the depth limit.
  static JsonValue Parse(std::string_view text, std::size_t maximum_depth = 128);

  /// @brief Serializes this value without insignificant whitespace.
  /// @return A UTF-8 JSON document.
  std::string ToJson() const;

  /// @brief Tests for JSON null.
  /// @return True for null.
  bool IsNull() const noexcept;

  /// @brief Reads a Boolean.
  /// @return The value if it is a Boolean.
  std::optional<bool> Boolean() const noexcept;

  /// @brief Reads a signed integer.
  /// @return The stored integer if it fits in std::int64_t, or no value for other JSON representations.
  std::optional<std::int64_t> SignedInteger() const noexcept;

  /// @brief Reads an unsigned integer.
  /// @return The stored integer if it fits in std::uint64_t, or no value for other JSON representations.
  std::optional<std::uint64_t> UnsignedInteger() const noexcept;

  /// @brief Reads a number as double, with the usual precision loss for large integers.
  /// @return The number if the value is numeric.
  std::optional<double> Number() const noexcept;

  /// @brief Borrows the stored string.
  /// @return The string, or null if the value is of a different type.
  const std::string* String() const noexcept;

  /// @brief Borrows the stored array.
  /// @return The array, or null if the value is of a different type.
  const Array* Elements() const noexcept;

  /// @brief Borrows the stored object.
  /// @return The object, or null if the value is of a different type.
  const Object* Members() const noexcept;

  /// @brief Looks up an object member.
  /// @param name Member name.
  /// @return The member, or nullptr if absent or this value is not an object.
  const JsonValue* Find(std::string_view name) const noexcept;

  /// @brief Compares JSON values structurally.
  /// Numeric values with different storage types compare equal when they represent the same number.
  /// @param other Value to compare.
  /// @return True if the values are equal.
  bool operator==(const JsonValue& other) const;

private:
  struct Storage;
  std::shared_ptr<const Storage> storage_;
};

/// @brief Local diagnostic with protocol identifiers when available.
struct Diagnostic {
  /// Machine-readable A2UI error code or local renderer diagnostic code.
  std::string code;
  /// Human-readable description suitable for logging or presentation.
  std::string message;
  /// Surface associated with the error, when available.
  std::optional<std::string> surface_id;
  /// Component definition associated with the error, when available.
  std::optional<std::string> component_id;
  /// Invocation associated with a function error, when available.
  std::optional<std::string> function_call_id;
  /// JSON Pointer to the offending field, when known.
  std::optional<std::string> path;
};

/// @brief Protocol failure returned by a function.
struct FunctionError {
  /// Machine-readable error code included in a function response.
  std::string code;
  /// Human-readable description of the function failure.
  std::string message;
};

/// @brief Context in which a catalog function was invoked.
enum class FunctionOrigin {
  Property, ///< Reactive component property.
  Check,    ///< Component validation condition.
  Action,   ///< Component activation or one of its expressions.
  Agent,    ///< Incoming Agent-to-renderer RPC.
};

/// @brief Information available to a local catalog function.
struct FunctionContext {
  /// Evaluation context used to enforce the declared caller policy.
  FunctionOrigin origin = FunctionOrigin::Property;
  /// Catalog that owns the invoked function.
  std::string catalog_id;
  /// Surface for this invocation, absent for a surface-independent Agent RPC.
  std::optional<std::string> surface_id;
  /// Source component definition when the call originated in a component.
  std::optional<std::string> component_id;
  /// Correlation identifier when executing an incoming RPC.
  std::optional<std::string> function_call_id;
  /// Whether the handler is executing on the activating input callback's stack.
  bool user_activated = false;
};

/// @brief Function return value or structured failure.
using FunctionResult = std::variant<JsonValue, FunctionError>;

/// @brief Immediate function result or its asynchronous SDK task.
using FunctionExecution = std::variant<FunctionResult, Task<FunctionResult>>;

/// @brief Executes validated arguments on the application thread.
///
/// Copy any context or arguments that the returned task needs before returning from the callback.
/// @param context Invocation origin and optional protocol identifiers.
/// @param arguments Resolved arguments, including schema defaults.
/// @return A result or an application-owned task. A void function returns JSON null.
using FunctionHandler = std::function<FunctionExecution(const FunctionContext& context, const JsonValue& arguments)>;

/// @brief Availability of a dynamic component property.
enum class ResolutionStatus {
  Ready,   ///< A value is available, including an explicit JSON null.
  Missing, ///< The property or its data-model path has not arrived.
  Pending, ///< An asynchronous expression is awaiting a result.
  Failed,  ///< Evaluation failed and the property has no usable value.
};

/// @brief Resolved property with an owning value. Ready JSON null is distinct from a missing property.
struct ResolvedValue {
  /// Whether evaluation has produced a usable value.
  ResolutionStatus status = ResolutionStatus::Missing;
  /// Evaluated JSON value when status is Ready, otherwise JSON null.
  JsonValue value;
};

/// @brief Current input value and optional write operation for a two-way binding.
struct ValueBinding {
  /// Current value and evaluation status at the time the binding was read.
  ResolvedValue value;
  /// Optional writer for a data-model binding. Invoke on the application thread with the proposed value.
  /// Returns true if accepted, including an unchanged value. Stale, invalid or over-limit writes return false.
  std::function<bool(JsonValue)> write;
};

/// @brief A checked action suitable for a HuxerUI activation handler.
struct ActionBinding {
  /// Current activation eligibility, including pending checks and blocking errors.
  bool enabled = false;
  /// Optional activation callback. Invoke from the control's activation handler on the application thread.
  /// It revalidates the instance and resolves arguments against the current model before dispatch.
  std::function<void()> invoke;
};

/// @brief Result of an individual catalog check.
struct CheckResult {
  /// Whether the check succeeded.
  bool valid = true;
  /// Machine-readable code supplied by the check, when present.
  std::string code;
  /// Check feedback, with the declared fallback message applied when available.
  std::string message;
  /// Effective severity. One of "error", "warning" or "info".
  std::string severity = "error";
};

/// @brief Validation output for the current component instance.
struct CheckState {
  /// Whether at least one check is awaiting an asynchronous result.
  bool pending = false;
  /// Results of the checks that have finished evaluating.
  std::vector<CheckResult> results;

  /// @brief Tests whether activation is permitted.
  /// @return True when no check is pending and no failed check has error severity.
  bool CanActivate() const;
};

/// @brief A snapshot of expanded child instances, suitable for a virtual item factory.
class ComponentChildren final {
public:
  /// @brief Returns the number of logical children.
  /// @return Child count, including references that are still waiting for their definitions.
  std::size_t Size() const noexcept;

  /// @brief Builds one child with its scoped HuxerUI identity.
  /// @param index Logical child index.
  /// @return The child declaration, or an empty View if the index is out of range or the child is unavailable.
  View Build(std::size_t index) const;

private:
  std::size_t size_ = 0;
  std::function<View(std::size_t)> build_;
  friend class ComponentContext;
};

/// @brief Resolved properties, children, and interactions of one catalog component instance.
///
/// Use in an application-thread component factory. Property pointers address fields in the component definition
/// such as "/value". A data binding inside the property resolves separately against the instance's model scope.
class ComponentContext final {
public:
  /// @brief Resolves a literal or dynamic property using the current instance scope.
  /// @param pointer JSON Pointer into the component definition.
  /// @return The value and evaluation status. An omitted property may use its schema default.
  ResolvedValue Property(std::string_view pointer) const;

  /// @brief Resolves a property and its write operation.
  /// @param pointer JSON Pointer to the property.
  /// @return Current value and a writer when the property is an `@path` binding.
  ValueBinding BindValue(std::string_view pointer) const;

  /// @brief Builds a single catalog-declared child reference.
  /// @param pointer JSON Pointer to the child slot.
  /// @return The child declaration, or an empty View if the slot is undeclared or its child is unavailable.
  View BuildChild(std::string_view pointer) const;

  /// @brief Expands a static or templated child list.
  /// @param pointer JSON Pointer to the child list.
  /// @return An owned snapshot for a virtual item factory. It is empty when the slot or its model data is unavailable.
  ComponentChildren Children(std::string_view pointer) const;

  /// @brief Evaluates or reads the component's validation checks.
  /// @return Current pending state and check results.
  CheckState Checks() const;

  /// @brief Resolves a component action for semantic activation.
  /// @param pointer JSON Pointer to an action property.
  /// @return An action handle with current activation eligibility, or an empty handle if no action is declared.
  ActionBinding BindAction(std::string_view pointer) const;

  /// @brief Applies A2UI accessibility attributes to the component's semantic owner.
  /// @param owner The actual control or container that should expose these attributes.
  /// @return The View with resolved overrides when the component declares `@accessibility`.
  View WithAccessibility(View owner) const;

  /// @brief Looks up component metadata, then the catalog component's default metadata.
  /// @param name Qualified extension name.
  /// @return The extension value if present.
  std::optional<JsonValue> Extension(std::string_view name) const;

private:
  explicit ComponentContext(std::shared_ptr<detail::ComponentInstance> instance);
  std::shared_ptr<detail::ComponentInstance> instance_;
  friend struct detail::SessionState;
};

/// @brief Builds a HuxerUI declaration during composition.
/// @param context Borrowed component state for this composition.
/// @return The component's View. Use ComponentContext::WithAccessibility() on its semantic owner.
using ComponentFactory = std::function<View(const ComponentContext& context)>;

/// @brief Implementations keyed by the component and function names in a catalog definition.
struct CatalogImplementations {
  /// Factories for all component names declared by the catalog.
  std::map<std::string, ComponentFactory, std::less<>> components;
  /// Handlers for the functions implemented by this renderer. Agent functions can be declared without a handler.
  std::map<std::string, FunctionHandler, std::less<>> functions;
};

struct CatalogBuildResult;

/// @brief Immutable, validated A2UI catalog with locally registered implementations.
class Catalog final {
public:
  /// @brief Validates one catalog definition and associates its local implementations.
  ///
  /// Schema references are resolved offline through JSON Pointers. Catalog registration rejects dynamic references.
  /// @param definition A2UI 1.0 catalog definition.
  /// @param implementations Component factories and local function handlers.
  /// @return The catalog on success, or diagnostics describing invalid registration.
  static CatalogBuildResult Create(JsonValue definition, CatalogImplementations implementations);

  /// @brief Returns the catalog's protocol identifier.
  /// @return The identifier used by A2UI messages. The view borrows the catalog's shared storage.
  std::string_view Id() const noexcept;

  /// @brief Returns the catalog definition for capability negotiation.
  /// @return An owning value containing the registered schema.
  JsonValue Definition() const;

private:
  explicit Catalog(std::shared_ptr<const detail::CatalogData> data);
  std::shared_ptr<const detail::CatalogData> data_;
  friend struct detail::SessionState;
};

/// @brief Result of compiling a catalog declaration.
struct CatalogBuildResult {
  /// Compiled catalog when registration succeeds.
  std::optional<Catalog> catalog;
  /// Registration errors when no catalog was produced.
  std::vector<Diagnostic> diagnostics;
};

/// @brief A media component request for a host-supplied playback view.
struct MediaRequest {
  /// Validated URI of the media source.
  Uri url;
  /// Optional validated video poster URI.
  std::optional<Uri> poster_url;
  /// Human-readable media description from the component.
  std::string description;
};

/// @brief Host integrations required to provide the full official Basic Catalog.
///
/// Supply all callbacks. URI validation checks syntax. Resource access, loading and playback policy belong to
/// the application. View factories run during composition and may return an empty View for unavailable media.
struct BasicCatalogServices {
  /// Starts an image load for a validated URI. The task returns an empty result when the image is unavailable.
  /// The component cancels the task when its source changes or the component unmounts.
  std::function<Task<std::optional<ImageVariant>>(Uri)> load_image;
  /// Looks up an icon by its Basic Catalog name during composition. Return no value for an unavailable icon.
  std::function<std::optional<ImageVariant>(std::string_view)> find_icon;
  /// Builds the application's audio playback view.
  std::function<View(const MediaRequest&)> build_audio_view;
  /// Builds the application's video playback view.
  std::function<View(const MediaRequest&)> build_video_view;
  /// Opens a validated URI on the activating input callback's stack. Return JSON null on success or a FunctionError.
  std::function<FunctionResult(const Uri&)> open_url;
  /// Locale used by Basic Catalog number, date, currency, and plural formatting.
  Locale locale = Locale::Default();
};

/// @brief Compiles the official Basic Catalog with HuxerUI components.
/// @param services Required image, icon, playback, and URL handlers.
/// @return The Basic Catalog on success, or diagnostics if a required callback is missing or registration fails.
CatalogBuildResult MakeBasicCatalog(BasicCatalogServices services);

/// @brief Registers a catalog and selects how it is advertised to peers.
struct CatalogRegistration {
  /// Compiled catalog that can be selected by the renderer.
  Catalog catalog;
  /// Advertises the schema inline when the peer accepts inline catalogs. Otherwise this catalog is omitted.
  bool advertise_inline = false;
};

/// @brief Per-turn or connection-level capability selection.
struct CapabilityOptions {
  /// Available catalog identifiers. An absent selection advertises all eligible registrations.
  std::optional<std::vector<std::string>> catalog_ids;
  /// Set when the Agent's capability metadata accepts inline definitions.
  bool peer_accepts_inline_catalogs = false;
};

/// @brief Immutable capability declaration and its associated catalog selection.
class RendererCapabilities final {
public:
  /// @brief Returns the JSON value for the transport's a2uiRendererCapabilities metadata.
  /// @return The negotiated capability declaration.
  JsonValue Metadata() const;

private:
  explicit RendererCapabilities(std::shared_ptr<const detail::CapabilityData> data);
  std::shared_ptr<const detail::CapabilityData> data_;
  friend class RendererSession;
};

/// @brief Result of accepting one inbound envelope. RPC completion is delivered separately.
struct ReceiveResult {
  /// Whether the envelope was accepted for processing. An accepted RPC can still return a function error.
  bool accepted = false;
  /// Synchronous diagnostics for a rejected envelope.
  std::vector<Diagnostic> diagnostics;
};

/// @brief Message and optional model metadata for the session's Agent.
struct OutboundMessage {
  /// Protocol envelope to deliver to the Agent.
  JsonValue envelope;
  /// Optional a2uiRendererDataModel transport metadata for the surface that requested synchronization.
  std::optional<JsonValue> renderer_data_model;
};

/// @brief Work and storage limits for one session.
///
/// All limits must be positive. RendererSession::Create() validates the limits before accepting any messages.
struct RendererLimits {
  /// Maximum UTF-8 byte size of one inbound envelope.
  std::size_t maximum_message_bytes = 1024 * 1024;
  /// Maximum JSON nesting, number of model path tokens and expression recursion depth. At most 256.
  std::size_t maximum_json_depth = 96;
  /// Maximum number of active surfaces.
  std::size_t maximum_surfaces = 64;
  /// Maximum number of component definitions stored for one surface.
  std::size_t maximum_components_per_surface = 4096;
  /// Maximum items in one child list. Longer static lists are rejected and template expansion is capped.
  std::size_t maximum_children_per_list = 4096;
  /// Maximum component depth with the root counted as one. At most 256.
  std::size_t maximum_component_depth = 96;
  /// Maximum pending calls in each RPC direction and maximum pending actions per surface.
  std::size_t maximum_pending_calls = 64;
  /// Maximum serialized bytes in one surface model and maximum bytes in one interpolated string.
  std::size_t maximum_model_bytes = 2 * 1024 * 1024;
  /// Timeout for asynchronous evaluations, actions and function calls.
  std::chrono::milliseconds function_timeout{30000};
};

/// @brief Input to the optional host-supplied stable template key function.
struct TemplateItem {
  /// Surface that owns the template list.
  std::string surface_id;
  /// Component definition that declares the list.
  std::string component_id;
  /// Absolute JSON Pointer to the collection in the surface data model.
  std::string collection_path;
  /// Zero-based item position in the current collection.
  std::size_t index = 0;
  /// Current JSON value of the item.
  JsonValue value;
};

/// @brief Per-renderer catalog registration and host integration.
struct RendererOptions {
  /// Locally available catalogs. Catalog identifiers must be unique within the session.
  std::vector<CatalogRegistration> catalogs;
  /// Accepts an outbound envelope and its metadata on the application thread.
  /// Return true when the transport accepted it for delivery, or false when it could not be queued.
  std::function<bool(OutboundMessage)> send_message;
  /// Observes diagnostics raised outside ReceiveMessage(), on the application thread.
  std::function<void(Diagnostic)> on_diagnostic;
  /// Returns an identity that stays stable across reordering and is unique within the list.
  /// Called during composition. Missing or duplicate keys fall back to positional identity.
  std::function<std::optional<std::string>(const TemplateItem&)> template_item_key;
  /// Work and storage bounds checked when the session is created.
  RendererLimits limits;
};

/// @brief Current description of a created surface.
struct SurfaceInfo {
  /// Identifier used to mount or target the surface.
  std::string id;
  /// Surface-level catalog default when the Agent declared one.
  std::optional<std::string> catalog_id;
  /// Whether the root definition has arrived. Its descendants may still be pending.
  bool has_root = false;
  /// Surface metadata, or JSON null when absent.
  JsonValue metadata;
};

/// @brief Copyable handle to an A2UI session for one Agent.
///
/// Copies refer to the same session. Call session methods on the application thread. A host receiving transport
/// callbacks on another thread can post owning messages to the application thread with TaskScope::Post().
class RendererSession final {
public:
  /// @brief Creates a renderer during application initialization or later application work.
  /// @param owner Task scope that stays open while the renderer evaluates expressions and handles function calls.
  /// @param options Catalogs, host callbacks, and resource limits.
  /// @return A new session with no surfaces.
  /// @throws std::invalid_argument If limits or catalog registrations are invalid.
  static RendererSession Create(TaskScope owner, RendererOptions options);

  /// @brief Builds a capability declaration for the current peer or turn.
  /// @param options Catalog selection and the peer's inline catalog support.
  /// @return The capability declaration to advertise and pass back with matching inbound messages.
  RendererCapabilities Capabilities(CapabilityOptions options = {}) const;

  /// @brief Accepts one complete agent-to-renderer JSON envelope.
  ///
  /// Deliver envelopes in transport order. Rejected surface updates leave the current surface intact. A function
  /// request can complete later through RendererOptions::send_message.
  /// @param json UTF-8 message text with a single A2UI envelope.
  /// @param capabilities The declaration from this session that was advertised for the connection or turn.
  /// @return Acceptance and synchronous diagnostics.
  ReceiveResult ReceiveMessage(std::string_view json, const RendererCapabilities& capabilities) const;

  /// @brief Observes the current surfaces in identifier order.
  /// @return An owning snapshot suitable for app-level placement.
  std::vector<SurfaceInfo> Surfaces() const;

  /// @brief Prepares data-model metadata for a message initiated by the host.
  /// @param surface_ids Surfaces associated with the message.
  /// @return Metadata containing active surfaces that requested model synchronization, or no value.
  std::optional<JsonValue> DataModelMetadata(std::span<const std::string_view> surface_ids) const;

  /// @brief Completes a pending outbound Agent call after a transport delivery failure.
  /// @param function_call_id Identifier from the outbound call.
  /// @param error Transport failure to use as the invocation result.
  /// @return True if a pending call was completed, or false if the identifier is unknown or already settled.
  bool FailAgentCall(std::string_view function_call_id, FunctionError error) const;

  /// @brief Closes the session, retires its surfaces, and cancels pending work.
  ///
  /// Closing through any copy retires the shared session. Repeated calls have no effect.
  void Close() const;

private:
  explicit RendererSession(std::shared_ptr<detail::SessionState> state);
  std::shared_ptr<detail::SessionState> state_;
  friend View SurfaceView(RendererSession session, std::string_view surface_id);
};

/// @brief Declares the mounted view for one surface, including a surface expected to arrive later.
///
/// A surface belongs to the renderer session. Removing this View leaves the surface and its data model available
/// for remounting while the surface is active.
/// @param session Renderer session owning the surface.
/// @param surface_id Identifier used by the Agent.
/// @return A View that observes the surface and clears its content when the Agent deletes it or the session closes.
View SurfaceView(RendererSession session, std::string_view surface_id);

} // namespace huxerui::a2ui
