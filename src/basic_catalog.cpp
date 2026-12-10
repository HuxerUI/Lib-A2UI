#include "basic_catalog.h"

#include <utility>

namespace huxerui::a2ui {

CatalogBuildResult MakeBasicCatalog(BasicCatalogServices services) {
  if (!services.load_image || !services.find_icon || !services.build_audio_view || !services.build_video_view ||
      !services.open_url) {
    return {{}, {{.code = "INVALID_CATALOG", .message = "Basic Catalog requires all image, icon, playback, and URL services"}}};
  }
  auto retained = std::make_shared<const BasicCatalogServices>(std::move(services));
  return Catalog::Create(detail::BasicSchema(), {detail::BasicComponents(retained), detail::BasicFunctions(retained)});
}

} // namespace huxerui::a2ui
