#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "achievement_icons.h"
#include "achievement_entries.h"

namespace rex::kernel {
class TitleRuntime;
}  // namespace rex::kernel

namespace rex::xam {
class IAchievementManager;
}  // namespace rex::xam

namespace crackdown {

// The Brazilian Portuguese name and descriptions of an achievement read in English, where the catalog has them for
// this exact English text.
void TranslateAchievement(rex::Achievement& info);

struct AchievementCatalogTranslation {
  int total = 0;
  int translated = 0;
  bool failed = false;
};

// Translates the runtime's achievement catalog in place, the one source of the title's achievement list, the unlock
// notification and the port's overlay. Unlock state is kept by the manager apart from the catalog.
AchievementCatalogTranslation TranslateAchievementCatalog(rex::xam::IAchievementManager& manager);

// Builds the entries of an XDBF reader in `language`, filling `icons`. `unlocked` answers per achievement id.
std::vector<AchievementEntry> ReadAchievementEntries(const rex::filesystem::IXDBFTitleData& xdbf,
                                                     uint32_t requested_language,
                                                     const std::function<bool(uint32_t)>& unlocked,
                                                     AchievementIconCache* icons, uint32_t* resolved_language,
                                                     int* icons_available);

// Writes the title's achievements in the game's language to `folder` for the app's menu, which runs without a title:
// list.tsv (id, icon, gamerscore, name, text once unlocked, text while locked or nothing for a secret one) and the icons.
// The unlocked ones are in the runtime's own <title ID>.toml in the same folder.
void ExportAchievements(rex::kernel::TitleRuntime& title, const std::filesystem::path& folder);

}  // namespace crackdown
