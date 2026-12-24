#include "Debug/TerrainDebugCmd.h"

#include "Config/ConfigManager.h"
#include "Core/WorldContext.h"
#include "WorldGen/End/EndOverhaul.h"
#include "WorldGen/Nether/NetherOverhaul.h"
#include "WorldGen/Overworld/CaveOverhaul.h"
#include "WorldGen/Overworld/MacroTerrain.h"
#include "WorldGen/Overworld/Villages.h"
#include "WorldGen/Overworld/TerrainBiomes.h"
#include "WorldGen/TerrainDecoration.h"
#include "ll/api/command/CommandHandle.h"
#include "ll/api/command/CommandRegistrar.h"
#include "ll/api/command/runtime/ParamKind.h"
#include "ll/api/command/runtime/RuntimeCommand.h"
#include "ll/api/command/runtime/RuntimeOverload.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/event/ListenerBase.h"
#include "ll/api/event/command/ServerCommandRegisterEvent.h"
#include "ll/api/service/Bedrock.h"
#include "mc/server/commands/CommandOrigin.h"
#include "mc/server/commands/CommandOutput.h"
#include "mc/server/commands/CommandPermissionLevel.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/levelgen/synth/OverworldNoises3d.h"
#include "mod/Entry.h"
#include "mod/Global.h"
#include <fmt/format.h>
#include <string>
#include <utility>

