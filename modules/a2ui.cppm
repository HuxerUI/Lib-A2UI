// Public module interface for the huxerui.a2ui package. huxerui.rules checks the exports against a2ui.h.

module;

#include <typeinfo>
#include <huxerui/a2ui.h>

export module huxerui.a2ui;

export import huxerui;

export namespace huxerui::a2ui {
    using huxerui::a2ui::ActionBinding;
    using huxerui::a2ui::BasicCatalogServices;
    using huxerui::a2ui::CapabilityOptions;
    using huxerui::a2ui::Catalog;
    using huxerui::a2ui::CatalogBuildResult;
    using huxerui::a2ui::CatalogImplementations;
    using huxerui::a2ui::CatalogRegistration;
    using huxerui::a2ui::CheckResult;
    using huxerui::a2ui::CheckState;
    using huxerui::a2ui::ComponentChildren;
    using huxerui::a2ui::ComponentContext;
    using huxerui::a2ui::ComponentFactory;
    using huxerui::a2ui::Diagnostic;
    using huxerui::a2ui::FunctionContext;
    using huxerui::a2ui::FunctionError;
    using huxerui::a2ui::FunctionExecution;
    using huxerui::a2ui::FunctionHandler;
    using huxerui::a2ui::FunctionOrigin;
    using huxerui::a2ui::FunctionResult;
    using huxerui::a2ui::JsonValue;
    using huxerui::a2ui::MakeBasicCatalog;
    using huxerui::a2ui::MediaRequest;
    using huxerui::a2ui::OutboundMessage;
    using huxerui::a2ui::ReceiveResult;
    using huxerui::a2ui::RendererCapabilities;
    using huxerui::a2ui::RendererLimits;
    using huxerui::a2ui::RendererOptions;
    using huxerui::a2ui::RendererSession;
    using huxerui::a2ui::ResolutionStatus;
    using huxerui::a2ui::ResolvedValue;
    using huxerui::a2ui::SurfaceInfo;
    using huxerui::a2ui::SurfaceView;
    using huxerui::a2ui::TemplateItem;
    using huxerui::a2ui::ValueBinding;
}
