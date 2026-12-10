#if defined(HUXERUI_A2UI_PREVIEW_MODULES)
import std;
import A2UI;
#else
#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <huxerui/huxerui.h>
#include <huxerui/a2ui.h>
#endif

namespace {

using namespace huxerui;
using namespace std::chrono_literals;
namespace a2ui = huxerui::a2ui;
using a2ui::JsonValue;

constexpr std::string_view surface_id = "studio_visit";
constexpr std::string_view visit_times[] = {
  "Tuesday, 10:00 AM",
  "Thursday, 2:00 PM",
  "Friday, 11:30 AM",
};

constexpr auto create_visit = R"({
  "version":"1.0",
  "createSurface":{
    "surfaceId":"studio_visit",
    "catalogId":"urn:huxerui:a2ui:preview",
    "sendDataModel":true,
    "dataModel":{"name":"Alex","status":""},
    "components":[
      {"id":"root","component":"VisitCard","variant":"booking","children":["title","intro","loading"]},
      {"id":"title","component":"Text","text":"Book a studio visit","variant":"title"},
      {"id":"intro","component":"Text","text":"Pick a time that works for you. Each visit takes about 30 minutes."},
      {"id":"loading","component":"Text","text":"Checking available times…","variant":"secondary"}
    ]
  }
})";

constexpr auto show_form = R"({
  "version":"1.0",
  "updateComponents":{
    "surfaceId":"studio_visit",
    "components":[
      {"id":"root","component":"VisitCard","variant":"booking",
        "children":["title","intro","time_picker","visitor","status","reserve"]},
      {"id":"time_picker","component":"TimePicker","options":{"@path":"/availability/times"},
        "value":{"@path":"/availability/time"}},
      {"id":"visitor","component":"NameField","value":{"@path":"/name"}},
      {"id":"status","component":"Text","text":{"@path":"/status"},"variant":"secondary"},
      {"id":"reserve","component":"ActionButton","variant":"primary","label":"Reserve visit",
        "enabled":{"@path":"/availability/canReserve"},"action":{"event":{"name":"reserve_visit",
          "context":{"name":{"@path":"/name"},"time":{"@path":"/availability/time"}}}}}
    ]
  }
})";

constexpr auto show_confirmation = R"({
  "version":"1.0",
  "updateComponents":{
    "surfaceId":"studio_visit",
    "components":[
      {"id":"root","component":"VisitCard","variant":"confirmation",
        "children":["confirmed","confirmed_time","guest","arrival"]},
      {"id":"confirmed","component":"Text","text":"Your visit is reserved","variant":"title"},
      {"id":"guest","component":"Text","text":{"@path":"/confirmation/guest"}},
      {"id":"confirmed_time","component":"Text","text":{"@path":"/confirmation/time"},"variant":"emphasized"},
      {"id":"arrival","component":"Text","text":"Please check in at the studio reception five minutes early.","variant":"secondary"}
    ]
  }
})";

constexpr auto delete_visit = R"({"version":"1.0","deleteSurface":{"surfaceId":"studio_visit"}})";

