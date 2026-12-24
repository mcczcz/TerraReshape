// 用解析器记录的字节位置只改动配置值，保留 JSONC 注释和未知字段。
#define JSON_DIAGNOSTIC_POSITIONS 1
#include "ConfigManager.h"
#include "ConfigSerialization.h"
#include "ConfigValidation.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "mod/Global.h"
#include <Windows.h>
#include <algorithm>
#include <filesystem>
#include <fmt/std.h>
#include <fstream>
#include <iterator>
#include <stdexcept>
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
    size_t const end = value.end_pos();
    if (end == 0 || end > text.size()) throw std::runtime_error("Invalid JSON value end");
    if (!value.is_string()) {
        if (value.start_pos() >= end) throw std::runtime_error("Invalid JSON value start");
        return value.start_pos();
    }
    size_t pos = end - 1;
    while (pos > 0) {
        pos = text.rfind('"', pos - 1);
        if (pos == std::string::npos) break;
        size_t slash = pos;
        while (slash > 0 && text[slash - 1] == '\\') --slash;
        if ((pos - slash) % 2 == 0) return pos;
    }
    throw std::runtime_error("Missing JSON string opening quote");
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
    static unsigned long long sequence = 0;
    temp += fmt::format(".{}.{}.tmp", GetCurrentProcessId(), ++sequence);
    try {
        std::ofstream file;
        file.exceptions(std::ios::failbit | std::ios::badbit);
        file.open(temp, std::ios::binary | std::ios::trunc);
        file.write(content.data(), static_cast<std::streamsize>(content.size()));
        file.close();
        if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "replace config");
        }
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temp, ignored);
        throw;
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
    std::lock_guard lock(mWriteMutex);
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
        publish(std::move(next));
        return true;
    } catch (std::exception const& e) {
        logger.error(tr("config.parse_error", e.what()));
        return false;
    }
}

ConfigManager::PresetResult ConfigManager::savePreset(std::string_view name) {
    std::lock_guard lock(mWriteMutex);
    try {
        // 同一份磁盘内容既是预设的基准，也是 JSONC 局部替换的基准。
        bool const exists = std::filesystem::exists(mConfigPath);
        auto text = exists ? readConfig(mConfigPath) : Json(*snapshot()).dump(4);
        auto const disk = parseConfig(text);
        auto const loaded = disk.get<Config>();
        auto config = loaded;
        if (!worldgen::applyTerrainPreset(config, name)) return PresetResult::Unknown;
        patchConfig(text, disk, loaded, config);
        writeConfig(mConfigPath, text);
        publish(std::move(config));
        return PresetResult::Saved;
    } catch (std::exception const& e) {
        logger.error(tr("config.save_error", e.what()));
        return PresetResult::Failed;
    }
}

std::shared_ptr<Config const> ConfigManager::snapshot() const { return mConfig.load(); }

void ConfigManager::publish(Config config) {
    normalizeConfig(config, [](auto const& key, auto before, auto effective) {
        logger.warn(tr("config.adjusted", key, before, effective));
    });
    logger.setLevel(config.logLevel);
    mConfig.store(std::make_shared<Config const>(std::move(config)));
}

} // namespace terra_reshape