namespace terra_reshape::debug {

namespace {

ll::event::ListenerPtr gCommandRegisterListener;

void registerCommandsNow() {
    auto& registrar = ll::command::CommandRegistrar::getServerInstance();
    auto& cmd       = registrar.getOrCreateCommand(
        "terra",
        "TerraReshape terrain diagnostic & preset controls",
        CommandPermissionLevel::GameDirectors
    );

    // /terra status
    cmd.runtimeOverload().text("status").execute(
        [](CommandOrigin const&, CommandOutput& output, ll::command::RuntimeCommand const&) {
            auto const snapshot = ConfigManager::getInstance().snapshot();
            auto const& config = *snapshot;
            auto const& ctx   = core::WorldContext::getInstance();
            auto const  owTel = worldgen::getOverworldMacroTelemetry();
            auto const  cvTel = worldgen::getOverworldCaveTelemetry();
            auto const  ntTel = worldgen::getNetherTelemetry();
            auto const  edTel = worldgen::getEndTelemetry();
            auto const hooks = worldgen::decorationHooks();
            auto const biomes = worldgen::terrainBiomeStatus();
            auto const templates = worldgen::inspectVillageTemplates(false);
            auto const& ow = config.overworld;
            auto const details = tr("status.hooks", biomes.hooks, biomes.loaded, biomes.total,
                hooks.water, hooks.surface, hooks.decoration, hooks.trees, hooks.residents, hooks.strongholds,
                templates.loaded, templates.total, worldgen::isEndIslandHookActive(), worldgen::isEndLayerHookActive());
            auto const switches = tr("status.settings", config.rivers.enabled, config.decoration.tarnChance > 0,
                ow.villages, ow.dungeons, ow.mineshafts, config.caves.expeditions, ow.volumetricTerrain,
                config.end.outerIslandBoost > 0, config.end.verticalLayering > 0);
            output.success(fmt::format(
                "[TerraReshape] enabled={} preset={}\n"
                "  Hooks: OW_Macro={} OW_Density={} Nether={}\n  {}\n  {}\n"
                "  OW_Macro: samples={} reshaped={} lastOffset={:.3f}->{:.3f} maxDelta={:.3f}\n"
                "  OW_Caves: chunks={} cellsCarved={}\n"
                "  Nether:   chunks={} blocksMod={} | End: islandSamples={} chunks={} blocksMod={}\n"
                "  Seeds: Overworld={} Nether={} End={}\n"
                "  Modules: overworld={} caves={} nether={} end={} decoration={}",
                config.enabled,
                config.preset,
                worldgen::isOverworldMacroHookActive(),
                worldgen::isOverworldCaveHookActive(),
                worldgen::isNetherHookActive(),
                details,
                switches,
                owTel.sampleCount,
                owTel.reshapedCount,
                owTel.lastVanillaOffset,
                owTel.lastReshapedOffset,
                owTel.maxOffsetDelta,
                cvTel.chunksProcessed,
                cvTel.cellsCarved,
                ntTel.chunksProcessed,
                ntTel.blocksModified,
                edTel.islandSamples,
                edTel.chunksLayered,
                edTel.blocksModified,
                ctx.latestSeed(core::DimensionKind::Overworld),
                ctx.latestSeed(core::DimensionKind::Nether),
                ctx.latestSeed(core::DimensionKind::TheEnd),
                config.overworld.enabled,
                config.caves.enabled,
                config.nether.enabled,
                config.end.enabled,
                config.decoration.enabled
            ));
        }
    );

    // /terra info [vanillaOffset] [vanillaFactor]
    cmd.runtimeOverload()
        .text("info")
        .optional("vanillaOffset", ll::command::ParamKind::Float)
        .optional("vanillaFactor", ll::command::ParamKind::Float)
        .execute([](CommandOrigin const& origin, CommandOutput& output, ll::command::RuntimeCommand const& runtime) {
            BlockPos const pos  = origin.getBlockPosition();
            auto const& ctx = core::WorldContext::getInstance();
            auto* dimension = origin.getDimension();
            auto const binding = dimension ? ctx.find(dimension->mWorldGenerator) : std::nullopt;
            bool const overworld = binding && binding->dimension == core::DimensionKind::Overworld;
            uint64_t const seed = overworld ? binding->seed : ctx.latestSeed(core::DimensionKind::Overworld);
            auto const* noises = overworld ? binding->noises : nullptr;

            float vOffset = -0.35f;
            // 原版缓存使用已乘 128 的 factor，而非样条的原始值。
            float vFactor = 3.5f * 128.0f;
            float vJag = 0.0f;
            if (noises) {
                auto const raw = noises->computeNoiseValues({pos.x >> 2, pos.z >> 2});
                vOffset = raw.offset;
                vFactor = raw.factor;
                vJag = raw.jag;
            }
            if (runtime["vanillaOffset"].hold(ll::command::ParamKind::Float)) {
                vOffset = runtime["vanillaOffset"].get<ll::command::ParamKind::Float>();
            }
            if (runtime["vanillaFactor"].hold(ll::command::ParamKind::Float)) {
                vFactor = runtime["vanillaFactor"].get<ll::command::ParamKind::Float>();
            }

            auto const config = ConfigManager::getInstance().snapshot();
            auto const eval = worldgen::evaluateOverworldMacro(config, pos.x, pos.z, seed, vOffset, vFactor, vJag, noises);
            int const  baseY = worldgen::estimatePreliminarySurfaceY(eval.vanillaOffset, eval.vanillaFactor);
            int const peak = worldgen::mountainTopY(*config, eval.reshapedOffset, eval.biome.mountain);
            int const newY = peak >= 256 ? peak : worldgen::estimatePreliminarySurfaceY(eval.reshapedOffset, eval.reshapedFactor);

            std::string landforms;
            for (size_t i = 0; i < worldgen::kLandformCount; ++i) {
                if (eval.landforms[i] >= 0.05f) {
                    landforms += fmt::format(
                        "{}{}={:.2f}",
                        landforms.empty() ? "" : " ",
                        worldgen::landformName(static_cast<worldgen::Landform>(i)),
                        eval.landforms[i]
                    );
                }
            }

            // 各贡献分区：地貌/变体/振幅/尺度/权重。
            std::string cells;
            for (size_t i = 0; i < eval.cells.count; ++i) {
                auto const& cell = eval.cells.cells[i];
                if (cell.weight < 0.05f) {
                    continue;
                }
                cells += fmt::format(
                    "{}{}#{} a={:.2f} s={:.2f} w={:.2f}",
                    cells.empty() ? "" : " | ",
                    worldgen::landformName(cell.kind),
                    // 与 Landforms.cpp 中各地貌的变体数一致。
                    cell.traits.variant
                        % (cell.kind == worldgen::Landform::Hills || cell.kind == worldgen::Landform::Alpine ? 3u : 2u),
                    cell.traits.amplitude,
                    cell.traits.scale,
                    cell.weight
                );
            }

            std::string coast;
            for (size_t i = 0; i < worldgen::kCoastStyleCount; ++i) {
                if (eval.coast[i] >= 0.05f) {
                    coast += fmt::format(
                        "{}{}={:.2f}",
                        coast.empty() ? "" : " ",
                        worldgen::coastStyleName(static_cast<worldgen::CoastStyle>(i)),
                        eval.coast[i]
                    );
                }
            }

            auto const probe = worldgen::probeLandformSurface(*config, pos.x, pos.z, seed, vOffset, noises);

            output.success(fmt::format(
                "[TerraReshape] Pos=({}, {}, {}) Seed={}\n"
                "  Landforms: {}\n"
                "  Cells: {}\n"
                "  Coast: {} | CoastDelta={:+.3f} FjordCut=-{:.3f}\n"
                "  Surface probe: dominant={} nonVanilla={:.2f} volcanic={:.2f} crater={:.2f}\n"
                "  InlandMask={:.2f} ReliefGate={:.2f} | MacroElev={:+.3f} Landform={:+.3f} Canyon=-{:.3f}\n"
                "  Offset: {:.3f} -> {:.3f} | Factor: {:.3f} -> {:.3f} | Jag: {:.3f} -> {:.3f}\n"
                "  Est. PrelimY (ref input): {} -> {} ({:+d} blocks)",
                pos.x,
                pos.y,
                pos.z,
                seed,
                landforms,
                cells.empty() ? "-" : cells,
                coast.empty() ? "-" : coast,
                eval.coastDelta,
                eval.fjordCut,
                worldgen::landformName(probe.dominant),
                probe.nonVanilla,
                probe.volcanic,
                probe.crater,
                eval.inlandMask,
                eval.reliefGate,
                eval.macroElevation,
                eval.landformDelta,
                eval.canyonCut,
                eval.vanillaOffset,
                eval.reshapedOffset,
                eval.vanillaFactor,
                eval.reshapedFactor,
                eval.vanillaJag,
                eval.reshapedJag,
                baseY,
                newY,
                newY - baseY
            ));
        });

    cmd.runtimeOverload().text("village").required("type",ll::command::ParamKind::String)
        .execute([](CommandOrigin const& origin, CommandOutput& output, ll::command::RuntimeCommand const& runtime) {
            auto const& type = runtime["type"].get<ll::command::ParamKind::String>();
            auto* dimension = origin.getDimension();
            auto binding = dimension ? core::WorldContext::getInstance().find(dimension->mWorldGenerator) : std::nullopt;
            auto cfg = ConfigManager::getInstance().snapshot();
            if (!binding || !binding->noises || !cfg->enabled || !cfg->overworld.enabled || !cfg->overworld.villages
                || (type != "alpine" && type != "plateau" && type != "jungle" && type != "marsh")) {
                output.error("{}",tr("villages.usage"));
                return;
            }
            auto pos = origin.getBlockPosition();
            auto site = worldgen::locateVillage(*dimension,binding->seed,pos.x,pos.z,type);
            if (site) output.success("{}",tr(site->generated ? "villages.located" : "villages.planned",type,site->x,site->y,site->z));
            else output.error("{}",tr("villages.not_found",type));
        });

    // /terra preset <name>
    cmd.runtimeOverload()
        .text("preset")
        .required("name", ll::command::ParamKind::String)
        .execute([](CommandOrigin const&, CommandOutput& output, ll::command::RuntimeCommand const& runtime) {
            std::string const& name = runtime["name"].get<ll::command::ParamKind::String>();
            auto& manager = ConfigManager::getInstance();
            auto const result = manager.savePreset(name);
            if (result == ConfigManager::PresetResult::Unknown) {
                output.error("Unknown preset '{}'. Available: vanilla_plus, grand, extreme", name);
                return;
            }
            if (result == ConfigManager::PresetResult::Failed) {
                output.error("{}", tr("config.preset_save_failed"));
                return;
            }
            I18n::getInstance().setLanguage(manager.snapshot()->language);
            output.success("{}", tr("config.preset_applied", name));
        });

    // /terra reload
    cmd.runtimeOverload().text("reload").execute(
        [](CommandOrigin const&, CommandOutput& output, ll::command::RuntimeCommand const&) {
            auto configPath = Entry::getInstance().getSelf().getConfigDir() / "config.jsonc";
            configPath.make_preferred();
            if (!ConfigManager::getInstance().load(configPath)) {
                output.error("Failed to reload config.jsonc; check server log for details.");
                return;
            }
            auto const config = ConfigManager::getInstance().snapshot();
            auto& i18n = I18n::getInstance();
            i18n.load(Entry::getInstance().getSelf().getLangDir());
            i18n.setLanguage(config->language);
            output.success(
                "Reloaded config.jsonc (enabled={}, preset={}; applies to newly generated chunks).",
                config->enabled,
                config->preset
            );
        }
    );

    logger.info("Registered /terra command (status | info | village | preset | reload).");
}

} // namespace

void registerTerrainCommands() {
    if (ll::service::getCommandRegistry(false)) {
        registerCommandsNow();
        return;
    }
    auto& bus = ll::event::EventBus::getInstance();
    if (!gCommandRegisterListener) {
        gCommandRegisterListener = bus.emplaceListener<ll::event::ServerCommandRegisterEvent>(
            [](ll::event::ServerCommandRegisterEvent&) { registerCommandsNow(); }
        );
    }
}

void unregisterTerrainCommands() {
    if (gCommandRegisterListener) {
        ll::event::EventBus::getInstance().removeListener(gCommandRegisterListener);
        gCommandRegisterListener.reset();
    }
}

} // namespace terra_reshape::debug
