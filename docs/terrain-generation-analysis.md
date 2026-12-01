# 原版地形增强：IDA 分析与实现方案

## 目标

保持原版海陆轮廓和群系分布，增强内陆丘陵、山脊和谷地的层次。首版只影响新生成的区块；已生成区块不会自动重塑。

## 已确认的生成链

当前项目构建为 Windows 服务端，使用 LeviLamina 26.60.10。对应头文件位于本机该版本的 server 包；IDA 打开的 BDS 与头文件包不是同一个版本标签，所以下面的地址仅用于当前 IDA 数据库，不能写进跨版本模组。

IDA 中能对上的主要类型和调用关系：

1. `OverworldGeneratorMultinoise::generateDensityCellsForChunk` 进入地形密度网格生成，最终由高度准备流程把正密度写成固体地形。密度计算依赖地形采样缓存中的 `offset`、`factor` 和 `jag`。
2. `OverworldNoises3d` 持有温度、湿度、大陆度、侵蚀度、奇异度、偏移和山脊噪声，以及 `TerrainShaper`。IDA 的 `sub_1485D6300` 初始化这组对象；`sub_1485E3B80` 按区块采样网格计算样条输出并填充缓存。
3. `ChunkLocalNoiseCache::CacheEntry` 在 LeviLamina 头文件中有已翻译字段：`continentalness`、`weirdness`、`erosion`、`offset`、`factor`、`jag` 等。密度路径会使用这些地形量；它们是否也供 preliminary surface 估算复用，仍需继续确认。
4. IDA 字符串交叉引用定位到地形样条实现：`buildOverworld` 对应 `sub_148470050`，其输出包含 `offsetSpline`、`factorSpline` 和 `jaggednessSpline`。相关调用把大陆度、侵蚀度、脊线和奇异度作为样条输入。

因此，直接在 `generateDensityCellsForChunk` 返回的最终网格上加高度偏移，容易与预估地表高度及群系采样脱节；只改群系采样也不会改变真正的地形密度。应在共同的地形采样缓存层调整塑形值，或改动原版样条构造，使密度路径和地表估算使用同一结果。

## IDA 调用链补充

针对 `sub_1485E3B80`、`sub_1485E4A30` 的交叉引用和反编译进一步确认：

- `sub_1485E3B40` 是一个薄包装，调用 `sub_1485E3B80(a2, a3, a1 + 2448, *(a1 + 3416), *(a1 + 3424))` 后返回 `a2`。它和 `sub_1485E4590` 都会进入 `sub_1485E3B80`；后者随后调用 `sub_1485E4A30`。
- `sub_1485E69E0` 也调用 `sub_1485E4A30`，之后继续走 `sub_1485E5DE0` 等路径。IDA 中 `sub_1485E69E0` 和 `sub_1485E3B40` 的引用来自数据区的间接引用，而不是普通直接调用。
- 因而目前能确认两条路径共享 `sub_1485E4A30` 这一计算助手，但还不能据此断言 `sub_1485E69E0` 与 `sub_1485E3B80` 读取同一个 `ChunkLocalNoiseCache::CacheEntry`，也不能断言 preliminary surface 估算走其中哪一条。
- IDA 的函数名数据库没有 `getPreliminarySurfaceLevel` / `generateDensityCellsForChunk` 这类可直接查到的名字。字符串搜索命中的 `PreliminarySurfaceLevel` 是性能统计项，不是生成函数本身；它不能作为调用关系证据。

这使实现入口仍不能定为 `computeNoiseValues`：要先从间接分发槽及其对象类型确认两条消费者路径，再把目标 IDA 函数和 LeviLamina 头文件里的正式方法对应起来。当前 IDA 地址只用于本数据库的分析定位。

## 首版地形设计

- 保留原版大陆度、侵蚀度、温度、湿度及群系选择输入。
- 在原版 `offset` 上叠加低频、连续且按世界种子确定的丘陵/谷地偏移；低频控制大地貌，不以每区块随机数制造接缝。
- 仅在原版脊线和低侵蚀区域提高 `jag` 的幅度，使用带正负号的噪声值；不要把 `jag` 截断为非负数，因为正负方向决定峰谷变化。
- 适量调整 `factor` 来改变山坡起伏强度，避免全域抬高地表或改变海平面周围的平坦度。
- 起步先做温和幅度，并做配置项；之后根据实机效果再确定数值，不把数值猜测写成固定设计。

## 实现入口与 API 限制

候选入口仍是 `OverworldNoises3d::computeNoiseValues(DividedPos2d<4> const&)` 或其内部填充缓存的函数。它产生的 `ChunkLocalNoiseCache::CacheEntry` 有可读字段，理论上可在不改气候轴的情况下只调 `offset`、`factor`、`jag`；但尚未证实它同时服务密度和 preliminary surface 两条路径，因此暂不把它定为实现入口。正式 Hook 前还要确认目标构建的符号、ABI 和两条路径的缓存关系。

另一条路径是改 `TerrainShaper::buildOverworld` 构造出的样条，但 `TerrainShaper` 的样条成员含不可见的 `ToFloatFunction<TerrainShaper::Point>` 类型；当前 server 头文件将 `ToFloatFunction` 声明为空类，且相关样条 API 标为 `MCNAPI`。因此不能仅凭当前头文件安全构造或替换样条，也不能直接调用这些未开放函数。

下一步应先在目标 BDS 版本中用 IDA 确认 `computeNoiseValues` 的符号和返回 ABI，再从 `ChunkLocalNoiseCache` 两条消费者路径验证共同缓存的使用范围。若该入口为 `MCNAPI` 且无法通过稳定的已开放 Hook 识别符定位，需要先申请对应 API/成员开放；不要把当前数据库地址写死成通用 Hook 地址。

## 建议开发顺序

1. 对目标版本确认函数符号、ABI 和消费者调用关系。
2. 用一个最小的确定性 `offset` 修正验证地形密度与预估地表是否一致。
3. 再加入脊线条件下的 `jag` 增强和配置项。
4. 观察新建区块的接缝、海岸、洞穴、结构和群系边界；需要时调整只影响目标地貌的门控条件。
5. 完成后再决定是否支持客户端本地世界。当前模板默认只构建 server。

IDA 绝对地址只用于定位当前分析文件：例如 `sub_148470050`、`sub_1485D6300`、`sub_1485E3B80`。发布代码应使用经确认的 API 符号/Hook 标识，不依赖这些绝对地址。