/// @brief Defines the preview palette and its control appearances.
/// @return A theme inherited by the application chrome and the A2UI surface.
ThemeDefinition PreviewTheme() {
  auto theme = FlatLightThemeSpec();
  auto& colors = theme.colors;
  colors.primary = Color::Rgb(21, 94, 82);
  colors.primary_container = Color::Rgb(230, 244, 237);
  colors.on_primary_container = Color::Rgb(18, 76, 66);
  colors.background = Color::Rgb(245, 247, 241);
  colors.surface_container = Color::Rgb(240, 243, 237);
  colors.surface_container_high = Color::Rgb(233, 239, 231);
  colors.on_surface = Color::Rgb(22, 42, 37);
  colors.on_surface_variant = Color::Rgb(74, 96, 88);
  colors.outline = Color::Rgb(211, 222, 213);
  theme.typography.body_medium = 15.0F;
  theme.typography.label_large = 13.0F;
  theme.typography.title_large = 31.0F;
  theme.shapes.medium = 10.0F;
  theme.shapes.large = 16.0F;
  theme.shapes.extra_large = 22.0F;
  theme.interactions.focus_ring.color = colors.primary;

  auto button = ButtonStyle::Default();
  button.background = colors.surface_container_high;
  button.label_style = {Font::System(13.0F).WithWeight(FontWeight::SemiBold), colors.on_surface};
  button.disabled_background = colors.surface_container;
  button.disabled_label = colors.on_surface_variant;
  button.minimum_height = 36.0F;
  button.padding = EdgeInsets::Symmetric(14.0F, 8.0F);
  button.corner_radii = CornerRadii{theme.shapes.medium};

  auto chip = ChipStyle::Default();
  chip.background = colors.surface_container_low;
  chip.label_style = {Font::System(13.0F).WithWeight(FontWeight::SemiBold), colors.on_surface};
  chip.selected_background = colors.primary_container;
  chip.selected_label = colors.on_primary_container;
  chip.border = {colors.outline};
  chip.selected_border = Border{colors.primary, 1.5F};
  chip.minimum_height = 44.0F;
  chip.padding = EdgeInsets::Symmetric(14.0F, 9.0F);
  chip.corner_radii = CornerRadii{theme.shapes.medium};

  auto field = TextFieldStyle::Default();
  field.variant = TextFieldVariant::Outlined;
  field.show_label = false;
  field.outlined = {
    .background = colors.surface_container_low,
    .border = colors.outline,
    .hovered_border = colors.on_surface_variant,
    .focused_border = colors.primary,
    .corner_radii = CornerRadii{theme.shapes.medium},
    .minimum_height = 44.0F,
  };
  field.text_style = {Font::System(15.0F), colors.on_surface};
  field.selection = Color::Rgb(21, 94, 82, 0.24F);
  field.caret = colors.primary;
  field.composition = colors.primary;
  field.padding = EdgeInsets::Symmetric(14.0F, 10.0F);

  ThemeDefinition definition(theme);
  definition.Set(button).Set(chip).Set(field).Set(DividerStyle{colors.outline});
  return definition;
}

/// @brief Reads a JSON string when it is present.
/// @param value Value to inspect.
/// @return The stored text or an empty string view.
std::string_view ReadString(const JsonValue& value) {
  const auto* text = value.String();
  return text ? std::string_view(*text) : std::string_view{};
}

/// @brief Renders the card declared by the simulated Agent.
/// @param context Catalog context for the card and its children.
/// @return A themed container built from the declared child slots.
[[huxerui::composable]]
View VisitCard(const a2ui::ComponentContext& context) {
  const auto& theme = UseTheme();
  const auto variant = context.Property("/variant");
  const bool confirmed = ReadString(variant.value) == "confirmation";
  const auto children = context.Children("/children");
  Views views;
  for (std::size_t index = 0; index < children.Size(); ++index) views.Add(children.Build(index));
  return context.WithAccessibility(Column{std::move(views)}.With(
      Background{confirmed ? theme.colors.primary_container : theme.colors.surface},
      Border{theme.colors.outline}, CornerRadius(theme.shapes.extra_large), Padding(26.0F), Spacing(16.0F),
      CrossAlign{CrossAxisAlignment::Stretch}));
}

/// @brief Maps catalog text variants to the preview's typography and palette.
/// @param context Catalog context for the text and its optional variant.
/// @return Styled text, or an empty view when no text is available.
[[huxerui::composable]]
View VisitText(const a2ui::ComponentContext& context) {
  const auto& theme = UseTheme();
  const auto value = context.Property("/text");
  const auto label = ReadString(value.value);
  if (label.empty()) return {};
  const auto style = context.Property("/variant");
  const auto variant = ReadString(style.value);
  if (variant == "title") {
    return context.WithAccessibility(Text(std::string(label), TextRole::Title)
        .Style({Font::System(theme.typography.title_large).WithWeight(FontWeight::Bold), theme.colors.on_surface})
        .With(Semantics{.role = SemanticRole::Heading, .heading_level = 2}));
  }
  if (variant == "emphasized") {
    return context.WithAccessibility(Text(std::string(label))
        .Style({Font::System(21.0F).WithWeight(FontWeight::SemiBold), theme.colors.on_primary_container}));
  }
  const bool secondary = variant == "secondary";
  return context.WithAccessibility(Text(std::string(label), secondary ? TextRole::Label : TextRole::Body)
      .Style({Font::System(secondary ? theme.typography.label_large : theme.typography.body_medium),
              theme.colors.on_surface_variant}));
}

