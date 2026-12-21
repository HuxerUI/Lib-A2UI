# Lib-A2UI

Lib-A2UI is a C++ renderer for [A2UI 1.0](https://a2ui.org/) and [HuxerUI](https://github.com/HuxerUI/HuxerUI).
It renders Agent-defined surfaces as interactive HuxerUI views with incremental updates, data bindings, form
validation, and two-way function calls. Applications link `HuxerUI::A2UI` and use the `huxerui::a2ui` namespace.

## Showcase

![An agent-generated meeting form highlights the selected date and confirms a design review for Alex Morgan](docs/showcase/design-review.webp)

A simulated scheduling agent offers three times for a design review. Selecting a time highlights
the date on the calendar. **Schedule meeting** sends the selection back to the agent, which replaces
the form with a confirmation.

## Integration

Use the HuxerUI 0.5.5 SDK. CMake consumers use CMake 3.20 or later and C++20. Load the SDK with
`find_package(HuxerUI CONFIG REQUIRED)`, then add **one** of the following calls after creating the application
target. Include `<huxerui/a2ui.h>` in the application sources.

### Git tag

Set `LIB_A2UI_TAG` in the application's CMake cache to a published [Lib-A2UI tag](https://github.com/HuxerUI/Lib-A2UI/tags).

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::A2UI
    URL "https://github.com/HuxerUI/Lib-A2UI.git"
    TAG "${LIB_A2UI_TAG}"
)
```

### Git commit

Set `LIB_A2UI_COMMIT` in the application's CMake cache to the full 40-character SHA of a published revision
that contains the library.

```cmake
huxerui_use_library(my_app
    TARGET HuxerUI::A2UI
    URL "https://github.com/HuxerUI/Lib-A2UI.git"
    COMMIT "${LIB_A2UI_COMMIT}"
)
```

### C++ modules with mcpp

Add `Lib-A2UI` as a Git dependency in a C++23 HuxerUI application. Set `rev` to the full commit SHA or use
`tag` with a published release tag.

```toml
[dependencies]
huxerui.huxerui = "0.5.5"
Lib-A2UI = { git = "https://github.com/HuxerUI/Lib-A2UI.git", rev = "<full-commit-sha>" }
```

In a module source, replace the Quick start includes with `import std;` and `import A2UI;`.

## Quick start

This application registers a small catalog, receives a `createSurface` envelope during lifecycle setup, and
renders a greeting bound to the surface data model. The example supplies the envelope in-process.

```cpp
#include <optional>
#include <stdexcept>

#include <huxerui/a2ui.h>
#include <huxerui/huxerui.h>

using namespace huxerui;
namespace a2ui = huxerui::a2ui;

View App() {
    const auto tasks = UseTaskScope();
    auto session = UseState(std::optional<a2ui::RendererSession>{});

    Lifecycle([tasks, session] {
        auto catalog = a2ui::Catalog::Create(a2ui::JsonValue::Parse(R"({
            "protocolVersion": "1.0",
            "catalogId": "urn:example:greetings",
            "components": {
                "Greeting": {
                    "type": "object",
                    "properties": {
                        "component": {"const": "Greeting"},
                        "text": {"$ref": "common_types.json#/$defs/DynamicString"}
                    },
                    "required": ["component", "text"]
                }
            }
        })"), {.components = {
            {"Greeting", [](const a2ui::ComponentContext& context) -> View {
                const auto value = context.Property("/text");
                const auto* text = value.value.String();
                return text ? context.WithAccessibility(Text(*text)) : View{};
            }},
        }});
        if (!catalog.catalog) throw std::runtime_error(catalog.diagnostics.front().message);

        auto renderer = a2ui::RendererSession::Create(tasks, {.catalogs = {{*catalog.catalog}}});
        const auto result = renderer.ReceiveMessage(R"({
            "version": "1.0",
            "createSurface": {
                "surfaceId": "greeting",
                "catalogId": "urn:example:greetings",
                "components": [{"id": "root", "component": "Greeting", "text": {"@path": "/message"}}],
                "dataModel": {"message": "Hello from A2UI"}
            }
        })", renderer.Capabilities());
        if (!result.accepted) throw std::runtime_error(result.diagnostics.front().message);

        session = renderer;
        return [renderer] { renderer.Close(); };
    });

    const std::optional<a2ui::RendererSession>& current = session;
    return current ? a2ui::SurfaceView(*current, "greeting") : View{};
}

