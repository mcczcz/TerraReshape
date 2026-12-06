#include "mod/Entry.h"

#include "Config/ConfigManager.h"
#include "Core/HookResolver.h"
#include "Core/WorldContext.h"
#include "Debug/TerrainDebugCmd.h"
#include "I18n/I18n.h"
#include "WorldGen/End/EndOverhaul.h"
#include "WorldGen/Nether/NetherOverhaul.h"
#include "WorldGen/Overworld/CaveOverhaul.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "WorldGen/Overworld/TerrainBiomes.h"
#include "WorldGen/TerrainDecoration.h"
#include "ll/api/mod/RegisterHelper.h"
#include <filesystem>

namespace terra_reshape {
ll::io::Logger& logger = Entry::getInstance().getSelf().getLogger();

Entry& Entry::getInstance() {
    static Entry instance;
    return instance;
}

bool Entry::load() {
    getSelf().getLogger().debug("Loading...");
    auto langPath = getSelf().getLangDir();
    if (!I18n::getInstance().load(langPath, "zh_CN")) {
        logger.warn("语言文件未加载，将使用键名作为回退文本。");
    }

    auto configPath = getSelf().getConfigDir();
    if (!std::filesystem::exists(configPath)) {
        std::filesystem::create_directories(configPath);
    }
    configPath /= "config.jsonc";
    configPath.make_preferred();

    // 首次启动使用随模组发布的推荐配置，保留作者填写的注释。
    const auto defaultConfigPath = getSelf().getModDir() / "config.jsonc";
    if (!std::filesystem::exists(configPath) && std::filesystem::exists(defaultConfigPath)) {
        std::filesystem::copy_file(defaultConfigPath, configPath);
    }

    if (!ConfigManager::getInstance().load(configPath)) {
        getSelf().getLogger().error(tr("config.load_error"));
        return false;
    }
    I18n::getInstance().setLanguage(ConfigManager::getInstance().snapshot()->language);
    // 生成器在模组 enable 前构造，提前绑定两条高度路径共用的原版噪声。
    core::registerWorldContextHooks();

    logger.info(tr("mod.loaded"));
    return true;
}

bool Entry::enable() {
    getSelf().getLogger().debug("Enabling...");
    core::bindLoadedGenerators();
    core::logSignatureDiagnostics();
    worldgen::registerOverworldMacroHooks();
    if (!worldgen::enableTerrainBiomes()) {
        logger.error(tr("biomes.hook_failed"));
    }
    worldgen::registerOverworldCaveHooks();
    worldgen::registerNetherHooks();
    worldgen::registerEndHooks();
    worldgen::registerTerrainDecorationHook();
    debug::registerTerrainCommands();

    logger.info(tr("mod.enabled"));
    return true;
}

bool Entry::disable() {
    getSelf().getLogger().debug("Disabling...");
    debug::unregisterTerrainCommands();
    worldgen::unregisterTerrainDecorationHook();
    worldgen::unregisterEndHooks();
    worldgen::unregisterNetherHooks();
    worldgen::unregisterOverworldCaveHooks();
    worldgen::disableTerrainBiomes();
    worldgen::unregisterOverworldMacroHooks();
    logger.info(tr("mod.unloaded"));
    return true;
}

bool Entry::unload() {
    if (!worldgen::restoreTerrainBiomeSources()) {
        logger.error(tr("biomes.source_in_use"));
        return false;
    }
    core::unregisterWorldContextHooks();
    getSelf().getLogger().debug("Unloading...");
    return true;
}

LL_REGISTER_MOD(terra_reshape::Entry, terra_reshape::Entry::getInstance());
} // namespace terra_reshape
