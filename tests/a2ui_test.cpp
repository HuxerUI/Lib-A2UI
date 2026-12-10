#include <huxerui/a2ui.h>
#include <huxerui/app.h>
#include <huxerui/testing/ui_test.h>

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {

using namespace huxerui;
using namespace huxerui::testing;
namespace a2ui = huxerui::a2ui;

std::optional<a2ui::RendererSession> renderer;
std::vector<a2ui::OutboundMessage> outbound;

constexpr std::string_view basic = "https://a2ui.org/specification/v1_0/catalogs/basic/catalog.json";

void Require(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}

Task<std::optional<ImageVariant>> TestImage(Uri) {
  co_return std::nullopt;
}

/// @brief Supplies one vector icon so buttons exercise the ordinary icon rendering path.
/// @param name Icon name requested by the Basic Catalog.
/// @return A test icon for the supported name, or an empty result.
std::optional<ImageVariant> TestIcon(std::string_view name) {
  if (name != "add") return {};
  static const auto icon = VectorAsset::Create({16.0F, 16.0F}, [](VectorBuilder& builder) {
    builder.FillPath(Path::RoundedRect({2.0F, 2.0F, 12.0F, 12.0F}, CornerRadii{2.0F}), Color::White());
  });
  return icon;
}

a2ui::Catalog CatalogOrThrow(a2ui::CatalogBuildResult result) {
  if (!result.catalog) {
    const auto& issue = result.diagnostics.front();
    throw std::runtime_error(issue.message + " (" + issue.path.value_or("") + ")");
  }
  return *result.catalog;
}

void Install(ApplicationContext&) {
  auto builtin = CatalogOrThrow(a2ui::MakeBasicCatalog({
    .load_image = TestImage,
    .find_icon = TestIcon,
    .build_audio_view = [](const a2ui::MediaRequest&) { return View{}; },
    .build_video_view = [](const a2ui::MediaRequest&) { return View{}; },
    .open_url = [](const Uri&) -> a2ui::FunctionResult { return a2ui::JsonValue(); },
  }));
  Require(builtin.Id() == basic, "Basic catalog ID");
  auto custom = CatalogOrThrow(a2ui::Catalog::Create(a2ui::JsonValue::Parse(R"({
    "protocolVersion":"1.0","catalogId":"urn:test:rpc",
    "components":{
      "Schedule":{
        "type":"object","required":["component","details"],
        "properties":{
          "component":{"const":"Schedule"},
          "details":{
            "type":"object","properties":{"mode":{"const":"timed"}},
            "dependentSchemas":{"mode":{
              "required":["slots"],
              "properties":{"slots":{
                "type":"array","prefixItems":[{"type":"string"}],
                "allOf":[{"contains":{"type":"number"}}],"unevaluatedItems":false
              }}
            }},
            "unevaluatedProperties":false
          }
        }
      }
    },
    "functions":{
      "label":{
        "type":"object","properties":{"@call":{"const":"label"}},
        "required":["@call"],"returnType":"string","allowedCallers":"agentOnly"
      },
      "lookup":{
        "type":"object","properties":{"@call":{"const":"lookup"}},
        "required":["@call"],"returnType":"string"
      }
    }
  })"), {.components = {
    {"Schedule", [](const a2ui::ComponentContext&) { return Text("Schedule ready"); }},
  }, .functions = {
    {"label", [](const a2ui::FunctionContext&, const a2ui::JsonValue&) -> a2ui::FunctionExecution {
      return a2ui::FunctionResult(a2ui::JsonValue("renderer reply"));
    }},
  }}));
  renderer = a2ui::RendererSession::Create(UseApplicationTaskScope(), {
    .catalogs = {{std::move(builtin)}, {std::move(custom), true}},
    .send_message = [](a2ui::OutboundMessage message) {
      outbound.push_back(std::move(message));
      return true;
    },
  });
}

