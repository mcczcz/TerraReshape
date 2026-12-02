#pragma once

#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <unordered_map>

struct OverworldNoises3d;

namespace terra_reshape::core {

enum class DimensionKind : uint8_t {
    Overworld,
    Nether,
    TheEnd,
};

struct GeneratorBinding {
    uint64_t      seed      = 0;
    DimensionKind dimension = DimensionKind::Overworld;
    OverworldNoises3d const* noises = nullptr;
};

// Thread-safe registry mapping WorldGenerator / OverworldNoises3d / ChunkBlenderFactory pointers to world seed.
class WorldContext {
public:
    static WorldContext& getInstance();

    void registerGenerator(void const* generator, uint64_t seed, DimensionKind dim, OverworldNoises3d const* noises = nullptr);
    void registerAuxPointer(void const* auxPtr, GeneratorBinding binding);
    void unregisterPointer(void const* ptr);
    void clear();

    [[nodiscard]] std::optional<GeneratorBinding> find(void const* ptr) const;
    [[nodiscard]] uint64_t                        latestSeed(DimensionKind dim) const noexcept;

private:
    WorldContext() = default;

    mutable std::shared_mutex                         mMutex;
    std::unordered_map<void const*, GeneratorBinding> mBindings;
    uint64_t                                          mLatestOverworldSeed = 0;
    uint64_t                                          mLatestNetherSeed    = 0;
    uint64_t                                          mLatestEndSeed       = 0;
};

void registerWorldContextHooks();
void bindLoadedGenerators();
void unregisterWorldContextHooks();

} // namespace terra_reshape::core
