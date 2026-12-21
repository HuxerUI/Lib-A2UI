#if defined(HUXERUI_A2UI_PREVIEW_MODULES)
import std;
import A2UI;
#else
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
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

constexpr std::string_view surface_id = "design_review";
constexpr std::string_view meeting_times[] = {
  "Tue, Mar 16  ·  10:00 AM",
  "Thu, Mar 18  ·  2:00 PM",
  "Fri, Mar 19  ·  11:30 AM",
};

constexpr std::array meeting_days{16, 18, 19};
static_assert(meeting_days.size() == std::size(meeting_times));

constexpr auto create_meeting = R"({
  "version":"1.0",
  "createSurface":{
    "surfaceId":"design_review",
    "catalogId":"urn:huxerui:a2ui:preview",
    "sendDataModel":true,
    "dataModel":{"name":"Alex","status":"All times shown in Pacific time."},
    "components":[
      {"id":"root","component":"MeetingCard","variant":"booking","children":["title","intro","loading"]},
      {"id":"title","component":"Text","text":"Design review","variant":"title"},
      {"id":"intro","component":"Text","text":"30 minutes    /    Video call    /    Product team"},
      {"id":"loading","component":"Text","text":"Checking available times…","variant":"secondary"}
    ]
  }
})";

constexpr auto show_form = R"({
  "version":"1.0",
  "updateComponents":{
    "surfaceId":"design_review",
    "components":[
      {"id":"root","component":"MeetingCard","variant":"booking",
        "selection":{"@path":"/availability/time"},"children":["title","intro","time_picker","visitor","status","reserve"]},
      {"id":"time_picker","component":"TimePicker","options":{"@path":"/availability/times"},
        "value":{"@path":"/availability/time"}},
      {"id":"visitor","component":"NameField","value":{"@path":"/name"}},
      {"id":"status","component":"Text","text":{"@path":"/status"},"variant":"secondary"},
      {"id":"reserve","component":"ActionButton","variant":"primary","label":"Schedule meeting",
        "enabled":{"@path":"/availability/canReserve"},"action":{"event":{"name":"schedule_meeting",
          "context":{"name":{"@path":"/name"},"time":{"@path":"/availability/time"}}}}}
    ]
  }
})";

constexpr auto show_confirmation = R"({
  "version":"1.0",
  "updateComponents":{
    "surfaceId":"design_review",
    "components":[
      {"id":"root","component":"MeetingCard","variant":"confirmation",
        "selection":{"@path":"/confirmation/time"},"children":["confirmed","confirmed_time","guest","arrival"]},
      {"id":"confirmed","component":"Text","text":"Meeting confirmed","variant":"title"},
      {"id":"guest","component":"Text","text":{"@path":"/confirmation/guest"}},
      {"id":"confirmed_time","component":"Text","text":{"@path":"/confirmation/time"},"variant":"emphasized"},
      {"id":"arrival","component":"Text","text":"The calendar invitation includes a video link.","variant":"secondary"}
    ]
  }
})";

constexpr auto delete_meeting = R"({"version":"1.0","deleteSurface":{"surfaceId":"design_review"}})";

std::string_view ReadString(const JsonValue& value) {
  const auto* text = value.String();
  return text ? std::string_view(*text) : std::string_view{};
}

const auto navy = Color::Rgb(22, 36, 64), blue = Color::Rgb(40, 94, 216), mist = Color::Rgb(235, 241, 255);

View Caption(std::string name, float size, Color c, bool bold = true) {
  return Text(name).Style({Font::System(size).WithWeight(bold ? FontWeight::SemiBold : FontWeight::Regular), c});
}

View Centered(View v, float w, float h, Color bg, float r) {
  return Stack{v}.With(Frame{.width = w, .height = h}, Align{HorizontalAlignment::Center, VerticalAlignment::Center},
                       Background(bg), CornerRadius(r));
}

View Mark(bool done) {
  return Canvas([done](PaintContext& p, Size s) {
           float w = s.width;
           if (done) {
             Path path;
             path.MoveTo({w * .23f, w * .49f}).LineTo({w * .43f, w * .68f}).LineTo({w * .77f, w * .33f});
             p.StrokePath(path, Color::White(),
                          StrokeStyle{.width = 3, .cap = StrokeCap::Round, .join = StrokeJoin::Round});
           } else {
             for (int k = 0; k < 8; k++) {
               float a = k * .785398f, x = w * std::cos(a), y = w * std::sin(a);
               p.DrawLine({.5f * w + x * .115f, .5f * w + y * .115f}, {.5f * w + x * .31f, .5f * w + y * .31f},
                          Color::White(), StrokeStyle{.width = 2.6, .cap = StrokeCap::Round});
             }
           }
         })
      .With(Frame{.width = 36, .height = 36}, Background(done ? Color::Rgb(10, 154, 108) : blue),
            CornerRadius(done ? 18 : 11));
}