View App() {
  return Column{
    a2ui::SurfaceView(*renderer, "form"),
    a2ui::SurfaceView(*renderer, "remote"),
    a2ui::SurfaceView(*renderer, "modal"),
  };
}

const a2ui::JsonValue& Read(const a2ui::JsonValue& object, std::string_view key) {
  const auto* value = object.Find(key);
  Require(value, "Missing JSON member");
  return *value;
}

void Receive(const a2ui::RendererCapabilities& capabilities, std::string_view text) {
  const auto result = renderer->ReceiveMessage(text, capabilities);
  if (!result.accepted) {
    const auto& issue = result.diagnostics.front();
    throw std::runtime_error(issue.message + " (" + issue.path.value_or("") + ")");
  }
}

/// @brief Verifies that nested catalog constraints affect updates received by the session.
/// @param capabilities Capabilities that advertise the custom catalog.
void TestCatalogConstraints(const a2ui::RendererCapabilities& capabilities) {
  Receive(capabilities, R"({"version":"1.0","createSurface":{"surfaceId":"schedule","catalogId":"urn:test:rpc",
    "components":[{"id":"root","component":"Schedule","details":{"mode":"timed","slots":["AM",10,11]}}]}})");
  const auto missing = renderer->ReceiveMessage(R"({"version":"1.0","updateComponents":{"surfaceId":"schedule",
    "components":[{"id":"root","component":"Schedule","details":{"mode":"timed"}}]}})", capabilities);
  Require(!missing.accepted && missing.diagnostics.front().path == "/updateComponents/components/0/details/slots",
          "The dependent schema requires slots when the mode is present");
  const auto extra = renderer->ReceiveMessage(R"({"version":"1.0","updateComponents":{"surfaceId":"schedule",
    "components":[{"id":"root","component":"Schedule","details":{"mode":"timed","slots":["AM",10,true]}}]}})",
    capabilities);
  Require(!extra.accepted && extra.diagnostics.front().path == "/updateComponents/components/0/details/slots/2",
          "The array rejects items outside the prefix and the matching contains schema");
  Receive(capabilities, R"({"version":"1.0","deleteSurface":{"surfaceId":"schedule"}})");
  const auto unsupported = a2ui::Catalog::Create(a2ui::JsonValue::Parse(R"({
    "protocolVersion":"1.0","catalogId":"urn:test:unsupported",
    "components":{"Item":{"type":"object","required":["component"],"properties":{
      "component":{"const":"Item"},"value":{"$dynamicRef":"#value"}
    }}}
  })"), {.components = {{"Item", [](const a2ui::ComponentContext&) { return View{}; }}}});
  Require(!unsupported.catalog && unsupported.diagnostics.front().message == "Dynamic schema references are unsupported in catalogs",
          "Unsupported dynamic references fail during catalog registration");
}

/// @brief Sends an error response for the most recent Agent invocation.
/// @param capabilities Capabilities used by the session.
/// @return The invocation ID used in the error response.
a2ui::JsonValue RejectAgentCall(const a2ui::RendererCapabilities& capabilities) {
  const auto id = Read(Read(outbound.back().envelope, "callAgentFunction"), "functionCallId");
  const auto response = a2ui::JsonValue(a2ui::JsonValue::Object{
    {"version", a2ui::JsonValue("1.0")},
    {"agentFunctionResponse", a2ui::JsonValue(a2ui::JsonValue::Object{
      {"functionCallId", id},
      {"error", a2ui::JsonValue::Parse(R"({"code":"EXECUTION_ERROR","message":"Lookup unavailable"})")},
    })},
  });
  Receive(capabilities, response.ToJson());
  return id;
}

/// @brief Checks the wire identifier emitted for a failed Agent invocation.
/// @param id Identifier sent in the corresponding callAgentFunction message.
void RequireCorrelatedError(const a2ui::JsonValue& id) {
  const auto& error = Read(outbound.back().envelope, "error");
  Require(Read(error, "code") == a2ui::JsonValue("EXPRESSION_ERROR") && Read(error, "functionCallId") == id &&
              !error.Find("surfaceId"),
          "Agent errors use the invocation ID as the wire correlation identifier");
}

