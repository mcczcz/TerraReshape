#pragma once

#include "Config.h"
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>

namespace terra_reshape {

class ConfigManager {
public:
    static ConfigManager& getInstance();
    bool                  load(const std::filesystem::path& path);
    enum class PresetResult { Saved, Unknown, Failed };
    PresetResult          savePreset(std::string_view name);
    std::shared_ptr<Config const> snapshot() const;

private:
    void publish(Config config);
    ConfigManager();
    ~ConfigManager();

    ConfigManager(const ConfigManager&)            = delete;
    ConfigManager& operator=(const ConfigManager&) = delete;
    ConfigManager(ConfigManager&&)                 = delete;
    ConfigManager& operator=(ConfigManager&&)      = delete;

    std::atomic<std::shared_ptr<Config const>> mConfig;
    std::mutex              mWriteMutex;
    std::filesystem::path   mConfigPath;
};

} // namespace terra_reshape
