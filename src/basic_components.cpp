#include "basic_catalog.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <utility>

#include <huxerui/lifecycle.h>
#include <huxerui/modifier.h>
#include <huxerui/presentation.h>
#include <huxerui/semantics.h>
#include <huxerui/theme.h>
#include <huxerui/validation.h>

#include "date_time.h"
#include "session.h"

namespace huxerui::a2ui::detail {
namespace {

std::string TextProperty(const ComponentContext& context, std::string_view property) {
  return DisplayText(context.Property(property).value);
}

bool BooleanProperty(const ComponentContext& context, std::string_view property) {
  return CoerceBoolean(context.Property(property).value);
}

ValidationResult Validation(const CheckState& checks) {
  if (checks.pending) return ValidationResult::Pending();
  for (const auto& check : checks.results) {
    if (!check.valid && check.severity == "error") return ValidationResult::Invalid(check.message);
  }
  return checks.results.empty() ? ValidationResult::None() : ValidationResult::Valid();
}

View CheckMessages(const CheckState& checks, bool include_errors = true) {
  Views messages;
  for (const auto& check : checks.results) {
    if (check.valid || check.message.empty() || (!include_errors && check.severity == "error")) continue;
    messages.Add(Text(check.message, TextRole::Label).With(Semantics{
        .invalid = check.severity == "error", .live_region = SemanticLiveRegion::Polite}));
  }
  return messages.Size() ? View(Column{std::move(messages)}) : View{};
}

Views BuildChildren(ComponentChildren children) {
  Views views;
  views.Reserve(children.Size());
  for (std::size_t i = 0; i < children.Size(); ++i) views.Add(children.Build(i));
  return views;
}

CrossAxisAlignment CrossAlignment(std::string_view align) {
  if (align == "start") return CrossAxisAlignment::Start;
  if (align == "end") return CrossAxisAlignment::End;
  if (align == "center") return CrossAxisAlignment::Center;
  return CrossAxisAlignment::Stretch;
}

MainAxisAlignment MainAlignment(std::string_view justify) {
  if (justify == "end") return MainAxisAlignment::End;
  if (justify == "center") return MainAxisAlignment::Center;
  if (justify == "spaceBetween") return MainAxisAlignment::SpaceBetween;
  if (justify == "spaceAround") return MainAxisAlignment::SpaceAround;
  if (justify == "spaceEvenly") return MainAxisAlignment::SpaceEvenly;
  return MainAxisAlignment::Start;
}

View RenderLayout(const ComponentContext& context, Axis axis) {
  auto children = context.Children("/children");
  const auto justify = TextProperty(context, "/justify");
  const auto align = CrossAlign{CrossAlignment(TextProperty(context, "/align"))};
  Views content;
  if (justify == "stretch") {
    for (std::size_t i = 0; i < children.Size(); ++i) content.Add(children.Build(i).With(Grow{1.0F}));
  } else {
    content = BuildChildren(std::move(children));
  }
  if (axis == Axis::Horizontal) {
    return context.WithAccessibility(Row{std::move(content)}.With(MainAlign{MainAlignment(justify)}, align));
  }
  return context.WithAccessibility(Column{std::move(content)}.With(MainAlign{MainAlignment(justify)}, align));
}

View RenderList(const ComponentContext& context) {
  const auto axis = TextProperty(context, "/direction") == "horizontal" ? Axis::Horizontal : Axis::Vertical;
  const auto align = CrossAlign{CrossAlignment(TextProperty(context, "/align"))};
  auto children = context.Children("/children");
  const auto count = children.Size();
  return context.WithAccessibility(
      VirtualList(count, [children = std::move(children)](std::size_t index) { return children.Build(index); })
          .ScrollAxis(axis).With(align));
}

std::vector<TextSpan> InlineMarkdown(std::string_view text) {
  std::vector<TextSpan> spans;
  std::string plain;
  const auto flush = [&] {
    if (!plain.empty()) spans.emplace_back(std::exchange(plain, {}));
  };
  for (std::size_t i = 0; i < text.size();) {
    if (text[i] == '\\' && i + 1 < text.size() && std::string_view("\\*`_~#>").find(text[i + 1]) != std::string_view::npos) {
      plain += text[i + 1];
      i += 2;
      continue;
    }
    bool styled = false;
    for (const std::string_view marker : {"**", "__", "~~", "`", "*", "_"}) {
      if (!text.substr(i).starts_with(marker)) continue;
      const auto content = i + marker.size();
      const auto end = text.find(marker, content);
      if (end == std::string_view::npos || end == content) continue;
      TextSpanStyle style;
      if (marker == "**" || marker == "__") style.font_weight = FontWeight::Bold;
      else if (marker == "~~") style.decoration = TextDecoration::StrikeThrough;
      else if (marker == "`") style.font = Font::Monospace();
      else style.font_slant = FontSlant::Italic;
      flush();
      spans.push_back(TextSpan(std::string(text.substr(content, end - content))).Style(std::move(style)));
      i = end + marker.size();
      styled = true;
      break;
    }
    if (!styled) plain += text[i++];
  }
  flush();
  return spans;
}

std::string PlainMarkdown(std::string_view text) {
  return AttributedText(InlineMarkdown(text)).PlainText();
}

View RenderMarkdown(const ComponentContext& context) {
  const auto text = TextProperty(context, "/text");
  const auto role = TextProperty(context, "/variant") == "caption" ? TextRole::Label : TextRole::Body;
  Views blocks;
  std::string_view lines(text);
  bool code = false;
  do {
    const auto newline = lines.find('\n');
    auto line = lines.substr(0, newline);
    if (line.ends_with('\r')) line.remove_suffix(1);
    if (line.starts_with("```")) {
      code = !code;
    } else {
      const auto heading = line.find_first_not_of('#');
      if (code) {
        blocks.Add(Text(AttributedText({TextSpan(std::string(line)).Style({.font = Font::Monospace()})}), role));
      } else if (heading != std::string_view::npos && heading > 0 && heading <= 5 && line[heading] == ' ') {
        blocks.Add(Text(AttributedText(InlineMarkdown(line.substr(heading + 1))), TextRole::Title)
                       .With(Semantics{.role = SemanticRole::Heading, .heading_level = static_cast<unsigned>(heading)}));
      } else if (line == "---" || line == "***") {
        blocks.Add(Divider());
      } else if (line.starts_with("- ") || line.starts_with("* ") || line.starts_with("> ")) {
        const auto marker = line.starts_with('>') ? "›" : "•";
        blocks.Add(Row{Text(marker, role), Text(AttributedText(InlineMarkdown(line.substr(2))), role)}
                       .With(Spacing(6.0F)));
      } else {
        blocks.Add(Text(AttributedText(InlineMarkdown(line)), role));
      }
    }
    if (newline == std::string_view::npos) break;
    lines.remove_prefix(newline + 1);
  } while (!lines.empty());
  return context.WithAccessibility(Column{std::move(blocks)}.With(Spacing(3.0F)));
}

std::string ChildLabel(const ComponentContext& child) {
  if (const auto label = TextProperty(child, "/@accessibility/label"); !label.empty()) return label;
  const auto type = TextProperty(child, "/component");
  if (type == "Text") return PlainMarkdown(TextProperty(child, "/text"));
  if (type == "Icon") return TextProperty(child, "/name");
  if (type == "Image") return TextProperty(child, "/description");
  if (type == "Button") {
    if (const auto content = SessionState::FindChildContext(child, "/child")) return ChildLabel(*content);
  }
  return TextProperty(child, "/label");
}

[[huxerui::composable]]
View RenderButton(const ComponentContext& context, const BasicCatalogServices& services) {
  const auto& theme = UseTheme();
  const auto child = SessionState::FindChildContext(context, "/child");
  if (!child) return {};
  const auto action = context.BindAction("/action");
  const auto label = ChildLabel(*child);
  const auto variant = TextProperty(context, "/variant");
  const bool primary = variant == "primary";
  const bool borderless = variant == "borderless";
  if (TextProperty(*child, "/component") == "Icon") {
    if (auto image = services.find_icon(TextProperty(*child, "/name"))) {
      auto button = context.WithAccessibility(
          IconButton(std::move(*image), label).OnClick(action.invoke).With(Enabled{action.enabled}));
      if (!primary && !borderless) return button;
      auto style = UseEnvironment<IconButtonStyle>();
      const auto& button_style = UseEnvironment<ButtonStyle>();
      [&](auto& icon, const auto& base) {
        const auto tint = primary ? theme.colors.on_primary : theme.colors.primary;
        if constexpr (requires { icon.normal; }) {
          icon.normal.foreground = tint;
          if (primary) {
            icon.normal.background = theme.colors.primary;
            icon.normal.corner_radii = base.normal.corner_radii;
            icon.disabled.foreground = base.disabled.foreground;
            icon.disabled.background = base.disabled.background;
          }
        } else {
          icon.foreground = tint;
          if (primary) {
            icon.disabled_foreground = base.disabled_label;
            button = std::move(button).With(
                Background{action.enabled ? VisualFill(theme.colors.primary) : base.disabled_background},
                CornerRadius(base.corner_radii));
          }
        }
      }(style, button_style);
      return Theme(ThemeDefinition{}.Set(style), std::move(button));
    }
  }
  auto button = context.WithAccessibility(Button(label).OnClick(action.invoke).With(Enabled{action.enabled}));
  if (primary || borderless) {
    auto style = UseEnvironment<ButtonStyle>();
    const auto fill = primary ? theme.colors.primary : Color::Transparent();
    [&](auto& button_style) {
      if constexpr (requires { button_style.normal; }) {
        button_style.normal.background = fill;
        if (borderless) button_style.disabled.background = Color::Transparent();
      } else {
        button_style.background = fill;
        if (borderless) button_style.disabled_background = Color::Transparent();
      }
    }(style);
    style.label_style.foreground = primary ? theme.colors.on_primary : theme.colors.primary;
    return Theme(ThemeDefinition{}.Set(style), std::move(button));
  }
  return button;
}

[[huxerui::composable]]
View RenderCard(const ComponentContext& context) {
  const auto& theme = UseTheme();
  return context.WithAccessibility(Column{context.BuildChild("/child")}.With(
      Padding(12.0F), Background{theme.colors.surface_container}, CornerRadius(12.0F)));
}

[[huxerui::composable]]
View RenderTextField(const ComponentContext& context) {
  const auto binding = context.BindValue("/value");
  const auto text = DisplayText(binding.value.value);
  auto editing = UseState(TextEditingValue::FromText(text));
  const TextEditingValue& previous = editing;
  const auto shown = previous.text == text ? previous : TextEditingValue::FromText(text);
  const auto variant = TextProperty(context, "/variant");
  const auto checks = context.Checks();
  auto field = TextField(shown)
      .Label(TextProperty(context, "/label"))
      .Placeholder(TextProperty(context, "/placeholder"))
      .Validation(Validation(checks))
      .OnChanged([editing, write = binding.write, text](const TextEditingValue& next) {
        const TextEditingValue& old = editing;
        if (write && ((old.text == next.text && old.text == text) || write(Json(next.text)))) editing = next;
      });
  if (variant == "longText") field = std::move(field).LineLimits(TextFieldLineLimits::MultiLine(2, 8));
  if (variant == "obscured") field = std::move(field).Secure();
  if (variant == "number") field = std::move(field).InputConfiguration({.type = TextInputType::Decimal});
  return Column{
    context.WithAccessibility(std::move(field).With(Enabled{static_cast<bool>(binding.write)})),
    CheckMessages(checks, false),
  };
}

View RenderCheckbox(const ComponentContext& context) {
  const auto binding = context.BindValue("/value");
  const auto checks = context.Checks();
  return Column{
    context.WithAccessibility(
        Checkbox(TextProperty(context, "/label"), CoerceBoolean(binding.value.value))
            .OnChanged([write = binding.write](bool next) {
              if (write) write(Json(next));
            })
            .With(Enabled{static_cast<bool>(binding.write)}, Semantics{.invalid = !checks.CanActivate()})),
    CheckMessages(checks),
  };
}

View RenderSlider(const ComponentContext& context) {
  const auto binding = context.BindValue("/value");
  const auto low = context.Property("/min").value.Number().value_or(0);
  const auto high = context.Property("/max").value.Number().value_or(1);
  if (low >= high || low < -std::numeric_limits<float>::max() || high > std::numeric_limits<float>::max() ||
      !(static_cast<float>(low) < static_cast<float>(high))) return {};
  const auto label = TextProperty(context, "/label");
  const auto current = static_cast<float>(std::clamp(binding.value.value.Number().value_or(low), low, high));
  auto slider = Slider(current).Range(static_cast<float>(low), static_cast<float>(high));
  if (const auto steps = context.Property("/steps").value.Number(); steps && *steps >= 1) {
    const auto step = (high - low) / *steps;
    if (step <= std::numeric_limits<float>::max() && static_cast<float>(step) > 0) {
      slider = std::move(slider).Step(static_cast<float>(step));
    }
  }
  const auto checks = context.Checks();
  return Column{
    label.empty() ? View{} : Text(label, TextRole::Label),
    context.WithAccessibility(std::move(slider).OnChanged([write = binding.write](float next) {
      if (write) write(Json(static_cast<double>(next)));
    }).With(Enabled{static_cast<bool>(binding.write)}, Semantics{.label = label, .invalid = !checks.CanActivate()})),
    CheckMessages(checks),
  };
}

std::string LowerAscii(std::string text) {
  for (auto& c : text) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
  }
  return text;
}

[[huxerui::composable]]
View RenderChoicePicker(const ComponentContext& context) {
  const auto binding = context.BindValue("/value");
  const auto options = context.Property("/options").value;
  const auto label = TextProperty(context, "/label");
  const auto multi = TextProperty(context, "/variant") == "multipleSelection";
  const auto chips = TextProperty(context, "/displayStyle") == "chips";
  const auto filterable = BooleanProperty(context, "/filterable");
  auto filter = UseState(TextEditingValue::FromText(""));
  const TextEditingValue& input = filter;
  const auto query = filterable ? LowerAscii(input.text) : std::string{};
  View search;
  if (filterable) {
    search = TextField(filter).Label(label).OnChanged([filter](TextEditingValue next) { filter = std::move(next); });
  }
  const auto selected = Elements(binding.value.value);
  Views choices;
  Names seen;
  for (std::size_t i = 0; i < Elements(options).size(); ++i) {
    const auto prefix = "/options/" + std::to_string(i);
    const auto text = TextProperty(context, prefix + "/label");
    const auto value = TextProperty(context, prefix + "/value");
    if (!seen.insert(value).second || (!query.empty() && LowerAscii(text).find(query) == std::string::npos)) continue;
    const auto active = std::ranges::find(selected, Json(value)) != selected.end();
    const auto update = [selected, write = binding.write, value, multi](bool checked) {
      if (!write) return;
      auto replacement = multi ? selected : Json::Array{};
      std::erase(replacement, Json(value));
      if (checked || !multi) replacement.emplace_back(value);
      write(Json(std::move(replacement)));
    };
    View choice;
    if (chips) choice = Chip(text, active).OnChanged(update);
    else if (multi) choice = Checkbox(text, active).OnChanged(update);
    else choice = RadioButton(text, active).OnChanged(update);
    choices.Add(std::move(choice).With(Enabled{static_cast<bool>(binding.write)}).Key(value));
  }
  View content = chips ? View(Flow{std::move(choices)}.With(Spacing(6.0F))) : View(Column{std::move(choices)});
  return context.WithAccessibility(Column{
    label.empty() || filterable ? View{} : Text(label, TextRole::Label),
    std::move(search),
    std::move(content),
    CheckMessages(context.Checks()),
  });
}

View RenderDateTime(const ComponentContext& context) {
  using namespace std::chrono;
  const auto binding = context.BindValue("/value");
  auto value = ParseDateTime(DisplayText(binding.value.value)).value_or(DateTime{});
  const auto minimum = ParseDateTime(TextProperty(context, "/min"));
  const auto maximum = ParseDateTime(TextProperty(context, "/max"));
  const auto show_date = BooleanProperty(context, "/enableDate");
  const auto show_time = BooleanProperty(context, "/enableTime");
  const auto label = TextProperty(context, "/label");
  const auto checks = context.Checks();
  View date;
  View time;
  if (show_date) {
    const auto today = year_month_day(floor<days>(system_clock::now()));
    auto selected = value.date.value_or(today);
    if (minimum && minimum->date && sys_days(selected) < sys_days(*minimum->date)) selected = *minimum->date;
    if (maximum && maximum->date && sys_days(selected) > sys_days(*maximum->date)) selected = *maximum->date;
    auto picker = DatePicker(selected).Label(label).Validation(Validation(checks));
    if (!(minimum && maximum && minimum->date && maximum->date &&
          sys_days(*minimum->date) > sys_days(*maximum->date))) {
      if (minimum && minimum->date) picker = std::move(picker).Minimum(*minimum->date);
      if (maximum && maximum->date) picker = std::move(picker).Maximum(*maximum->date);
    }
    date = std::move(picker).OnChanged([write = binding.write, value, show_time](year_month_day selected) mutable {
      if (!write) return;
      value.date = selected;
      if (!show_time) value.time.reset();
      write(Json(DateTimeText(value)));
    }).With(Enabled{static_cast<bool>(binding.write)});
  }
  if (show_time) {
    time = TimePicker(duration_cast<minutes>(value.time.value_or(seconds(0))))
        .Label(show_date ? std::string{} : label)
        .DisabledTimes([value, minimum, maximum](minutes time) {
          return (minimum && minimum->time && (!minimum->date || minimum->date == value.date) && time < *minimum->time) ||
                 (maximum && maximum->time && (!maximum->date || maximum->date == value.date) && time > *maximum->time);
        })
        .OnChanged([write = binding.write, value, show_date](minutes selected) mutable {
          if (!write) return;
          value.time = selected;
          if (!show_date) value.date.reset();
          write(Json(DateTimeText(value)));
        })
        .With(Enabled{static_cast<bool>(binding.write)});
  }
  if (show_date && show_time) {
    return context.WithAccessibility(Column{std::move(date), std::move(time), CheckMessages(checks, false)});
  }
  return Column{context.WithAccessibility(show_date ? std::move(date) : std::move(time)),
                CheckMessages(checks, !show_date)};
}

[[huxerui::composable]]
View RenderTabs(const ComponentContext& context) {
  auto selected = UseState(std::string{});
  const std::string& active = selected;
  const auto tabs = context.Property("/tabs").value;
  std::vector<std::string> ids;
  std::vector<TabItem> labels;
  for (std::size_t i = 0; i < Elements(tabs).size(); ++i) {
    const auto path = "/tabs/" + std::to_string(i);
    ids.push_back(TextProperty(context, path + "/child"));
    labels.emplace_back(TextProperty(context, path + "/title"));
  }
  if (labels.empty()) return {};
  const auto found = std::ranges::find(ids, active);
  const auto index = found == ids.end() ? std::size_t{0} : static_cast<std::size_t>(found - ids.begin());
  return Column{
    context.WithAccessibility(Tabs(std::move(labels), index).OnChanged([selected, ids = std::move(ids)](std::size_t next) {
      if (next < ids.size()) selected = ids[next];
    })),
    context.BuildChild("/tabs/" + std::to_string(index) + "/child"),
  };
}

[[huxerui::composable]]
View RenderModal(const ComponentContext& context) {
  const auto dialogs = UseDialog();
  auto layer = UseState(std::optional<LayerId>{});
  Lifecycle([dialogs, layer] {
    return [dialogs, layer] {
      const std::optional<LayerId>& current = layer;
      if (current) dialogs.Dismiss(*current);
    };
  });
  const auto trigger = SessionState::FindChildContext(context, "/trigger");
  if (!trigger) return {};
  const auto label = ChildLabel(*trigger);
  auto content = SessionState::BuildLiveChild(context, "/content");
  return context.WithAccessibility(Button(label).OnClick([dialogs, layer, content = std::move(content)] {
    const std::optional<LayerId>& current = layer;
    if (current) dialogs.Dismiss(*current);
    layer = std::optional(dialogs.Show([content] { return content; }));
  }));
}

struct LoadedImage {
  std::string url;
  std::optional<ImageVariant> image;
};

Task<void> LoadImage(std::shared_ptr<const BasicCatalogServices> services, Uri url, State<LoadedImage> loaded) {
  try {
    auto image = co_await services->load_image(url);
    loaded = LoadedImage{url.ToString(), std::move(image)};
  } catch (const std::exception&) {
    loaded = LoadedImage{url.ToString(), {}};
  }
}

ImageFit Fit(std::string_view fit) {
  if (fit == "contain") return ImageFit::Contain;
  if (fit == "cover") return ImageFit::Cover;
  if (fit == "none") return ImageFit::None;
  if (fit == "scaleDown") return ImageFit::ScaleDown;
  return ImageFit::Fill;
}

[[huxerui::composable]]
View RenderImage(const ComponentContext& context, std::shared_ptr<const BasicCatalogServices> services) {
  const auto tasks = UseTaskScope();
  auto loaded = UseState(LoadedImage{});
  const auto url = TextProperty(context, "/url");
  const auto uri = Uri::Parse(url);
  Lifecycle([tasks, loaded, services, uri] {
    const auto task = uri ? tasks.Launch(LoadImage(services, *uri, loaded)) : TaskHandle{};
    return [task] { task.Cancel(); };
  }, url);
  const LoadedImage& current = loaded;
  const auto description = TextProperty(context, "/description");
  if (current.url != url || !current.image) {
    return description.empty() ? View{} : context.WithAccessibility(Text(description).With(Semantics{.role = SemanticRole::Image}));
  }
  const auto variant = TextProperty(context, "/variant");
  const auto extent = variant == "icon" ? 24.0F : variant == "avatar" ? 48.0F : variant == "smallFeature" ? 96.0F :
      variant == "largeFeature" ? 256.0F : variant == "header" ? 248.0F : 160.0F;
  auto image = Image(*current.image).Fit(Fit(TextProperty(context, "/fit")));
  return context.WithAccessibility(
      std::move(image).With(Frame{.height = extent}, Semantics{.role = SemanticRole::Image, .label = description}));
}

View RenderIcon(const ComponentContext& context, const BasicCatalogServices& services) {
  const auto name = TextProperty(context, "/name");
  auto icon = services.find_icon(name);
  if (!icon) return {};
  return context.WithAccessibility(Image(std::move(*icon)).Fit(ImageFit::Contain)
      .With(Frame{.width = 24.0F, .height = 24.0F}, Semantics{.role = SemanticRole::Image, .label = name}));
}

View RenderMedia(const ComponentContext& context, const std::function<View(const MediaRequest&)>& factory) {
  const auto url = Uri::Parse(TextProperty(context, "/url"));
  if (!url) return {};
  return context.WithAccessibility(
      factory({*url, Uri::Parse(TextProperty(context, "/posterUrl")), TextProperty(context, "/description")}));
}

} // namespace