/// @brief Builds the shared visual label for a section of the preview.
/// @param label Text that identifies the section.
/// @param theme Inherited preview theme.
/// @return The label with themed type and foreground.
Text SectionLabel(std::string_view label, const ThemeSpec& theme) {
  return Text(std::string(label), TextRole::Label)
      .Style({Font::System(theme.typography.label_large).WithWeight(FontWeight::SemiBold), theme.colors.on_surface});
}

/// @brief Renders the editable visitor name while preserving active text composition.
/// @param context Resolved field and its write operation.
/// @return The labeled, controlled HuxerUI text field.
[[huxerui::composable]]
View NameField(const a2ui::ComponentContext& context) {
  const auto& theme = UseTheme();
  const auto binding = context.BindValue("/value");
  const auto text = std::string(ReadString(binding.value.value));
  auto editor = UseState(TextEditingValue::FromText(text));
  const TextEditingValue& previous = editor;
  auto field = context.WithAccessibility(TextField(previous.text == text ? previous : TextEditingValue::FromText(text))
      .Label("Visitor name")
      .OnChanged([editor, write = binding.write](const TextEditingValue& next) {
        if (write && write(JsonValue(next.text))) editor = next;
      }));
  return Column{SectionLabel("Visitor name", theme), std::move(field)}
      .With(Spacing(7.0F), CrossAlign{CrossAxisAlignment::Stretch});
}

/// @brief Builds a controlled collection of available visit times.
/// @param context Catalog context for the options and selected time.
/// @return A picker whose selection updates the surface data model.
[[huxerui::composable]]
View TimePickerView(const a2ui::ComponentContext& context) {
  const auto& theme = UseTheme();
  const auto available = context.Property("/options");
  const auto* options = available.value.Elements();
  if (!options || options->empty()) return {};
  const auto binding = context.BindValue("/value");
  Views chips;
  for (const auto& option : *options) {
    const auto time = std::string(ReadString(option));
    chips.Add(Chip(time, option == binding.value.value)
        .OnChanged([write = binding.write, option](bool selected) {
          if (selected && write) write(option);
        })
        .With(Enabled{static_cast<bool>(binding.write)})
        .Key(time));
  }
  return context.WithAccessibility(Column{
    SectionLabel("Available times", theme),
    Flow{std::move(chips)}.With(Spacing(8.0F)),
  }.With(Spacing(7.0F)));
}

/// @brief Applies the requested catalog variant to a renderer action.
/// @param context Catalog context for the style, label, and bound action.
/// @return A themed button that emits an A2UI user action when enabled.
[[huxerui::composable]]
View ActionButton(const a2ui::ComponentContext& context) {
  const auto& theme = UseTheme();
  auto style = UseEnvironment<ButtonStyle>();
  const auto action = context.BindAction("/action");
  const auto label = context.Property("/label");
  const auto enabled = context.Property("/enabled").value.Boolean().value_or(false);
  const auto variant = context.Property("/variant");
  auto button = context.WithAccessibility(Button(std::string(ReadString(label.value)))
      .OnClick(action.invoke)
      .With(Enabled{action.enabled && enabled}));
  if (ReadString(variant.value) != "primary") return button;
  style.background = theme.colors.primary;
  style.label_style = {Font::System(14.0F).WithWeight(FontWeight::SemiBold), theme.colors.on_primary};
  style.minimum_height = 46.0F;
  return Theme(ThemeDefinition{}.Set(style), std::move(button));
}