View Calendar(bool confirmed, std::string_view selected, bool compact) {
  int selected_day = 0;
  for (std::size_t i = 0; i < meeting_days.size(); ++i) {
    if (meeting_times[i] == selected)
      selected_day = meeting_days[i];
  }
  auto white = Color::White(), light = Color::Rgb(185, 201, 230);
  Views rows;
  constexpr std::string_view weekdays = "MTWTFSS";
  for (int week = -1; week < 5; ++week) {
    Views cells;
    for (int column = 0; column < 7; ++column) {
      const int day = week * 7 + column + 1;
      const bool selected_date = day > 0 && day == selected_day;
      const bool available = selected_day != 0 && std::ranges::find(meeting_days, day) != meeting_days.end();
      const bool active = available && (!confirmed || selected_date);
      const std::string label = week < 0 ? std::string(1, weekdays[column]) : day <= 31 ? std::to_string(day) : "";
      const auto foreground = active ? white : week < 0 ? light : Color::Rgb(163, 180, 209);
      const auto fill = selected_date ? blue : active ? Color::Rgb(48, 67, 103) : Color::Transparent();
      cells.Add(Centered(Caption(label, week < 0 ? 12 : 14, foreground, active), compact ? 30.f : 35.f, 35, fill, 10));
    }
    rows.Add(Row{std::move(cells)}.With(Spacing(6)));
  }
  return Column{Row{Caption("March", 22, white), Spacer(), Caption("2027", 16, light)}.With(
                    CrossAlign(CrossAxisAlignment::Center)),
                Column{std::move(rows)}.With(Spacing(6)),
                Row{Stack{}.With(Frame{.width = 9, .height = 9}, CornerRadius(5),
                                 Background(confirmed ? Color::Rgb(75, 225, 174) : Color::Rgb(114, 164, 255))),
                    Caption(confirmed      ? "Booking confirmed"
                            : selected_day ? "3 available times"
                                           : "Checking availability",
                            14, white)}
                    .With(Spacing(9), CrossAlign(CrossAxisAlignment::Center))}
      .With(Frame{.width = 337, .height = 408}, Padding(compact ? 14.f : 28.f), Spacing(25), Background(navy),
            CornerRadius(18), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View MeetingCard(const a2ui::ComponentContext& context) {
  bool confirmed = ReadString(context.Property("/variant").value) == "confirmation";
  auto children = context.Children("/children");
  Views views;
  if (confirmed) {
    views.Add(Spacer());
    views.Add(Row{Mark(true), Spacer()});
  }
  for (std::size_t i = 0; i < children.Size(); i++)
    views.Add(children.Build(i));

  if (confirmed)
    views.Add(Spacer());
  const bool wide = UseViewportClass() == ViewportClass::Expanded;
  const auto selection = context.Property("/selection");
  auto calendar = Calendar(confirmed, ReadString(selection.value), UseViewportClass() == ViewportClass::Compact);
  auto form = Column{std::move(views)}.With(Spacing(13), Frame{.width = 387, .height = 408},
                                            CrossAlign(CrossAxisAlignment::Stretch));
  View body = wide ? View(Row{std::move(calendar), std::move(form)}.With(Spacing(29)))
                   : View(Column{std::move(form), std::move(calendar)}.With(Spacing(18),
                                                                            CrossAlign(CrossAxisAlignment::Center)));
  return context.WithAccessibility(std::move(body).With(Padding(wide ? 22.f : 12.f), Background(Color::White()),
                                                        CornerRadius(24), Border{Color::Rgb(222, 227, 239)}));
}

[[huxerui::composable]]
View MeetingText(const a2ui::ComponentContext& context) {
  const auto& theme = UseTheme();
  const auto value = context.Property("/text");
  const auto label = ReadString(value.value);
  if (label.empty())
    return {};
  const auto style = context.Property("/variant");
  const auto variant = ReadString(style.value);
  if (variant == "title") {
    return context.WithAccessibility(
        Text(std::string(label), TextRole::Title)
            .Style({Font::System(24.f).WithWeight(FontWeight::Bold), theme.colors.on_surface})
            .With(Semantics{.role = SemanticRole::Heading, .heading_level = 2}));
  }
  if (variant == "emphasized") {
    return context.WithAccessibility(
        Text(std::string(label))
            .Style({Font::System(19.0F).WithWeight(FontWeight::SemiBold), Color::Rgb(27, 89, 204)}));
  }
  const bool secondary = variant == "secondary";
  return context.WithAccessibility(
      Text(std::string(label), secondary ? TextRole::Label : TextRole::Body)
          .Style({Font::System(secondary ? theme.typography.label_large : theme.typography.body_medium),
                  theme.colors.on_surface_variant}));
}

/// @brief Renders the editable attendee name while preserving active text composition.
/// @param context Resolved field and its write operation.
/// @return The labeled, controlled HuxerUI text field.
[[huxerui::composable]]
View NameField(const a2ui::ComponentContext& context) {
  const auto binding = context.BindValue("/value");
  const auto text = std::string(ReadString(binding.value.value));
  auto editor = UseState(TextEditingValue::FromText(text));
  const TextEditingValue& previous = editor;
  auto field = context.WithAccessibility(TextField(previous.text == text ? previous : TextEditingValue::FromText(text))
                                             .Label("Attendee")
                                             .OnChanged([editor, write = binding.write](const TextEditingValue& next) {
                                               if (write && write(JsonValue(next.text)))
                                                 editor = next;
                                             }));
  return field;
}

/// @brief Builds a controlled collection of available meeting times.
/// @param context Catalog context for the options and selected time.
/// @return A picker whose selection updates the surface data model.
[[huxerui::composable]]
View TimePickerView(const a2ui::ComponentContext& context) {
  const auto available = context.Property("/options");
  const auto* options = available.value.Elements();
  if (!options || options->empty())
    return {};
  const auto binding = context.BindValue("/value");

  Views chips;
  for (const auto& option : *options) {
    const auto time = std::string(ReadString(option));
    bool on = option == binding.value.value;
    chips.Add(Row{Centered(Stack{}.With(Frame{.width = 8, .height = 8}, Background(on ? blue : Color::Transparent()),
                                        CornerRadius(5)),
                           16, 16, Color::White(), 8)
                      .With(Border{on ? blue : Color::Rgb(174, 187, 208)}),
                  Caption(time, 14, on ? blue : navy, on), Spacer()}
                  .With(Padding(EdgeInsets::Symmetric(14, 10)), Frame{.height = 41}, Spacing(12),
                        CrossAlign(CrossAxisAlignment::Center), Background(on ? mist : Color::White()),
                        Border{on ? blue : Color::Rgb(220, 226, 238)}, CornerRadius(10),
                        Enabled{static_cast<bool>(binding.write)}, PointerCursor(PointerCursorKind::Hand),
                        Semantics{.role = SemanticRole::Button, .label = time})
                  .OnClick([write = binding.write, option] {
                    if (write)
                      write(option);
                  })
                  .Key(time));
  }
  return context.WithAccessibility(Column{std::move(chips)}.With(Spacing(7), CrossAlign(CrossAxisAlignment::Stretch)));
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
  auto button = context.WithAccessibility(
      Button(std::string(ReadString(label.value))).OnClick(action.invoke).With(Enabled{action.enabled && enabled}));
  if (ReadString(variant.value) != "primary")
    return button;
  [&](auto& button_style) {
    if constexpr (requires { button_style.normal; })
      button_style.normal.background = theme.colors.primary;
    else
      button_style.background = theme.colors.primary;
  }(style);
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
      "MeetingCard":{
        "type":"object","properties":{
          "component":{"const":"MeetingCard"},
          "variant":{"enum":["booking","confirmation"]},
          "selection":{"$ref":"common_types.json#/$defs/DynamicString"},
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
    {"MeetingCard", MeetingCard},
    {"Text", MeetingText},
    {"NameField", NameField},
    {"TimePicker", TimePickerView},
    {"ActionButton", ActionButton},
  }});
  if (!result.catalog) throw std::runtime_error(result.diagnostics.front().message);
  return *result.catalog;
}

/// @brief Owns one local preview conversation and its simulated transport.
struct MeetingPreview : std::enable_shared_from_this<MeetingPreview> {
  /// @brief Creates a preview conversation scoped to the application.
  /// @param owner Task scope for the simulated transport.
  explicit MeetingPreview(TaskScope owner) : tasks(std::move(owner)) {}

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
  static Task<void> StreamForm(std::weak_ptr<MeetingPreview> weak) {
    co_await Delay(220ms);
    if (const auto preview = weak.lock(); !preview || !preview->Deliver(show_form)) co_return;
    co_await Delay(320ms);
    if (const auto preview = weak.lock()) {
      JsonValue::Array times;
      for (const auto time : meeting_times) times.emplace_back(time);
      preview->UpdateModel("/availability", JsonValue(JsonValue::Object{
        {"time", JsonValue(meeting_times[0])}, {"times", JsonValue(std::move(times))}, {"canReserve", JsonValue(true)},
      }));
    }
  }

  /// @brief Responds to the user's actual outbound reservation action.
  /// @param weak Conversation receiving the response.
  /// @param name Attendee resolved from the action context.
  /// @param time Visit time resolved from the action context.
  /// @return An application task that confirms the booking or restores the form.
  static Task<void> Respond(std::weak_ptr<MeetingPreview> weak, std::string name, std::string time) {
    if (const auto preview = weak.lock()) {
      preview->UpdateModel("/availability/canReserve", JsonValue(false));
      preview->UpdateModel("/status", JsonValue("Scheduling meeting…"));
    }
    co_await Delay(420ms);
    const auto preview = weak.lock();
    if (!preview) co_return;
    preview->reserving = false;
    if (name.find_first_not_of(" \t\n\r") == std::string::npos ||
        std::ranges::find(meeting_times, time) == std::ranges::end(meeting_times)) {
      preview->UpdateModel("/status", JsonValue("Enter your name and select an available time."));
      preview->UpdateModel("/availability/canReserve", JsonValue(true));
      co_return;
    }
    if (preview->UpdateModel("/confirmation", JsonValue(JsonValue::Object{
          {"guest", JsonValue("Attendee    ·    " + name)}, {"time", JsonValue(time)},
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
    if (!kind || ReadString(*kind) != "schedule_meeting" || reserving) return true;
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
    if (!session->Surfaces().empty()) Deliver(delete_meeting);
    transcript = "";
    if (Deliver(create_meeting)) exchange = tasks.Launch(StreamForm(weak_from_this()));
  }

  /// @brief Cancels preview work and closes the renderer during teardown.
  void Close() {
    exchange.Cancel();
    session->Close();
  }
};

/// @brief Mounts the simulated conversation and optional message inspector.
/// @return The preview content within its inherited theme.
View Conversation() {
  const auto tasks = UseTaskScope();
  const auto& theme = UseTheme();
  auto state = UseState(std::shared_ptr<MeetingPreview>{});
  auto show_messages = UseState(false);
  Lifecycle([tasks, state] {
    auto preview = std::make_shared<MeetingPreview>(tasks);
    const auto weak = std::weak_ptr(preview);
    preview->session =
        a2ui::RendererSession::Create(tasks, {
                                                 .catalogs = {{PreviewCatalog()}},
                                                 .send_message =
                                                     [weak](a2ui::OutboundMessage message) {
                                                       const auto current = weak.lock();
                                                       return current && current->OnMessage(std::move(message));
                                                     },
                                                 .on_diagnostic =
                                                     [weak](a2ui::Diagnostic issue) {
                                                       if (const auto current = weak.lock())
                                                         current->diagnostic = std::move(issue.message);
                                                     },
                                             });
    preview->capabilities = preview->session->Capabilities();
    state = preview;
    preview->Start();
    return [preview] { preview->Close(); };
  });
  const std::shared_ptr<MeetingPreview>& preview = state;
  if (!preview)
    return {};
  const bool inspecting = show_messages;
  const std::string& diagnostic = preview->diagnostic;

  const bool wide = UseViewportClass() == ViewportClass::Expanded;
  View tools = Row{
      Button(inspecting ? "Hide messages" : "Messages").OnClick([show_messages, inspecting] {
        show_messages = !inspecting;
      }),
      Button("Replay").OnClick([preview] {
        preview->Start();
      })}.With(Spacing(8));
  auto content =
      Column{Row{Mark(false),
                 Column{Caption("Scheduling assistant", 17, navy),
                        Caption("Find a time for my design review.", 14, Color::Rgb(82, 98, 129), false)}
                     .With(Spacing(3), Grow()),
                 wide ? std::move(tools) : View{}}
                 .With(Spacing(13), CrossAlign(CrossAxisAlignment::Center), Padding(EdgeInsets::Symmetric(7, 0))),
             wide ? View{} : std::move(tools), a2ui::SurfaceView(*preview->session, surface_id),
             diagnostic.empty() ? View{} : Text(diagnostic).Style({Font::System(14), theme.colors.error}),
             inspecting ? SelectionArea(Text(preview->transcript).Style({Font::Monospace(12), theme.colors.on_surface}))
                              .With(Padding(16), Background(theme.colors.surface), CornerRadius(14))
                        : View{}}
          .With(Spacing(18), Padding(wide ? 22.f : 10.f), Frame{.max_width = 841},
                CrossAlign(CrossAxisAlignment::Stretch));
  return ScrollView(Stack{std::move(content)}.With(Align{HorizontalAlignment::Center, VerticalAlignment::Start}))
      .With(SafeAreaPadding{}, Background(Color::Rgb(242, 245, 250)));
}

} // namespace

const huxerui::Application application{Conversation,
                                       {
                                           .window =
                                               {
                                                   .title = "A2UI Preview",
                                                   .initial_size = {880.0F, 610.0F},
                                               },
                                           .viewport_breakpoints = {.expanded_width = 842.f},
                                           .show_debug_overlay = false,
                                       }};
