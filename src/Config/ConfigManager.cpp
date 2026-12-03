// 用解析器记录的字节位置只改动配置值，保留 JSONC 注释和未知字段。
#define JSON_DIAGNOSTIC_POSITIONS 1
#include "ConfigManager.h"
#include "ConfigSerialization.h"
#include "mod/Global.h"
#include <Windows.h>
#include <algorithm>
#include <filesystem>
#include <fmt/std.h>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace terra_reshape {

namespace {

using Json = nlohmann::json;

struct Edit {
    size_t pos, length;
    std::string replacement;
};

// nlohmann 3.12 对字符串用解码后的长度计算起点，原文含转义符时要从结束引号回溯。
size_t valueStart(std::string const& text, Json const& value) {
    if (!value.is_string()) return value.start_pos();
    size_t pos = value.end_pos() - 1;
    while (pos > 0) {
        pos = text.rfind('"', pos - 1);
        size_t slash = pos;
        while (slash > 0 && text[slash - 1] == '\\') --slash;
        if ((pos - slash) % 2 == 0) break;
    }
    return pos;
}

void collectEdits(
    std::string const& text, Json const& disk, Json const& loaded, Json const& desired,
    size_t depth, std::string const& newline, std::vector<Edit>& edits, size_t& missing
) {
    std::string additions;
    for (auto const& [key, value] : desired.items()) {
        auto const it = disk.find(key);
        if (it == disk.end()) {
            if (!additions.empty()) additions += ',';
            additions += newline + std::string(4 * (depth + 1), ' ') + Json(key).dump() + ": " + value.dump();
            ++missing;
        } else if (value.is_object() && it->is_object()) {
            collectEdits(text, *it, loaded.at(key), value, depth + 1, newline, edits, missing);
        } else if (loaded.at(key) != value || (value.is_object() && !it->is_object())) {
            size_t const start = valueStart(text, *it);
            edits.push_back({start, it->end_pos() - start, value.dump()});
        }
    }
    if (!additions.empty()) {
        additions += disk.empty() ? newline + std::string(4 * depth, ' ') : ",";
        edits.push_back({disk.start_pos() + 1, 0, std::move(additions)});
    }
}

size_t patchConfig(std::string& text, Json const& disk, Config const& loaded, Config const& desired) {
    std::vector<Edit> edits;
    size_t missing = 0;
    collectEdits(text, disk, Json(loaded), Json(desired), 0,
                 text.find("\r\n") == std::string::npos ? "\n" : "\r\n", edits, missing);
    std::ranges::sort(edits, std::greater{}, &Edit::pos);
    for (auto const& edit : edits) text.replace(edit.pos, edit.length, edit.replacement);
    return missing;
}

std::string readConfig(std::filesystem::path const& path) {
    std::ifstream file;
    file.exceptions(std::ios::failbit | std::ios::badbit);
    file.open(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

Json parseConfig(std::string const& text) {
    Json disk = Json::parse(text, nullptr, true, true);
    disk.get_ref<Json::object_t const&>();
    return disk;
}

void writeConfig(std::filesystem::path const& path, std::string const& content) {
    auto temp = path;
    temp += ".tmp";
    std::ofstream file;
    file.exceptions(std::ios::failbit | std::ios::badbit);
    file.open(temp, std::ios::binary | std::ios::trunc);
    file.write(content.data(), static_cast<std::streamsize>(content.size()));
    file.close();
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "replace config");
    }
}

} // namespace

ConfigManager& ConfigManager::getInstance() {
    static ConfigManager instance;
    return instance;
}

ConfigManager::ConfigManager() : mConfig(std::make_shared<Config const>()) {}

ConfigManager::~ConfigManager() = default;

bool ConfigManager::load(std::filesystem::path const& path) {
    mConfigPath = path;
    try {
        if (!std::filesystem::exists(path)) {
            logger.info(tr("config.not_found", path));
            writeConfig(path, Json(*snapshot()).dump(4));
            logger.setLevel(snapshot()->logLevel);
            return true;
        }

        auto text = readConfig(path);
        auto const disk = parseConfig(text);
        auto next = disk.get<Config>();
        size_t const missing = patchConfig(text, disk, next, next);
        if (missing > 0) {
            try {
                writeConfig(path, text);
                logger.info(tr("config.updated_missing_keys", missing));
            } catch (std::exception const& e) {
                logger.warn(tr("config.save_error", e.what()));
            }
        }
        logger.setLevel(next.logLevel);
        publish(std::move(next));
        return true;
    } catch (std::exception const& e) {
        logger.error(tr("config.parse_error", e.what()));
        return false;
    }
}

bool ConfigManager::saveAndPublish(Config config) {
    try {
        std::string text;
        if (std::filesystem::exists(mConfigPath)) {
            text = readConfig(mConfigPath);
            auto const disk = parseConfig(text);
            patchConfig(text, disk, disk.get<Config>(), config);
        } else {
            text = Json(config).dump(4);
        }
        writeConfig(mConfigPath, text);
        publish(std::move(config));
        return true;
    } catch (std::exception const& e) {
        logger.error(tr("config.save_error", e.what()));
        return false;
    }
}

std::shared_ptr<Config const> ConfigManager::snapshot() const { return mConfig.load(); }

void ConfigManager::publish(Config config) {
    mConfig.store(std::make_shared<Config const>(std::move(config)));
}

} // namespace terra_reshape
