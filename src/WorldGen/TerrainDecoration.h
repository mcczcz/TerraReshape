#pragma once

namespace terra_reshape::worldgen {

struct DecorationHooks {
    bool strongholds{}, residents{}, water{}, surface{}, decoration{}, trees{};
};
DecorationHooks decorationHooks();
void registerTerrainDecorationHook();
void unregisterTerrainDecorationHook();

} // namespace terra_reshape::worldgen
