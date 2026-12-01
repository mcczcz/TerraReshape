# Hook 逆向分析与特征码清单（BDS 26.60.10 / win-x64）

本文档记录在目标二进制 `bedrock_server_mod.exe`（LeviLamina `26.60.10`，`imagebase = 0x140000000`）中已核实的生成器虚表、调用链、ABI 与唯一特征码，供 `src/Core/Signatures.h` 与后续 Phase 2–4 实现使用。

## 1. 核心逆向结论（解决前期最大疑问）

1. **`OverworldNoises3d::computeNoiseValues` 已被编译器完全内联**：
   - 分别被内联进了 `OverworldGeneratorMultinoise::createNoiseCache(static)`（`0x1485E3B80`）和 `OverworldGeneratorMultinoise::$getPreliminarySurfaceLevel`（`0x1485E5DE0`）。
   - 这意味着仅 Hook `createNoiseCache` 不会自动同步 `getPreliminarySurfaceLevel`；必须找两者的**共同收敛点**。
2. **共同收敛点已找到：`OverworldGeneratorMultinoise::_attenuateOffsetAndFactor`（`0x1485E31F0`）**：
   - 全二进制恰好且仅有 **2 处调用者**：
     - `0x1485E4166` ← `createNoiseCache`（地形密度网格路径，每次对 `(offset, factor, jag)` 衰减后写入 `ChunkLocalNoiseCache::CacheEntry`）
     - `0x1485E6192` ← `$getPreliminarySurfaceLevel`（结构放置 / 预估地表高度 / 含水层路径）
   - 结论：**在 `_attenuateOffsetAndFactor` 处介入，能保证地形密度网格、结构高度、含水层和 `PreliminarySurfaceLevel` 使用完全一致的 `(offset, factor, jag)`！**
3. **洞穴与 3D 密度网格主入口**：
   - `OverworldGeneratorMultinoise::_generateDensityCellsForChunk`（`0x1485E4A30`）计算 `5×5×41` 密度网格（包含地表地形 + 洞穴 `Cavifier` + `NoodleCavifier` 叠加），全二进制仅有 2 处调用者：
     - `0x1485E4893` ← `$generateDensityCellsForChunk`（虚表槽位 55）
     - `0x1485E6EE7` ← `$_prepareHeights`（虚表槽位 62）
   - 在 `_generateDensityCellsForChunk` 出口（或叠加其内部洞穴贡献）即可统一重塑主世界 3D 地形与洞穴密度。
4. **多维度生成器构造函数均为已导出 `MCAPI`**：
   - `OverworldGeneratorMultinoise::$ctor`（`0x1485D6300`）
   - `NetherGenerator::$ctor`（`0x14859DE20`）
   - `TheEndGenerator::$ctor`（`0x14A55A1E0`）
   - 同时 `TheEndGenerator::getIslandHeightValue` 本身也是已导出 `MCAPI`。
   - 借由 `$ctor` 可以在实例构造完成时：
     - 绑定 `generator*` / `&mCommonNoise` / `mChunkBlenderFactory.get()` / `mFixedChunkBlender.get()` 到 64 位世界种子（见 `src/Core/WorldContext.cpp`）。
     - 通过主虚表槽位直接拿到 `MCNAPI` 虚函数地址，并以特征码作为交叉验证/回退（见 `src/Core/HookResolver.cpp`）。

---

## 2. 生成器虚表与关键槽位（win-x64）

### `OverworldGeneratorMultinoise`（主虚表 `0x14B035340`，次虚表 `0x14B035538`）
| 槽位 | 方法 | IDA 地址（26.60.10） | 说明 |
| :---: | :--- | :---: | :--- |
| 55 | `$generateDensityCellsForChunk` | `0x1485E4590` | 分配 `NoodleCavifier`、调 `createNoiseCache` 与 `_generateDensityCellsForChunk` |
| 59 | `$createNoiseCache` | `0x1485E3B40` | 薄包装，转发至静态 `createNoiseCache(0x1485E3B80)` |
| 62 | `$_prepareHeights` | `0x1485E69E0` | 区块高度与方块体积填充主函数 |
| 64 | `$getPreliminarySurfaceLevel` | `0x1485E5DE0` | 同时位于次虚表 `0x14B035538` 槽位 1 |

### `NetherGenerator`（主虚表 `0x14B034920`）
| 槽位 | 方法 | IDA 地址（26.60.10） | 说明 |
| :---: | :--- | :---: | :--- |
| 46 | `$prepareHeights` | `0x1485A0BB0` | 下界 3D 噪声密度网格与方块填充主函数 |

### `TheEndGenerator`（主虚表 `0x14B0AB790`）
| 槽位 | 方法 | IDA 地址（26.60.10） | 说明 |
| :---: | :--- | :---: | :--- |
| 46 | `$prepareHeights` | `0x14A55BD30` | 末地 3D 密度网格与岛屿方块填充主函数 |

---

