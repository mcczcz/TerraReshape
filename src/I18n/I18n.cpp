#include "I18n.h"
#include "mod/Global.h"
#include <filesystem>
#include <fmt/std.h>
#include <fstream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <vector>

namespace terra_reshape {

I18n& I18n::getInstance() {
    static I18n instance;
    return instance;
}

bool I18n::load(const std::filesystem::path& langDir, const std::string& defaultLang) try {
    namespace fs = std::filesystem;
    if (!fs::exists(langDir)) {
        fs::create_directories(langDir);
        return false;
    }

    decltype(mTranslations) next;
    std::vector<std::string> loadedLanguages;
    for (const auto& entry : fs::directory_iterator(langDir)) {
        if (entry.path().extension() == ".json") {
            auto lang = entry.path().stem().string();
            TranslationMap translations;
            if (loadLanguageFile(entry.path(), translations)) {
                next.emplace(lang, std::move(translations));
                loadedLanguages.push_back(lang);
            }
        }
    }
    if (next.empty()) return false;
    {
        std::unique_lock lock(mMutex);
        mDefaultLang = defaultLang;
        if (!next.contains(mCurrentLang)) mCurrentLang = defaultLang;
        mTranslations.swap(next);
    }
    for (const auto& lang : loadedLanguages) {
        logger.info(get("i18n.loaded", lang));
    }
    return true;
} catch (const std::filesystem::filesystem_error& e) {
    logger.error(get("i18n.load_error", langDir, e.what()));
    return false;
}

bool I18n::loadLanguageFile(const std::filesystem::path& path, TranslationMap& translations) {
    std::ifstream file(path);
    if (!file.is_open()) return false;

    try {
        nlohmann::json json;
        file >> json;

        for (const auto& [key, value] : json.items()) {
            if (value.is_string()) {
                translations[key] = value.get<std::string>();
            }
        }
        return true;
    } catch (const std::exception& e) {
        logger.error(get("i18n.load_error", path, e.what()));
        return false;
    }
}

void I18n::setLanguage(const std::string& lang) {
    std::unique_lock lock(mMutex);
    if (mTranslations.contains(lang)) {
        mCurrentLang = lang;
        return;
    }
    mCurrentLang = mDefaultLang;
    auto fallback = mDefaultLang;
    lock.unlock();
    logger.warn(get("i18n.lang_not_found", lang, fallback));
}

std::string I18n::getLanguage() const {
    std::shared_lock lock(mMutex);
    return mCurrentLang;
}

std::string I18n::get(std::string_view key) const {
    std::shared_lock lock(mMutex);
    if (auto langIt = mTranslations.find(mCurrentLang); langIt != mTranslations.end()) {
        if (auto keyIt = langIt->second.find(key); keyIt != langIt->second.end()) {
            return keyIt->second;
        }
    }
    if (mCurrentLang != mDefaultLang) {
        if (auto langIt = mTranslations.find(mDefaultLang); langIt != mTranslations.end()) {
            if (auto keyIt = langIt->second.find(key); keyIt != langIt->second.end()) {
                return keyIt->second;
            }
        }
    }
    return std::string(key);
}

} // namespace terra_reshape