const Application application{App};
```

A surface can arrive before or after its View mounts. The session retains its components and model across
View unmounts. The Agent can update the same surface with `updateComponents` or `updateDataModel`, and retire it
with `deleteSurface`.

## Connecting an Agent

Create one `RendererSession` per Agent conversation. Keep the owning `TaskScope` open for the session's
lifetime and call `Close()` when the conversation ends.

- Obtain `RendererCapabilities` with `Capabilities()` and advertise its `Metadata()` as
  `a2uiRendererCapabilities` according to the transport binding. Use the same capabilities for the matching
  connection or turn.
- Pass complete JSON envelopes to `ReceiveMessage()` in transport order on the application thread. If the
  transport callback runs on another thread, use `TaskScope::Post()` with an owning copy of the message.
- Implement `RendererOptions::send_message` to queue user actions and function messages. Send
  `OutboundMessage::envelope` as the A2UI message and attach `renderer_data_model` as
  `a2uiRendererDataModel` when present. Use `FailAgentCall()` if delivery of an accepted outbound function
  call fails later.

The application provides message framing, authentication, reconnect handling, and transport bindings.
Lib-A2UI validates and processes A2UI 1.0 envelopes after delivery.

## Catalogs and styling

`MakeBasicCatalog()` registers the official Basic Catalog's 18 components and 14 catalog functions. Supply
image loading, icon lookup, audio and video views, and URL opening through `BasicCatalogServices`. The
application controls URI access and playback. The selected locale controls number, currency, date, and plural
formatting. Plural categories use CLDR 48.

Use `Catalog::Create()` to register application components and functions. Factories resolve model-backed
properties through `ComponentContext`, build declared child slots with `BuildChild()` or `Children()`,
and connect input and actions with `BindValue()` and `BindAction()`. Apply `WithAccessibility()` to the control
or container that owns the component's accessibility semantics. Schema reference fragments use JSON Pointers and
resolve offline. Catalog registration rejects `$dynamicRef`.

Set `RendererOptions::template_item_key` to preserve control identity when a model-backed list is reordered.
Keys are scoped to the list. Missing or duplicate keys use positional identity.

Wrap a surface with a HuxerUI `Theme` to set colors, typography, and control styles. The Agent selects the
variants declared by the catalog, such as `default`, `primary`, and `borderless` for Basic Catalog buttons.
Application catalogs can define their own variants and map them to the host theme.

## Preview

The [preview app](examples/preview) renders a design review invitation from a simulated agent. Select a time,
edit the attendee name, and schedule the meeting to see the same surface update to a confirmation. **Messages**
shows the exchanged envelopes and model metadata. **Replay** restarts the exchange.

```sh
cd examples/preview
huxerui run macos --config debug
```

## Tests

From the library root, use an installed HuxerUI SDK that includes the desktop `testing` component.

```sh
cmake -S . -B build/tests -G Ninja \
    -DHUXERUI_HOME=/path/to/huxerui-sdk \
    -DA2UI_BUILD_TESTS=ON \
    -DCMAKE_BUILD_TYPE=Debug
cmake --build build/tests
ctest --test-dir build/tests --output-on-failure
```

The windowless tests cover progressive rendering, model-backed input, action dispatch, catalog validation,
and function calls in both directions.

## License

Lib-A2UI is distributed under the [MIT License](LICENSE). The pinned upstream A2UI schemas and CLDR plural
data are distributed with their respective licenses in [src/specification](src/specification).