/// @brief Builds the application catalog used by the preview's simulated Agent.
/// @return An immutable catalog ready for registration.
a2ui::Catalog PreviewCatalog() {
  auto definition = JsonValue::Parse(R"({
    "protocolVersion":"1.0",
    "catalogId":"urn:huxerui:a2ui:preview",
    "components":{
      "VisitCard":{
        "type":"object","properties":{
          "component":{"const":"VisitCard"},
          "variant":{"enum":["booking","confirmation"]},
          "children":{"$ref":"common_types.json#/$defs/ChildList"}
        },"required":["component","children"]
      },
      "Text":{
        "type":"object","properties":{
          "component":{"const":"Text"},
          "text":{"$ref":"common_types.json#/$defs/DynamicString"},
          "variant":{"enum":["title","secondary","emphasized"]}
        },"required":["component","text"]
      },
      "NameField":{
        "type":"object","properties":{
          "component":{"const":"NameField"},
          "value":{"$ref":"common_types.json#/$defs/DynamicString"}
        },"required":["component","value"]
      },
      "TimePicker":{
        "type":"object","properties":{
          "component":{"const":"TimePicker"},
          "options":{"$ref":"common_types.json#/$defs/DynamicStringList"},
          "value":{"$ref":"common_types.json#/$defs/DynamicString"}
        },"required":["component","options","value"]
      },
      "ActionButton":{
        "type":"object","properties":{
          "component":{"const":"ActionButton"},
          "variant":{"enum":["default","primary"]},
          "label":{"$ref":"common_types.json#/$defs/DynamicString"},
          "enabled":{"$ref":"common_types.json#/$defs/DynamicBoolean"},
          "action":{"$ref":"common_types.json#/$defs/Action"}
        },"required":["component","label","action"]
      }
    }
  })");
  auto result = a2ui::Catalog::Create(std::move(definition), {.components = {
    {"VisitCard", VisitCard},
    {"Text", VisitText},
    {"NameField", NameField},
    {"TimePicker", TimePickerView},
    {"ActionButton", ActionButton},
  }});
  if (!result.catalog) throw std::runtime_error(result.diagnostics.front().message);
  return *result.catalog;
}

/// @brief Owns one local preview conversation and its simulated transport.
struct VisitPreview : std::enable_shared_from_this<VisitPreview> {
  /// @brief Creates a preview conversation scoped to the application.
  /// @param owner Task scope for the simulated transport.
  explicit VisitPreview(TaskScope owner) : tasks(std::move(owner)) {}

  TaskScope tasks;
  std::optional<a2ui::RendererSession> session;
  std::optional<a2ui::RendererCapabilities> capabilities;
  State<std::string> transcript{""};
  State<std::string> diagnostic{""};
  TaskHandle exchange;
  bool reserving = false;

  /// @brief Adds an envelope to the optional message inspector.
  /// @param sender Endpoint that emitted the message.
  /// @param message Complete serialized envelope or transport metadata.
  void Record(std::string_view sender, std::string_view message) const {
    const std::string& previous = transcript;
    auto text = previous;
    if (!text.empty()) text += "\n\n";
    text.append(sender);
    text += '\n';
    text.append(message);
    transcript = std::move(text);
  }

  /// @brief Delivers one simulated Agent envelope through the public renderer.
  /// @param message Complete A2UI envelope.
  /// @return True if the renderer accepted the message.
  bool Deliver(std::string_view message) const {
    Record("Agent", message);
    const auto result = session->ReceiveMessage(message, *capabilities);
    diagnostic = result.accepted || result.diagnostics.empty() ? std::string{} : result.diagnostics.front().message;
    return result.accepted;
  }

  /// @brief Applies an A2UI data-model update to the preview surface.
  /// @param path JSON Pointer. Use "/" or the empty string to address the root model.
  /// @param value Replacement value. JSON null clears the addressed value.
  /// @return True if the renderer accepted the update.
  bool UpdateModel(std::string_view path, JsonValue value) const {
    const JsonValue payload(JsonValue::Object{
      {"surfaceId", JsonValue(surface_id)}, {"path", JsonValue(path)}, {"value", std::move(value)},
    });
    return Deliver(JsonValue(JsonValue::Object{
      {"version", JsonValue("1.0")}, {"updateDataModel", payload},
    }).ToJson());
  }

