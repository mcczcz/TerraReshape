#pragma once
#include <vector>

class WorldGenerator;
class ChunkPos;
class BoundingBox;

namespace terra_reshape::worldgen {
bool structureQueryActive();
void registerStructureTerrain();
void unregisterStructureTerrain();
int structureSurfaceY(WorldGenerator& gen, int x, int z, int baseY);
std::vector<BoundingBox> structureBounds(WorldGenerator& gen, BoundingBox const& box, ChunkPos const* owner = nullptr);
} // namespace terra_reshape::worldgen
