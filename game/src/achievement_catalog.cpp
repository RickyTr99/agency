#include "achievement_catalog.h"

#include "l10n.h"
#include "setting_access.h"
#include "settings_file.h"
#include "localization/text_catalog.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <functional>
#include <utility>


#include <rex/kernel/title_runtime.h>
#include <rex/kernel/types/content.h>
#include <rex/logging/log_category.h>
#include <rex/xam/achievement_manager.h>

namespace crackdown {
void TranslateAchievement(rex::Achievement& info) {
  const localization::Catalog& catalog = localization::PortugueseCatalog(localization::CatalogKind::kAchievements);
  const std::string id = std::to_string(info.id);
  for (auto [field, text] : {std::pair{"|label", &info.label}, std::pair{"|description", &info.description},
                             std::pair{"|unachieved", &info.unachieved_description}}) {
    if (const std::string* translated = localization::Translate(catalog, id + field, *text, nullptr)) {
      *text = *translated;
    }
  }
}

AchievementCatalogTranslation TranslateAchievementCatalog(rex::xam::IAchievementManager& manager) {
  AchievementCatalogTranslation result;
  std::vector<rex::Achievement> catalog = manager.ListAchievements();
  result.total = int(catalog.size());
  for (rex::Achievement& info : catalog) {
    const rex::Achievement english = info;
    TranslateAchievement(info);
    if (info.label != english.label || info.description != english.description ||
        info.unachieved_description != english.unachieved_description) {
      ++result.translated;
    }
  }
  if (result.translated > 0 && !manager.RegisterAchievements(catalog)) {
    result.translated = 0;
    result.failed = true;
  }
  return result;
}

std::vector<AchievementEntry> ReadAchievementEntries(const rex::filesystem::IXDBFTitleData& xdbf,
                                                     uint32_t requested_language,
                                                     const std::function<bool(uint32_t)>& unlocked,
                                                     AchievementIconCache* icons, uint32_t* resolved_language,
                                                     int* icons_available) {
  const rex::kernel::XLanguage lang =
      xdbf.GetSupportedLanguage(rex::kernel::ToXLanguage(requested_language));
  if (resolved_language) {
    *resolved_language = static_cast<uint32_t>(lang);
  }
  int available = 0;
  std::vector<AchievementEntry> entries;
  for (const auto& raw : xdbf.GetAchievements()) {
    if (uint16_t(raw.id) == 0) {
      continue;
    }
    rex::Achievement info;
    info.id = uint16_t(raw.id);
    info.label = xdbf.GetStringTableEntry(lang, uint16_t(raw.label_id));
    info.description = xdbf.GetStringTableEntry(lang, uint16_t(raw.description_id));
    info.unachieved_description = xdbf.GetStringTableEntry(lang, uint16_t(raw.unachieved_id));
    if (PortugueseBrazilSelected() && lang == rex::kernel::XLanguage::kEnglish) {
      TranslateAchievement(info);
    }
    info.image_id = uint32_t(raw.image_id);
    info.gamerscore = uint16_t(raw.gamerscore);
    info.flags = uint32_t(raw.flags);
    if (info.image_id != 0) {
      if (icons) {
        available += icons->AddFromXdbf(xdbf, info.image_id);
      } else if (xdbf.GetEntry(rex::filesystem::XDBFSection::kImage, info.image_id)) {
        ++available;
      }
    }
    const bool is_unlocked = unlocked ? unlocked(info.id) : false;
    info.unlocked = is_unlocked;
    entries.push_back({std::move(info), is_unlocked});
  }
  if (icons_available) {
    *icons_available = available;
  }
  return entries;
}

void ExportAchievements(rex::kernel::TitleRuntime& title, const std::filesystem::path& folder) {
  const auto xdbf = title.GetTitleXDBF();
  if (!xdbf || !xdbf->IsValid()) {
    REXLOG_WARN("Achievements: the title has no list to export");
    return;
  }
  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  const auto one_line = [](std::string text) {
    std::ranges::replace_if(text, [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
    return text;
  };
  std::string list;
  const auto entries = ReadAchievementEntries(*xdbf, uint32_t(SettingInt("kernel.user_language", 1)), {}, nullptr, nullptr, nullptr);
  for (const AchievementEntry& entry : entries) {
    const rex::Achievement& info = entry.info;
    AchievementEntry unlocked = entry;
    unlocked.unlocked = true;
    list += std::format("{}\t{}\t{}\t{}\t{}\t{}\n", info.id, info.image_id, info.gamerscore, one_line(info.label),
                        one_line(AchievementDescription(unlocked)),
                        IsSecretLockedAchievement(entry) ? std::string() : one_line(AchievementDescription(entry)));
    const auto icon = xdbf->GetEntry(rex::filesystem::XDBFSection::kImage, info.image_id);
    if (icon) {
      std::ofstream(folder / (std::to_string(info.image_id) + ".png"), std::ios::binary)
          .write(reinterpret_cast<const char*>(icon.buffer), std::streamsize(icon.size));
    }
  }
  std::string error;
  if (!WriteFileAtomic(folder / "list.tsv", list, &error)) {
    REXLOG_WARN("Achievements: list not exported: {}", error);
  } else {
    REXLOG_INFO("Achievements: {} exported for the app's menu", entries.size());
  }
}

}  // namespace crackdown