  /// @brief Completes the opening Agent response in transport order.
  /// @param weak Conversation receiving the stream.
  /// @return An application task for the remaining messages.
  static Task<void> StreamForm(std::weak_ptr<VisitPreview> weak) {
    co_await Delay(220ms);
    if (const auto preview = weak.lock(); !preview || !preview->Deliver(show_form)) co_return;
    co_await Delay(320ms);
    if (const auto preview = weak.lock()) {
      JsonValue::Array times;
      for (const auto time : visit_times) times.emplace_back(time);
      preview->UpdateModel("/availability", JsonValue(JsonValue::Object{
        {"time", JsonValue(visit_times[0])}, {"times", JsonValue(std::move(times))}, {"canReserve", JsonValue(true)},
      }));
    }
  }

  /// @brief Responds to the user's actual outbound reservation action.
  /// @param weak Conversation receiving the response.
  /// @param name Visitor name resolved from the action context.
  /// @param time Visit time resolved from the action context.
  /// @return An application task that confirms the booking or restores the form.
  static Task<void> Respond(std::weak_ptr<VisitPreview> weak, std::string name, std::string time) {
    if (const auto preview = weak.lock()) {
      preview->UpdateModel("/availability/canReserve", JsonValue(false));
      preview->UpdateModel("/status", JsonValue("Reserving your visit…"));
    }
    co_await Delay(420ms);
    const auto preview = weak.lock();
    if (!preview) co_return;
    preview->reserving = false;
    if (name.find_first_not_of(" \t\n\r") == std::string::npos ||
        std::ranges::find(visit_times, time) == std::ranges::end(visit_times)) {
      preview->UpdateModel("/status", JsonValue("Enter your name and select an available time."));
      preview->UpdateModel("/availability/canReserve", JsonValue(true));
      co_return;
    }
    if (preview->UpdateModel("/confirmation", JsonValue(JsonValue::Object{
          {"guest", JsonValue("Reserved for " + name)}, {"time", JsonValue(time)},
        }))) preview->Deliver(show_confirmation);
  }

  /// @brief Receives renderer output at the local simulated transport boundary.
  /// @param message Renderer envelope with optional data-model metadata.
  /// @return True when the local transport has accepted the message.
  bool OnMessage(a2ui::OutboundMessage message) {
    Record("Renderer", message.envelope.ToJson());
    if (message.renderer_data_model) Record("Renderer data model", message.renderer_data_model->ToJson());
    const auto* action = message.envelope.Find("action");
    const auto* kind = action ? action->Find("name") : nullptr;
    if (!kind || ReadString(*kind) != "reserve_visit" || reserving) return true;
    const auto* context = action->Find("context");
    const auto* name = context ? context->Find("name") : nullptr;
    const auto* time = context ? context->Find("time") : nullptr;
    reserving = true;
    exchange = tasks.Launch(Respond(weak_from_this(), name ? std::string(ReadString(*name)) : std::string{},
                                   time ? std::string(ReadString(*time)) : std::string{}));
    return true;
  }

  /// @brief Cancels the current exchange and replays the opening response on a fresh surface.
  void Start() {
    exchange.Cancel();
    reserving = false;
    if (!session->Surfaces().empty()) Deliver(delete_visit);
    transcript = "";
    if (Deliver(create_visit)) exchange = tasks.Launch(StreamForm(weak_from_this()));
  }

  /// @brief Cancels preview work and closes the renderer during teardown.
  void Close() {
    exchange.Cancel();
    session->Close();
  }
};