/// @brief Verifies correlation for reactive bindings, action failures, and timeouts.
/// @param ui Fixture driving renderer input and virtual time.
/// @param capabilities Capabilities used by the session.
void TestAgentFailures(UiTest& ui, const a2ui::RendererCapabilities& capabilities) {
  const auto previous_count = outbound.size();
  Receive(capabilities, R"({"version":"1.0","updateComponents":{"surfaceId":"remote","components":[
    {"id":"root","component":"Column","children":["keep","lookup"]},
    {"id":"keep","component":"Text","text":"Still mounted"},
    {"id":"lookup","component":"Text","text":{"@call":"lookup","catalogId":"urn:test:rpc"}}]}})");
  ui.PumpUntil([&] { return outbound.size() > previous_count && outbound.back().envelope.Find("callAgentFunction"); });
  const auto binding_id = RejectAgentCall(capabilities);
  ui.PumpUntil([&] { return outbound.back().envelope.Find("error"); });
  RequireCorrelatedError(binding_id);
  Require(ui.Find(UiSelector::Text("Still mounted")).Exists(), "Binding failures leave siblings mounted");

  Receive(capabilities, R"({"version":"1.0","updateComponents":{"surfaceId":"remote","components":[
    {"id":"root","component":"Button","child":"action_label","action":{"event":{"name":"lookup",
      "context":{"value":{"@call":"lookup","catalogId":"urn:test:rpc"}},
      "userMessage":{"@call":"lookup","catalogId":"urn:test:rpc"}}}},
    {"id":"action_label","component":"Text","text":"Look up"}]}})");
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("Look up")).Exists(); });
  ui.Find(UiSelector::Text("Look up")).Tap();
  ui.PumpUntil([&] { return outbound.back().envelope.Find("callAgentFunction"); });
  const auto action_id = RejectAgentCall(capabilities);
  const auto outbound_count = outbound.size();
  ui.PumpUntil([&] { return outbound.back().envelope.Find("error"); });
  RequireCorrelatedError(action_id);
  Require(outbound.size() == outbound_count + 1, "The failed action stops before evaluating its next expression");

  ui.Find(UiSelector::Text("Look up")).Tap();
  ui.PumpUntil([&] { return outbound.back().envelope.Find("callAgentFunction"); });
  const auto timeout_id = Read(Read(outbound.back().envelope, "callAgentFunction"), "functionCallId");
  ui.Pump(std::chrono::seconds(31));
  RequireCorrelatedError(timeout_id);
}

/// @brief Verifies the visible icon variants and their preserved button semantics.
/// @param ui Fixture driving renderer layout and semantic activation.
/// @param capabilities Capabilities used by the session.
void TestIconButton(UiTest& ui, const a2ui::RendererCapabilities& capabilities) {
  Receive(capabilities, R"({"version":"1.0","createSurface":{"surfaceId":"form",
    "catalogId":"https://a2ui.org/specification/v1_0/catalogs/basic/catalog.json","components":[
      {"id":"root","component":"Button","child":"icon","@accessibility":{"label":"Add item"},
        "action":{"event":{"name":"add_item"}}},
      {"id":"icon","component":"Icon","name":"add"}]}})");
  ui.PumpAndSettle();
  const auto normal = ui.CaptureSnapshot();
  Receive(capabilities, R"({"version":"1.0","updateComponents":{"surfaceId":"form","components":[
    {"id":"root","component":"Button","child":"icon","variant":"primary","@accessibility":{"label":"Add item"},
      "action":{"event":{"name":"add_item"}}}]}})");
  ui.PumpAndSettle();
  const auto primary = ui.CaptureSnapshot();
  Require(primary != normal, "The primary variant changes the rendered icon button");
  Receive(capabilities, R"({"version":"1.0","updateComponents":{"surfaceId":"form","components":[
    {"id":"root","component":"Button","child":"icon","variant":"borderless","@accessibility":{"label":"Add item"},
      "action":{"event":{"name":"add_item"}}}]}})");
  ui.PumpAndSettle();
  const auto borderless = ui.CaptureSnapshot();
  Require(borderless != primary && borderless != normal, "The borderless variant uses a distinct appearance");
  ui.FindSemantics(UiSemanticSelector::Label("Add item")).PerformSemanticAction({SemanticActionKind::Activate, {}});
  Require(Read(Read(outbound.back().envelope, "action"), "name") == a2ui::JsonValue("add_item"),
          "The styled icon button still emits its declared action");
  Receive(capabilities, R"({"version":"1.0","deleteSurface":{"surfaceId":"form"}})");
}