std::map<std::string, ComponentFactory, std::less<>> BasicComponents(
    std::shared_ptr<const BasicCatalogServices> services) {
  return {
    {"Text", RenderMarkdown},
    {"Image", [services](const ComponentContext& context) { return RenderImage(context, services); }},
    {"Icon", [services](const ComponentContext& context) { return RenderIcon(context, *services); }},
    {"Video", [services](const ComponentContext& context) { return RenderMedia(context, services->build_video_view); }},
    {"AudioPlayer", [services](const ComponentContext& context) { return RenderMedia(context, services->build_audio_view); }},
    {"Row", [](const ComponentContext& context) { return RenderLayout(context, Axis::Horizontal); }},
    {"Column", [](const ComponentContext& context) { return RenderLayout(context, Axis::Vertical); }},
    {"List", RenderList},
    {"Card", RenderCard},
    {"Tabs", RenderTabs},
    {"Modal", RenderModal},
    {"Divider", [](const ComponentContext& context) {
      return context.WithAccessibility(
          Divider(TextProperty(context, "/axis") == "vertical" ? Axis::Vertical : Axis::Horizontal));
    }},
    {"Button", [services](const ComponentContext& context) { return RenderButton(context, *services); }},
    {"TextField", RenderTextField},
    {"CheckBox", RenderCheckbox},
    {"ChoicePicker", RenderChoicePicker},
    {"Slider", RenderSlider},
    {"DateTimeInput", RenderDateTime},
  };
}

} // namespace huxerui::a2ui::detail