/// @brief Mounts the simulated conversation and optional message inspector.
/// @return The preview content within its inherited theme.
[[huxerui::composable]]
View Conversation() {
  const auto tasks = UseTaskScope();
  const auto& theme = UseTheme();
  auto state = UseState(std::shared_ptr<VisitPreview>{});
  auto show_messages = UseState(false);
  Lifecycle([tasks, state] {
    auto preview = std::make_shared<VisitPreview>(tasks);
    const auto weak = std::weak_ptr(preview);
    preview->session = a2ui::RendererSession::Create(tasks, {
      .catalogs = {{PreviewCatalog()}},
      .send_message = [weak](a2ui::OutboundMessage message) {
        const auto current = weak.lock();
        return current && current->OnMessage(std::move(message));
      },
      .on_diagnostic = [weak](a2ui::Diagnostic issue) {
        if (const auto current = weak.lock()) current->diagnostic = std::move(issue.message);
      },
    });
    preview->capabilities = preview->session->Capabilities();
    state = preview;
    preview->Start();
    return [preview] { preview->Close(); };
  });
  const std::shared_ptr<VisitPreview>& preview = state;
  if (!preview) return {};
  const bool inspecting = show_messages;
  const std::string& diagnostic = preview->diagnostic;
  return Column{
    Stack{
      Row{
        Column{
          Text("Studio visits", TextRole::Title)
              .Style({Font::System(20.0F).WithWeight(FontWeight::Bold), theme.colors.on_surface})
              .With(Semantics{.role = SemanticRole::Heading, .heading_level = 1}),
          Text("A2UI Preview · Local agent", TextRole::Label)
              .Style({Font::System(12.0F), theme.colors.on_surface_variant}),
        }.With(Grow{1.0F}, Spacing(3.0F)),
        Button(inspecting ? "Hide messages" : "Messages").OnClick([show_messages, inspecting] {
          show_messages = !inspecting;
        }),
        Button("Replay").OnClick([preview] { preview->Start(); }),
      }.With(Frame{.max_width = 680.0F}, Padding(EdgeInsets::Symmetric(24.0F, 17.0F)), Spacing(8.0F),
             CrossAlign{CrossAxisAlignment::Center}),
    }.With(Background{theme.colors.surface}, Align{HorizontalAlignment::Center, VerticalAlignment::Center}),
    Divider(),
    ScrollView(Stack{
      Column{
        Row{
          Spacer(),
          Text("Find me a time to visit the studio next week.")
              .Style({Font::System(14.0F), theme.colors.on_primary_container})
              .With(Background{theme.colors.primary_container}, CornerRadius(theme.shapes.large),
                    Padding(EdgeInsets::Symmetric(16.0F, 12.0F))),
        },
        Column{
          SectionLabel("Studio assistant", theme),
          a2ui::SurfaceView(*preview->session, surface_id),
        }.With(Spacing(8.0F), CrossAlign{CrossAxisAlignment::Stretch}),
        diagnostic.empty() ? View{} : Text(diagnostic)
            .Style({Font::System(theme.typography.body_medium), theme.colors.error}),
        inspecting ? SelectionArea(Text(preview->transcript).Style({
            Font::Monospace(12.0F), theme.colors.on_surface,
        })).With(Padding(16.0F), Background{theme.colors.surface}, Border{theme.colors.outline},
                 CornerRadius(theme.shapes.large)) : View{},
      }.With(Frame{.max_width = 680.0F}, Padding(EdgeInsets::Symmetric(24.0F, 25.0F)), Spacing(16.0F),
             CrossAlign{CrossAxisAlignment::Stretch}),
    }.With(Align{HorizontalAlignment::Center, VerticalAlignment::Start})).With(Grow{1.0F}),
  }.With(Background{theme.colors.background}, CrossAlign{CrossAxisAlignment::Stretch});
}

/// @brief Installs the preview's theme for the chrome and rendered surfaces.
/// @return The themed application root.
View App() {
  return Theme(PreviewTheme(), Conversation());
}

} // namespace

const huxerui::Application application{
    App,
    {
        .window = {
            .title = "A2UI Preview",
            .initial_size = {760.0F, 620.0F},
        },
        .show_debug_overlay = false,
    }
};