void TestRenderer() {
  Application application(App, {.show_debug_overlay = false, .application_hooks = {Install}});
  UiTest ui(application, {.viewport = {640.0F, 720.0F}});
  const auto capabilities = renderer->Capabilities({.peer_accepts_inline_catalogs = true});
  Require(Read(Read(capabilities.Metadata(), "1.0"), "inlineCatalogs").Elements()->size() == 1, "Inline capability");
  TestCatalogConstraints(capabilities);
  Receive(capabilities, R"({"version":"1.0","createSurface":{"surfaceId":"form","sendDataModel":true,
    "catalogId":"https://a2ui.org/specification/v1_0/catalogs/basic/catalog.json",
    "components":[{"id":"root","component":"Column","children":["editor","echo","save","list"]}],
    "dataModel":{"name":"Ada","items":[{"label":"First item"},{"label":"Second item"}]}}})");
  ui.Pump();
  Require(!ui.Find(UiSelector::Text("Ada")).Exists(), "Missing descendants are progressively rendered");
  Receive(capabilities, R"({"version":"1.0","updateComponents":{"surfaceId":"form","components":[
    {"id":"editor","component":"TextField","label":"Name","value":{"@path":"/name"}},
    {"id":"echo","component":"Text","text":{"@call":"formatString","args":{"value":"Hello ${/name}"}}},
    {"id":"save","component":"Button","child":"save_text","action":{"event":{"name":"submit","context":{"name":{"@path":"/name"}}}},
      "@accessibility":{"label":"Submit profile"},
      "@checks":[{"condition":{"@call":"and","args":{"values":[{"@call":"required","args":{"value":{"@path":"/name"}}},true]}}}]},
    {"id":"save_text","component":"Text","text":"Save profile"},
    {"id":"list","component":"Column","children":{"componentId":"item","path":"/items"}},
    {"id":"item","component":"Text","text":{"@call":"formatString","args":{"value":"${@index(offset:1)} ${label}"}}}
  ]}})");
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("Hello Ada")).Exists(); });
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("2 Second item")).Exists(); });
  const auto editor = ui.Find(UiSelector::Type<TextField>());
  editor.Tap();
  editor.ReplaceText("林");
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("Hello 林")).Exists(); });
  ui.PumpUntil([&] {
    return ui.Find(UiSelector::AllOf(UiSelector::Text("Save profile"), UiSelector::Enabled(true))).Exists();
  });
  ui.FindSemantics(UiSemanticSelector::Label("Submit profile")).PerformSemanticAction({SemanticActionKind::Activate, {}});
  const auto& submission = outbound.back();
  const auto& context = Read(Read(submission.envelope, "action"), "context");
  Require(Read(context, "name") == a2ui::JsonValue("林"), "Action uses the current data model");
  Require(submission.renderer_data_model.has_value(), "Requested full data model metadata");
  const auto rejected = renderer->ReceiveMessage(R"({"version":"1.0","updateComponents":{"surfaceId":"form","components":[
    {"id":"root","component":"Column","children":["root"]}]}})", capabilities);
  Require(!rejected.accepted, "Cycle is rejected");
  ui.Pump();
  Require(ui.Find(UiSelector::Text("Hello 林")).Exists(), "Rejected update preserves the surface");

  Receive(capabilities, R"({"version":"1.0","callRendererFunction":{"functionCallId":"renderer_call",
    "callFunction":{"@call":"label","catalogId":"urn:test:rpc"}}})");
  ui.PumpUntil([&] {
    return !outbound.empty() && outbound.back().envelope.Find("rendererFunctionResponse");
  });
  Require(Read(Read(outbound.back().envelope, "rendererFunctionResponse"), "value") == a2ui::JsonValue("renderer reply"),
          "Agent-to-renderer RPC returns registered result");
  Receive(capabilities, R"({"version":"1.0","createSurface":{"surfaceId":"remote",
    "catalogId":"https://a2ui.org/specification/v1_0/catalogs/basic/catalog.json",
    "components":[{"id":"root","component":"Text","text":{"@call":"lookup","catalogId":"urn:test:rpc"}}]}})");
  ui.PumpUntil([&] { return outbound.back().envelope.Find("callAgentFunction"); });
  const auto call_id = Read(Read(outbound.back().envelope, "callAgentFunction"), "functionCallId");
  const auto response = a2ui::JsonValue(a2ui::JsonValue::Object{
    {"version", a2ui::JsonValue("1.0")},
    {"agentFunctionResponse", a2ui::JsonValue(a2ui::JsonValue::Object{
      {"functionCallId", call_id}, {"value", a2ui::JsonValue("Agent reply")},
    })},
  });
  Receive(capabilities, response.ToJson());
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("Agent reply")).Exists(); });
  Receive(capabilities, R"({"version":"1.0","deleteSurface":{"surfaceId":"form"}})");
  ui.Pump();
  Require(!ui.Find(UiSelector::Type<TextField>()).Exists(), "Deleting a surface unmounts its editor");
  Require(ui.Find(UiSelector::Text("Agent reply")).Exists(), "Other surfaces survive deletion");
  TestAgentFailures(ui, capabilities);
  TestIconButton(ui, capabilities);

  Receive(capabilities, R"({"version":"1.0","createSurface":{"surfaceId":"modal",
    "catalogId":"https://a2ui.org/specification/v1_0/catalogs/basic/catalog.json",
    "dataModel":{"message":"Original details"},"components":[
      {"id":"root","component":"Modal","trigger":"trigger","content":"card"},
      {"id":"trigger","component":"Text","text":"Show details"},
      {"id":"card","component":"Card","child":"details"},
      {"id":"details","component":"Text","text":{"@path":"/message"}}
    ]}})");
  ui.Pump();
  Require(!ui.Find(UiSelector::Text("Original details")).Exists(), "Modal children mount on activation");
  ui.Find(UiSelector::Text("Show details")).Tap();
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("Original details")).Exists(); });
  Receive(capabilities, R"({"version":"1.0","updateDataModel":{
    "surfaceId":"modal","path":"/message","value":"Updated details"}})");
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("Updated details")).Exists(); });
  Receive(capabilities, R"({"version":"1.0","deleteSurface":{"surfaceId":"modal"}})");
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("Updated details")).Exists(); });

  renderer->Close();
  ui.Pump();
  Require(renderer->Surfaces().empty(), "Closing the renderer retires all surfaces");
  renderer.reset();
}

} // namespace

int main() {
  try {
    const auto value = a2ui::JsonValue::Parse(R"({"name":"\ud83c\udf0d","count":18446744073709551615})");
    Require(a2ui::JsonValue::Parse(value.ToJson()) == value, "Unicode and integer serialization round trip");
    Require(a2ui::JsonValue(std::uint64_t{9007199254740993}) != a2ui::JsonValue(9007199254740992.0),
            "An integer beyond double precision stays distinct from a nearby double");
    TestRenderer();
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
