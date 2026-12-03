# TerraReshape

基于 LeviLamina (BDS 26.60.10) 的宏大地貌与多维度地形增强模组，涵盖主世界宏大地貌、洞穴系统、下界、末地及地表岩层微装饰。

## 地形预设与升级

配置版本 3 起，主世界地形以原版 offset 为基准叠加增量，不再把内陆压成统一的低地基面。原版的平原、河谷、沼泽、海岸和山峰都会保留，模组只在其上按地貌分区改变起伏。

世界被软 Voronoi 划分为约 2000 格的地貌区，每区一种地貌，边界平滑过渡：

| 地貌 | 特点 |
| :--- | :--- |
| vanilla | 不做改动的原版对照区 |
| hills | 子类型：宽缓长丘 / 破碎丘陵 / 沿走向排列的鼓丘群 |
| plateau | 陡崖围成的平顶方山，层高逐层浮动；子类型：大方山 / 破碎台地。峡谷在此加深 |
| alpine | 子类型：尖锐分叉脊 / 圆缓老山 / 深谷切割峰群 |
| karst | 子类型：峰林（孤立陡壁塔峰）/ 峰丛（锥峰底座相连） |
| basin | 内陆下沉盆地，低于海平面处自动积水成湖；子类型：单一大盆地 / 多个小盆地 |
| cuesta | 单面山：沿倾向缓升的岩层面以陡崖断开，多级陡崖平行排列；峡谷在此加深 |
| folded | 平行岭谷：褶皱长岭沿走向起伏、倾伏；子类型：窄岭宽谷 / 宽缓背斜 |
| volcano | 火山群：层状火山与大火口破火山口，地表为玄武岩、黑石，火口内有熔岩湖 |
| butte | 孤丘：平原上散落的平顶方山残丘或圆顶岛山 |

每个分区都会按自身 hash 抽取振幅、水平尺度、走向和子类型（`cellVariation`），同类地貌的相邻分区也各不相同。`terrainAffinity` 让地貌偏向合适的原版地形：高山、褶皱偏向原版高地，盆地、峰林、孤丘偏向原版低地，不合适处退回原版。

海岸由独立的 `coast` 分区处理，生成海崖、海蚀柱、离岸小岛和峡湾。检测到两岸抬高的原版河谷时，海崖、海蚀柱和离岸小岛会减弱。自定义河道在低地以 Y=61 为河床目标，高地河床相对已塑形地表最多再下切约 32 格。

各地貌的出现概率和幅度在 `landforms`、`coast` 中配置。`/terra info` 可查看脚下的分区权重、各贡献分区的子类型与个体参数、海岸风格和 offset 变化。

### 地表材质表

群系选择读到的是衰减后的 offset，但 depth = 1 - Y/128 + offset 中两项随地表抬升相互抵消，被抬高的地表仍可能选到低地群系（例如 Y=230 的 plains）。`decoration` 因此按高度、坡度和地貌重写地表，不依赖群系是否为山地类：

- 雪线（`snowLineY`）以上缓坡铺雪、陡坡露岩；裸岩线（`rockLineY`）以上的坡面换成石头、安山岩与砾石。原版高地群系（peaks、slopes、grove、meadow 等）不改。
- 改造分区的崖壁按高度分层换材质（`strataBands`），干旱群系用陶瓦色带；陡崖脚下堆积碎石坡（`screeChance`）。
- 火山锥铺玄武岩、黑石、凝灰岩，火口内为岩浆块与熔岩湖（`volcanicSurface`）。
- 海崖顶上的沙滩群系换成草皮，陡处露岩。
- 高地湖泊由地形和装饰共用湖盆、环堤与水位，可横跨多个区块。`tarnChance` 控制每个 384 格网格的候选概率。崖壁瀑布继续由 `waterfallChance` 控制。

`overworld.mountainFactor` 控制崎岖地貌的密度梯度：factor 越小，3D 噪声越明显，山体越陡峭破碎；台地和盆地会自动略微提高 factor，使顶面和谷底更平整。原版传入的 `factor` 已乘以 128，模组保留该尺度，只乘倍率。`/terra info` 默认读取脚下主世界采样点的 offset、factor 和 jag，也可以传参覆盖 offset 和 factor。无法获取主世界噪声时使用参考值 -0.35、448 和 0。

`peakHeight` 是峰顶软上限的参考高度，随区域浮动 ±10%，在上限前 24 格开始连续压缩，不会形成平顶。它只限制新增部分，原版自身更高的山峰不受影响。

版本 4 新增 `coast` 段和 `landforms`、`decoration` 中的若干键，缺失时自动使用默认值，`coast` 段会自动补写进配置文件。

版本 3 删除了 `ridgeAmplitude`、`factorScale`、`mountainThreshold`、`lowlandHeight`、`mountainHeight`；旧配置中的这些键会被忽略。`landforms` 段缺失时会自动补齐默认值。升级后建议执行 `/terra preset grand`，按新参数重写主世界配置；需要更平缓时执行 `/terra preset vanilla_plus`。这些预设也会设置洞穴、下界和末地的强度。

地形改动只影响新生成的区块，已有山体不会自动改变。建议在新世界观察效果；在旧世界探索新区块时，新旧生成规则交界处可能出现高差。

## 离线预览主世界地形

在项目目录的 PowerShell 中运行以下命令。脚本使用本项目的 xmake 工具链构建预览程序，读取 `config.jsonc`，无需启动游戏或服务端。

```powershell
.\scripts\preview-terrain.ps1
```

默认种子为 42，中心为 X=0、Z=0，图像为 512×512 像素，每像素 4 格，北向朝上。输出目录为 `build/preview`。

- `terrain.png` 用固定海拔色带和西北向光照显示宏观高度。蓝色表示估算高度低于海平面。
- `surface.png` 用绿色表示低矮植被倾向，沙黄色表示裸地，红褐色表示孤丘坡脚落石。灰色表示这三项权重都很低。

对比参数时，固定种子、中心和步长，给两次运行指定不同输出目录。

```powershell
.\scripts\preview-terrain.ps1 -Seed 42 -CenterX 512 -CenterZ 256 -Size 512 -Step 2 -Output build/before
# 调整 config.jsonc 后再次生成
.\scripts\preview-terrain.ps1 -Seed 42 -CenterX 512 -CenterZ 256 -Size 512 -Step 2 -Output build/after
```

也可以用 `-Config` 指向另一份 JSONC 配置。预览与模组共用主世界宏观塑形和地表权重代码，原版基础高度与气候使用按种子确定的近似值。图中显示宏观起伏和装饰权重，实际世界的三维密度、洞穴及逐方块装饰需要在基岩版中生成。

## 构建

```bash
xmake f -y -m release
xmake
```
