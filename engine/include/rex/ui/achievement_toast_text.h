/**
 * @file        ui/achievement_toast_text.h
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#pragma once
#include <string_view>

#include <rex/platform.h>

namespace rex::ui {

/**
 * Sets the heading of the achievement unlocked notification, for a title that is not in English.
 *
 * @param heading UTF-8 text; empty restores "Achievement Unlocked".
 */
REX_UI_API void SetAchievementToastHeading(std::string_view heading);

}  // namespace rex::ui
