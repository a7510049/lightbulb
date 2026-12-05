// Lightweight UI localization (English / Traditional Chinese).
#pragma once

#include <string>

namespace lb::ui {

enum class Lang { En, ZhTw };

Lang current_lang();
void set_lang(Lang l);
bool is_zh();

Lang lang_from_code(const std::string& code);
const char* lang_code(Lang l);

inline const char* tr(const char* en, const char* zh) { return is_zh() ? zh : en; }

// Catalog & recording mode translations (original JSON files stay untouched).
const char* tr_patch_group(const std::string& group);
std::string tr_patch_name(const std::string& id, const std::string& fallback);
std::string tr_patch_desc(const std::string& id, const std::string& fallback);
std::string tr_patch_choice(const std::string& id, int choice_idx, const std::string& fallback);

const char* tr_mode_group(const std::string& group);
std::string tr_mode_name(const std::string& id, const std::string& fallback);
std::string tr_mode_desc(const std::string& id, const std::string& fallback);
std::string tr_mode_impact(const std::string& id, const std::string& fallback);

}  // namespace lb::ui
