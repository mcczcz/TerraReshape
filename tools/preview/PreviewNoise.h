#pragma once

#include <cstdint>
#include <memory>

// 独立可执行文件中的采样器。与模组共用的计算代码只接收这个类型的引用。
struct OverworldNoises3d {
    struct Values {
        float offset, factor, jag;
        float temperature, humidity, continentalness, erosion;
    };

    explicit OverworldNoises3d(uint64_t seed);
    ~OverworldNoises3d();
    Values sample(int x, int z) const noexcept;
    float blended(int quartX, int cellY, int quartZ) const noexcept;

private:
    struct Fields;
    std::unique_ptr<Fields> fields;
};