## 3. MSVC x64 ABI 关键注意事项（供 Phase 2–4 Hook 原型对照）

1. **`OverworldGeneratorMultinoise::_attenuateOffsetAndFactor`（`0x1485E31F0`）**：
   - 原型：`static TerrainInfo _attenuateOffsetAndFactor(DividedPos2d<4> worldQuartPos, TerrainInfo defaultTerrainInfo, ChunkBlender const* testFixedChunkBlender, ChunkBlenderFactory& chunkBlenderFactory)`
   - **重要 ABI**：`TerrainInfo` 大小为 12 字节（3 个 `float`：`offset` / `factor` / `jag`，非 2 的幂次），MSVC x64 下通过 **隐藏输出指针 RVO（`rcx`）返回**，且值参 `defaultTerrainInfo` 同样通过 **隐藏指针（`r8`）传入**：
     - `rcx`: `TerrainInfo* outResult`（返回值也返回 `outResult`）
     - `rdx`: `uint64_t worldQuartPos`（低 32 位 `quartX`，高 32 位 `quartZ`）
     - `r8`: `TerrainInfo const* defaultTerrainInfo`（`[0]=offset, [1]=factor, [2]=jag`）
     - `r9`: `ChunkBlender const* testFixedChunkBlender`
     - `[rsp+28h]`: `ChunkBlenderFactory* chunkBlenderFactory`
   - 关联种子的方式：用 `chunkBlenderFactory`（或 `testFixedChunkBlender`）到 `WorldContext` 查 `seed`（已在 `OverworldCtorHook` 注册）。
2. **`OverworldGeneratorMultinoise::_generateDensityCellsForChunk`（`0x1485E4A30`）**：
   - 返回类型 `Util::MultidimensionalArray<float, 5, 5, 41>` 体积较大，同样走 MSVC 隐藏返回指针：
     - `rcx`: `OverworldGeneratorMultinoise const* self`
     - `rdx`: `MultidimensionalArray<float, 5, 5, 41>* outCells`
     - `r8`: `ChunkPos const* chunkPos`
     - `r9`: `ChunkLocalNoiseCache const* noiseCache`
     - `[rsp+28h]`: `NoodleCavifier*`
     - `[rsp+30h]`: `OreVeinifier*`
3. **`NetherGenerator::$prepareHeights` / `TheEndGenerator::$prepareHeights`**：
   - `rcx`: `this`
   - `rdx`: `BlockVolume* box`
   - `r8`: `ChunkPos const* chunkPos`
   - `r9`: `std::vector<short>* ZXheights`
   - `[rsp+28h]`: `bool factorInBeardsAndShavers`

---

## 4. 地形梯度尺度复核

`TerrainShaper::buildOverworld`（`0x148470050`）将 `GLOBAL_OFFSET` 与 `FACTOR_SCALER` 写为 `0x43000000BF00F5C3`，其中高 32 位 `0x43000000` 即浮点数 **128.0**。`createNoiseCache` 在 `0x1485E4025` 将 factor 样条结果乘以 `OverworldNoises3d + 900` 的该缩放量；地表预估在 `0x1485E615A` 也使用相同的乘法。

因此 `_attenuateOffsetAndFactor` 的 factor 输入已经是缩放后的值。例如样条 factor=3.5 对应输入 **448**，不能将该输入截到 12。旧代码中的 `[0.45, 12]` 限幅大幅削弱了高度梯度，使最终地表更容易被原版混合噪声主导。本次移除此限幅，仅保留 `factorScale` 倍率；同时将诊断命令的默认参考输入修正为 448。这是静态调用链与常量核查结果，最终坡面效果仍需游戏内验证。

## 5. 已验证唯一特征码（均在 `.text` 中 `count == 1`）

详见 [src/Core/Signatures.h](../src/Core/Signatures.h)：

| 符号 | 验证地址 | 字节数 |
| :--- | :---: | :---: |
| `OverworldGeneratorMultinoise::_attenuateOffsetAndFactor` | `0x1485E31F0` | 24 |
| `OverworldGeneratorMultinoise::createNoiseCache(static)` | `0x1485E3B80` | 108 |
| `OverworldGeneratorMultinoise::_generateDensityCellsForChunk` | `0x1485E4A30` | 25 |
| `OverworldGeneratorMultinoise::$getPreliminarySurfaceLevel` | `0x1485E5DE0` | 76 |
| `OverworldGeneratorMultinoise::$generateDensityCellsForChunk` | `0x1485E4590` | 37 |
| `OverworldGeneratorMultinoise::$_prepareHeights` | `0x1485E69E0` | 25 |
| `NetherGenerator::$prepareHeights` | `0x1485A0BB0` | 25 |
| `TheEndGenerator::$prepareHeights` | `0x14A55BD30` | 25 |

> 说明：这些绝对地址仅作 26.60.10 IDA 调研交叉核对记录，运行时代码不硬编码任何绝对地址，统一经 `HookResolver`（虚表槽位优先 / 特征码扫描回退，失败优雅降级）。
