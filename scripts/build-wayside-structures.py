"""生成主世界散落建筑。运行 python scripts/build-wayside-structures.py（依赖 nbtlib）。"""
from pathlib import Path
from runpy import run_path
from nbtlib import Byte, Compound, File, Int, List, Short, String

OUTPUT = Path(__file__).resolve().parents[1] / "packs/TerraReshape_BP/structures/terrareshape/wayside"
block_states = run_path(str(Path(__file__).with_name("build-village-structures.py")))["block_states"]
STONE, MOSS, BRICK = "cobblestone", "mossy_cobblestone", "stone_bricks"
SAND, CUT, CLAY = "sandstone", "cut_sandstone", "orange_terracotta"
WOOD, LOG, FENCE = "spruce_planks", "spruce_log", "spruce_fence"


class Site:
    # 模板北侧为入口。正中七格做地基，最外圈只留给挑檐和伸出的横梁。
    def __init__(self, floor=STONE):
        self.blocks = {}
        self.actors = {}
        self.fill(1, 0, 1, 7, 0, 7, floor)
        self.fill(1, 1, 1, 7, 3, 7, "air")

    def put(self, x, y, z, name, **states):
        assert 0 <= x <= 8 and 0 <= z <= 8 and y >= 0
        self.blocks[x, y, z] = (name, tuple(states.items()))

    def fill(self, x, y, z, x2, y2, z2, name, **states):
        for i in range(x, x2 + 1):
            for j in range(y, y2 + 1):
                for k in range(z, z2 + 1):
                    self.put(i, j, k, name, **states)

    def posts(self, corners, height, block=LOG):
        for x, z in corners:
            self.fill(x, 1, z, x, height, z, block)

    def frame(self, x, z, x2, z2, y, block):
        for i in (x, x2):
            self.fill(i, y, z, i, y, z2, block)
        for k in (z, z2):
            self.fill(x, y, k, x2, y, k, block)

    def roof(self, y, front=0, back=8, wood="spruce", width=4):
        # 双坡屋顶，山墙封口，屋脊贯通。
        for i in range(width):
            for side, direction in ((-1, 0), (1, 1)):
                x = 4 + side * (width - i)
                self.fill(x, y+i, front, x, y+i, back, wood+"_stairs", weirdo_direction=Int(direction))
            for z in (front+1, back-1):
                self.fill(5-width+i, y+i, z, 3+width-i, y+i, z, wood+"_planks")
        self.fill(4, y+width, front, 4, y+width, back, wood+"_log", pillar_axis=String("z"))

    def cabin(self, wall, timber="spruce", front=2):
        for y in range(1, 4):
            self.frame(1, front, 7, 7, y, wall)
        self.posts([(1, front), (7, front), (1, 7), (7, 7)], 4, timber+"_log")
        self.fill(2, 0, front+1, 6, 0, 6, timber+"_planks")
        for x in (1, 7):
            self.fill(x, 2, 4, x, 2, 5, "glass_pane")
        self.put(5, 2, front, "glass_pane")
        for y in (1, 2):
            self.put(4, y, front, "wooden_door" if timber == "oak" else timber+"_door",
                     **{"minecraft:cardinal_direction": String("north"), "upper_block_bit": Byte(y == 2),
                        "open_bit": Byte(0), "door_hinge_bit": Byte(0)})
        self.roof(4, front-1, 8, timber)
        self.fill(2, 4, front+1, 6, 4, 6, timber+"_planks")
        self.put(4, 3, 5, "lantern", hanging=Byte(1))

    def ladder(self, x, z, height, backing):
        self.fill(x, 1, z+1, x, height, z+1, backing)
        self.fill(x, 1, z, x, height, z, "ladder", facing_direction=Int(2))

    def bed(self, x, z, color):
        for head in (0, 1):
            self.put(x, 1, z+head, "bed", direction=Int(0), head_piece_bit=Byte(head), occupied_bit=Byte(0))
            self.actors[x, 1, z+head] = {"id": String("Bed"), "color": Byte(color)}

    def pantry(self, x, z, *supplies):
        self.put(x, 1, z, "chest", **{"minecraft:cardinal_direction": String("north")})
        items = [Compound({"Name": String("minecraft:"+name), "Count": Byte(count), "Damage": Short(0),
                           "Slot": Byte(3+7*i), "WasPickedUp": Byte(0)}) for i, (name, count) in enumerate(supplies)]
        self.actors[x, 1, z] = {"id": String("Chest"), "Items": List[Compound](items)}

    def save(self, name):
        # 残垣只替换已有石材，保留缺口、踏脚面和承重位置。
        if name in {"broken_gate", "forest_shrine", "old_well", "overgrown_temple",
                    "moss_aqueduct", "ruined_beacon", "broken_windmill", "ruined_sawmill"}:
            for (x, y, z), (block, _) in self.blocks.items():
                wear = (x*7 + y*13 + z*3 + x*z) % 11
                if block in (STONE, MOSS) and wear < 4:
                    self.put(x, y, z, STONE if block == MOSS else MOSS)
                if block == BRICK and wear < 5:
                    self.put(x, y, z, "cracked_stone_bricks" if wear < 2 else "mossy_stone_bricks")
        height = 1 + max(y for x, y, z in self.blocks)
        def index(x, y, z):
            return (x*height + y)*9 + z
        layer = [-1]*(81*height)
        palette, ids = [], {}
        for point, entry in self.blocks.items():
            if entry not in ids:
                ids[entry] = len(palette)
                block, states = entry
                palette.append(Compound({"name": String("minecraft:"+block), "version": Int(18168865),
                                         "states": Compound(block_states(block) | dict(states))}))
            layer[index(*point)] = ids[entry]
        actors = {}
        for (x, y, z), data in self.actors.items():
            data.update(x=Int(x), y=Int(y), z=Int(z), isMovable=Byte(1))
            actors[str(index(x, y, z))] = Compound({"block_entity_data": Compound(data)})
        default = Compound({"block_palette": List[Compound](palette), "block_position_data": Compound(actors)})
        structure = Compound({"block_indices": List[List[Int]]([List[Int](layer), List[Int]([-1]*len(layer))]),
                              "entities": List[Compound]([]), "palette": Compound({"default": default})})
        File({"format_version": Int(1), "size": List[Int]([9, height, 9]),
              "structure_world_origin": List[Int]([0, 0, 0]), "structure": structure},
             byteorder="little").save(OUTPUT / (name+".mcstructure"), gzipped=False)


def mountain():
    b = Site()
    b.cabin(BRICK, front=3)
    b.bed(2, 5, 14)
    b.bed(3, 5, 8)
    b.fill(6, 1, 6, 6, 7, 6, "brick_block")
    b.put(6, 1, 5, "furnace")
    b.pantry(5, 6, ("bread", 2), ("torch", 3))
    b.posts([(1, 1), (7, 1)], 3)
    b.fill(1, 4, 1, 7, 4, 2, WOOD)
    b.fill(2, 1, 2, 3, 1, 2, "spruce_stairs", weirdo_direction=Int(2))
    b.put(6, 1, 2, "barrel")
    b.put(4, 3, 1, "lantern", hanging=Byte(1))
    b.save("mountain_inn")

    b = Site("andesite")
    for x in (1, 7):
        b.fill(x, 1, 2, x, 2, 7, STONE)
    b.fill(2, 1, 7, 6, 3, 7, STONE)
    b.posts([(2, 2), (6, 2), (2, 6), (6, 6)], 3)
    b.roof(3, 1, 8, width=3)
    b.bed(3, 5, 13)
    b.put(5, 1, 6, "crafting_table")
    b.fill(6, 1, 3, 6, 1, 5, LOG, pillar_axis=String("z"))
    b.pantry(2, 4, ("coal", 2), ("baked_potato", 2))
    b.put(2, 1, 1, "lantern")
    b.save("pass_shelter")

    b = Site("gravel")
    b.posts([(2, 2), (6, 2), (2, 6), (6, 6)], 10)
    for y in (3, 6):
        b.frame(2, 2, 6, 6, y, WOOD)
    b.fill(1, 7, 1, 7, 7, 7, WOOD)
    b.frame(1, 1, 7, 7, 8, FENCE)
    b.ladder(4, 5, 7, LOG)
    b.roof(10, 0, 8)
    b.frame(1, 1, 7, 7, 10, WOOD)
    for z in (2, 6):
        b.fill(1, 10, z, 7, 10, z, LOG, pillar_axis=String("x"))
    b.put(2, 9, 3, "lantern", hanging=Byte(1))
    b.put(2, 10, 3, WOOD)
    b.put(5, 8, 3, "cartography_table")
    b.fill(2, 1, 2, 2, 2, 2, BRICK)
    b.fill(6, 1, 2, 6, 2, 2, BRICK)
    b.save("watchtower")

    # 矿口后半段埋进山坡，塌方封住巷道。
    b = Site("gravel")
    for x in (1, 7):
        b.fill(x, 1, 3, x, 4, 7, "stone")
    b.fill(2, 4, 3, 6, 4, 7, "andesite")
    for z in (2, 5):
        b.posts([(2, z), (6, z)], 3, "dark_oak_log")
        b.fill(2, 4, z, 6, 4, z, "dark_oak_log", pillar_axis=String("x"))
    b.fill(2, 1, 7, 6, 3, 7, "stone")
    b.fill(3, 1, 6, 5, 2, 6, "gravel")
    b.fill(4, 1, 1, 4, 1, 5, "rail", rail_direction=Int(0))
    b.put(2, 1, 4, "coal_ore")
    b.put(5, 3, 5, "web")
    b.put(1, 1, 2, "barrel")
    b.pantry(6, 1, ("torch", 4), ("stick", 3))
    b.save("collapsed_mine")

    b = Site("andesite")
    for i, block in enumerate((STONE, "cracked_stone_bricks", BRICK)):
        b.fill(1+i, 1+i, 1+i, 7-i, 1+i, 7-i, block)
    b.fill(3, 4, 3, 5, 4, 5, LOG)
    b.put(4, 5, 4, "campfire", extinguished=Byte(0), **{"minecraft:cardinal_direction": String("north")})
    b.posts([(1, 1)], 7)
    b.fill(2, 6, 1, 3, 7, 1, "red_wool")
    b.put(4, 7, 1, "white_wool")
    b.save("signal_pyre")

    b = Site(MOSS)
    for x, h in ((1, 6), (6, 4)):
        b.fill(x, 1, 3, x+1, h, 5, BRICK)
        b.fill(x, 2, 3, x+1, 2, 3, "chiseled_stone_bricks")
        b.fill(x, h, 3, x+1, h, 5, "cracked_stone_bricks")
    b.fill(2, 5, 3, 3, 6, 5, MOSS)
    b.fill(4, 6, 3, 4, 6, 5, BRICK)
    b.fill(5, 1, 5, 6, 1, 6, "cracked_stone_bricks")
    b.put(2, 1, 2, "gravel")
    b.save("broken_gate")


def woods():
    b = Site("coarse_dirt")
    for x, h in ((1, 2), (2, 3), (3, 2)):
        b.fill(x, 1, 3, x, h, 7, LOG, pillar_axis=String("z"))
    b.posts([(4, 4), (7, 4), (4, 7), (7, 7)], 3)
    b.fill(4, 4, 4, 8, 4, 8, WOOD)
    b.put(6, 1, 6, "crafting_table")
    b.put(6, 3, 5, "lantern", hanging=Byte(1))
    b.fill(4, 1, 1, 6, 1, 1, "oak_log", pillar_axis=String("x"))
    b.put(1, 1, 1, "oak_log")
    b.pantry(5, 6, ("stick", 5), ("apple", 2))
    b.save("logging_camp")

    b = Site("coarse_dirt")
    b.fill(1, 1, 2, 5, 2, 6, "mud_bricks")
    b.fill(2, 3, 3, 4, 3, 5, "mud")
    b.fill(3, 4, 4, 3, 5, 4, "brick_block")
    b.put(3, 1, 2, "furnace")
    b.put(3, 2, 2, "blackstone")
    b.fill(6, 1, 3, 7, 1, 7, "oak_log", pillar_axis=String("z"))
    b.fill(6, 2, 4, 6, 2, 6, "oak_log", pillar_axis=String("z"))
    b.put(6, 1, 1, "barrel")
    b.save("charcoal_kiln")

    b = Site(MOSS)
    b.cabin(WOOD)
    b.bed(6, 4, 12)
    b.put(2, 1, 6, "fletching_table")
    b.put(3, 1, 6, "crafting_table")
    b.pantry(2, 3, ("arrow", 4), ("cooked_rabbit", 1))
    b.put(7, 1, 1, "target")
    b.fill(1, 1, 1, 2, 1, 1, LOG, pillar_axis=String("x"))
    b.save("hunter_cabin")

    b = Site(MOSS)
    b.fill(1, 1, 7, 7, 2, 7, STONE)
    b.posts([(1, 2), (1, 7), (5, 7)], 4)
    b.fill(1, 4, 2, 1, 4, 7, WOOD)
    b.fill(2, 4, 5, 5, 4, 7, WOOD)
    b.fill(3, 1, 2, 3, 1, 5, "dark_oak_log", pillar_axis=String("z"))
    b.fill(4, 1, 4, 6, 1, 4, WOOD)
    b.put(5, 2, 4, "stonecutter_block")
    b.put(7, 1, 2, MOSS)
    b.put(1, 3, 6, "web")
    b.save("ruined_sawmill")

    b = Site("podzol")
    b.posts([(2, 2), (6, 2), (2, 6), (6, 6)], 5, "dark_oak_log")
    b.fill(1, 5, 1, 7, 5, 7, "dark_oak_planks")
    b.frame(1, 1, 7, 7, 6, "dark_oak_fence")
    b.ladder(3, 3, 5, LOG)
    for x in (2, 6):
        b.fill(x, 6, 4, x, 8, 4, FENCE)
        b.fill(x, 6, 7, x, 8, 7, FENCE)
    b.fill(1, 9, 4, 7, 9, 7, "green_wool")
    b.put(5, 6, 6, "barrel")
    b.put(4, 8, 5, "lantern", hanging=Byte(1))
    b.save("ranger_hide")

    b = Site("moss_block")
    b.fill(2, 0, 1, 6, 0, 7, MOSS)
    b.fill(2, 1, 4, 6, 1, 7, "mossy_stone_bricks")
    for x, h in ((2, 4), (6, 2)):
        b.fill(x, 2, 5, x, h, 5, BRICK)
        b.put(x, h+1, 5, "chiseled_stone_bricks")
    b.fill(3, 2, 6, 5, 2, 6, "cracked_stone_bricks")
    b.put(4, 3, 6, "decorated_pot")
    b.put(2, 1, 2, "mossy_stone_bricks")
    b.put(6, 1, 1, "moss_carpet")
    b.save("forest_shrine")


def fields():
    b = Site("coarse_dirt")
    b.fill(1, 0, 3, 5, 0, 7, "oak_planks")
    b.fill(1, 1, 3, 1, 3, 7, "oak_planks")
    b.fill(2, 1, 7, 5, 3, 7, "oak_planks")
    b.fill(5, 1, 4, 5, 1, 6, MOSS)
    b.posts([(1, 3), (5, 7)], 4, "oak_log")
    b.fill(1, 4, 5, 3, 4, 7, "oak_planks")
    b.fill(2, 1, 6, 2, 5, 6, "brick_block")
    b.put(2, 1, 5, "furnace")
    b.put(4, 1, 6, "web")
    b.fill(6, 1, 7, 7, 1, 7, "oak_fence")
    b.put(6, 1, 2, "composter")
    b.fill(7, 1, 2, 7, 1, 3, "hay_block")
    b.pantry(3, 6, ("wheat_seeds", 3), ("bone_meal", 1))
    b.save("abandoned_farm")

    b = Site("grass_block")
    b.cabin("white_terracotta", "oak", 3)
    b.bed(2, 5, 4)
    b.put(6, 1, 6, "loom")
    b.put(6, 1, 5, "white_wool")
    b.fill(1, 1, 1, 3, 1, 1, "oak_fence")
    b.fill(5, 1, 1, 7, 1, 1, "oak_fence")
    b.put(2, 1, 2, "hay_block")
    b.put(6, 1, 2, "cauldron")
    b.save("shepherd_hut")

    b = Site("gravel")
    b.frame(2, 2, 6, 6, 1, MOSS)
    b.fill(3, 1, 3, 5, 1, 5, "water")
    b.posts([(2, 4), (6, 4)], 4, "oak_log")
    b.fill(2, 4, 4, 6, 4, 4, "oak_log", pillar_axis=String("x"))
    b.fill(2, 5, 3, 4, 5, 5, "oak_planks")
    b.put(4, 3, 4, "oak_fence")
    b.put(4, 2, 4, "cauldron")
    b.put(6, 1, 2, "cracked_stone_bricks")
    b.put(6, 2, 6, "decorated_pot")
    b.save("old_well")

    b = Site("coarse_dirt")
    b.posts([(1, 1), (7, 1), (1, 7), (7, 7)], 4, "oak_log")
    b.fill(1, 1, 7, 7, 4, 7, "oak_planks")
    b.roof(4, wood="oak")
    for x in (1, 7):
        b.fill(x, 1, 2, x, 2, 6, "oak_planks")
    b.fill(2, 1, 4, 3, 2, 6, "hay_block")
    b.fill(5, 1, 5, 6, 1, 6, "hay_block")
    b.put(5, 1, 2, "composter")
    b.put(3, 1, 1, "barrel")
    b.pantry(6, 3, ("wheat", 3), ("carrot", 2))
    b.save("hay_barn")

    b = Site("gravel")
    for x, color in ((1, "red_wool"), (5, "yellow_wool")):
        b.posts([(x, 2), (x+2, 2), (x, 6), (x+2, 6)], 3, "oak_fence")
        b.fill(x, 4, 1, x+2, 4, 6, color)
        b.fill(x+1, 4, 1, x+1, 4, 6, "white_wool")
        b.fill(x, 1, 3, x+2, 1, 3, "oak_planks")
        b.put(x+1, 2, 3, "lantern" if x == 1 else "decorated_pot")
        b.put(x+1, 1, 5, "barrel")
    b.save("wayside_market")

    b = Site("gravel")
    for y in range(1, 7):
        b.frame(2, 2, 6, 6, y, STONE if y < 3 else "white_terracotta")
    b.fill(3, 1, 2, 4, 2, 2, "air")
    b.fill(5, 4, 5, 6, 6, 6, "air")
    b.fill(1, 7, 1, 6, 7, 3, WOOD)
    b.fill(4, 5, 0, 4, 5, 2, LOG, pillar_axis=String("z"))
    for dx, dy in ((1, 1), (1, -1), (-1, 1)):
        for n in range(1, 4):
            b.put(4+dx*n, 5+dy*n, 0, WOOD)
            b.put(4+dx*n, 5+dy*(n-1), 0, "white_wool")
    b.fill(1, 1, 1, 2, 1, 1, WOOD)
    b.put(3, 1, 5, "grindstone", attachment=String("standing"), direction=Int(0))
    b.put(6, 1, 1, "hay_block")
    b.save("broken_windmill")


def drylands():
    b = Site("smooth_sandstone")
    for x in (1, 7):
        b.fill(x, 1, 2, x, 3, 7, CUT)
    b.fill(2, 1, 7, 6, 3, 7, SAND)
    b.fill(1, 4, 4, 7, 4, 7, CUT)
    b.posts([(2, 1), (6, 1)], 3, "acacia_fence")
    for x in range(2, 7):
        b.fill(x, 4, 1, x, 4, 3, "orange_wool" if x%2 else "white_wool")
    b.bed(2, 5, 1)
    b.put(6, 1, 6, "barrel")
    b.put(6, 1, 2, "cauldron")
    b.put(4, 3, 4, "lantern", hanging=Byte(1))
    b.pantry(5, 6, ("bread", 2), ("lead", 1))
    b.save("caravan_rest")

    b = Site(CUT)
    b.frame(1, 2, 7, 7, 1, SAND)
    b.fill(2, 1, 3, 6, 1, 6, "water")
    b.posts([(1, 2), (7, 2), (1, 7), (7, 7)], 3, "chiseled_sandstone")
    b.frame(1, 2, 7, 7, 4, CUT)
    b.fill(2, 4, 5, 6, 4, 6, "white_wool")
    b.put(2, 1, 1, "decorated_pot")
    b.put(6, 1, 1, "decorated_pot")
    b.save("desert_cistern")

    b = Site("hardened_clay")
    b.fill(1, 1, 4, 5, 3, 7, "brick_block")
    b.fill(2, 1, 4, 4, 2, 5, "air")
    b.fill(2, 4, 5, 4, 4, 6, CLAY)
    b.fill(3, 5, 6, 3, 6, 6, "brick_block")
    b.put(3, 1, 6, "furnace")
    b.fill(6, 1, 2, 7, 1, 6, CUT)
    for z in (2, 4, 5):
        b.put(6, 2, z, "decorated_pot")
    b.fill(1, 1, 1, 2, 1, 2, "clay")
    b.save("potters_yard")

    b = Site(SAND)
    b.fill(2, 1, 2, 6, 1, 6, CUT)
    b.fill(3, 2, 3, 5, 3, 5, "red_sandstone")
    b.fill(4, 4, 4, 4, 8, 4, CUT)
    b.put(4, 6, 4, "chiseled_sandstone")
    b.put(4, 9, 4, CLAY)
    b.fill(1, 1, 1, 3, 1, 1, "chiseled_sandstone")
    b.fill(6, 1, 6, 7, 2, 7, SAND)
    b.save("sun_obelisk")

    b = Site("red_sandstone")
    b.posts([(2, 5), (3, 5)], 7, "acacia_log")
    b.fill(1, 7, 5, 7, 7, 5, "acacia_log", pillar_axis=String("x"))
    b.fill(6, 4, 5, 6, 6, 5, "acacia_fence")
    b.fill(5, 3, 5, 7, 3, 5, CUT)
    b.fill(1, 5, 5, 1, 6, 5, STONE)
    b.fill(1, 1, 1, 3, 1, 3, SAND)
    b.fill(1, 2, 2, 2, 2, 3, CUT)
    b.put(5, 1, 1, "stonecutter_block")
    b.put(7, 1, 7, "barrel")
    b.save("quarry_hoist")

    b = Site("smooth_sandstone")
    for z in (2, 6):
        for x in (1, 4, 7):
            h = 2 if (x, z) == (7, 2) else 5
            b.fill(x, 1, z, x, h, z, CUT)
            b.put(x, 2, z, CLAY)
            b.put(x, h, z, "chiseled_sandstone")
        b.fill(1, 6, z, 4 if z == 2 else 7, 6, z, SAND)
    b.fill(1, 6, 3, 4, 6, 5, SAND)
    b.fill(5, 1, 3, 6, 1, 4, "chiseled_sandstone")
    b.save("lost_arcade")


def wetlands():
    b = Site("mangrove_planks")
    b.cabin("mud_bricks", "mangrove", 3)
    b.bed(2, 5, 9)
    b.put(6, 1, 5, "barrel")
    b.fill(1, 1, 1, 1, 1, 2, "mangrove_fence")
    b.fill(7, 1, 1, 7, 1, 2, "mangrove_fence")
    b.pantry(5, 6, ("cooked_cod", 2), ("string", 3))
    b.save("fisher_hut")

    b = Site(MOSS)
    b.fill(1, 1, 3, 7, 1, 7, "mossy_stone_bricks")
    b.fill(2, 2, 4, 6, 2, 7, BRICK)
    b.fill(3, 3, 5, 5, 4, 7, MOSS)
    b.fill(4, 3, 5, 4, 4, 6, "air")
    b.fill(2, 5, 4, 6, 5, 7, "cracked_stone_bricks")
    b.fill(3, 6, 5, 5, 6, 6, "moss_block")
    b.put(4, 5, 4, "chiseled_stone_bricks")
    b.fill(1, 1, 1, 2, 3, 1, MOSS)
    b.put(2, 4, 1, "moss_carpet")
    b.save("overgrown_temple")

    b = Site("jungle_planks")
    b.posts([(1, 3), (6, 3), (1, 7), (6, 7)], 3, "jungle_log")
    b.fill(0, 4, 2, 7, 4, 8, "bamboo_planks")
    b.fill(1, 5, 4, 6, 5, 6, "bamboo_planks")
    b.fill(2, 1, 6, 4, 2, 7, "bamboo_block", pillar_axis=String("x"))
    b.put(2, 1, 4, "loom")
    b.fill(5, 1, 1, 7, 1, 2, "bamboo_mosaic")
    b.put(6, 1, 6, "crafting_table")
    b.save("reed_workshop")

    b = Site("moss_block")
    for x in (1, 5):
        b.fill(x, 1, 3, x+1, 4, 5, MOSS)
        b.fill(x, 2, 3, x+1, 2, 3, "cracked_stone_bricks")
    b.fill(1, 5, 3, 7, 5, 5, BRICK)
    b.frame(1, 3, 7, 5, 6, "mossy_stone_bricks")
    b.fill(2, 6, 4, 6, 6, 4, "water")
    b.fill(6, 1, 1, 7, 1, 2, BRICK)
    b.put(3, 4, 4, MOSS)
    b.save("moss_aqueduct")

    b = Site("mangrove_planks")
    for x in (1, 6):
        b.posts([(x, 1), (x, 7)], 3, "mangrove_log")
        b.fill(x, 3, 2, x, 3, 6, "mangrove_fence")
        b.fill(x, 2, 2, x, 2, 5, "web")
        b.put(x, 1, 4, "web")
    b.fill(2, 1, 6, 4, 1, 6, "mangrove_planks")
    b.put(3, 2, 6, "lantern")
    b.put(5, 1, 2, "barrel")
    b.save("net_yard")


def coast():
    b = Site(BRICK)
    for y in range(1, 11):
        b.frame(2, 2, 6, 6, y, "red_terracotta" if y in (3, 4, 8, 9) else "white_terracotta")
    b.fill(4, 1, 2, 4, 2, 2, "air")
    b.fill(1, 11, 1, 7, 11, 7, BRICK)
    b.frame(1, 1, 7, 7, 12, "dark_oak_fence")
    b.ladder(3, 5, 11, BRICK)
    for y in (5, 7, 10):
        b.put(4, y, 2, "glass_pane")
        b.put(6, y, 4, "glass_pane")
    b.fill(4, 12, 3, 4, 14, 3, "glowstone")
    for x in (3, 5):
        b.fill(x, 12, 3, x, 14, 3, "glass")
    b.fill(2, 15, 2, 6, 15, 6, "dark_oak_planks")
    b.fill(3, 16, 3, 5, 16, 5, "red_terracotta")
    b.put(4, 17, 4, "lantern")
    b.pantry(5, 5, ("torch", 3), ("dried_kelp", 3))
    b.save("lighthouse")

    b = Site("smooth_sandstone")
    for x in (1, 5):
        b.frame(x, 1, x+2, 5, 1, "birch_planks")
        b.fill(x+1, 1, 2, x+1, 1, 4, "water" if x == 1 else "calcite")
    b.fill(1, 1, 7, 3, 1, 7, "calcite")
    b.put(2, 2, 7, "calcite")
    b.put(6, 1, 7, "barrel")
    b.save("salt_pans")

    b = Site("sand")
    b.fill(3, 1, 1, 5, 1, 7, "dark_oak_planks")
    b.fill(2, 1, 2, 2, 2, 6, WOOD)
    b.fill(6, 1, 2, 6, 2, 4, WOOD)
    b.fill(3, 2, 1, 5, 2, 1, WOOD)
    b.fill(4, 2, 3, 4, 6, 3, LOG)
    b.fill(2, 5, 3, 6, 5, 3, LOG, pillar_axis=String("x"))
    b.fill(2, 4, 3, 3, 4, 3, "white_wool")
    b.put(2, 3, 3, "white_wool")
    b.put(6, 4, 3, "web")
    b.put(5, 2, 5, "barrel")
    b.fill(6, 1, 7, 7, 1, 7, LOG, pillar_axis=String("x"))
    b.save("beached_boat")

    b = Site("gravel")
    for y in range(1, 6):
        b.frame(2, 2, 6, 6, y, "cracked_stone_bricks" if y%2 else MOSS)
    b.fill(3, 1, 2, 4, 5, 2, "air")
    b.fill(5, 3, 2, 6, 5, 5, "air")
    b.fill(2, 6, 5, 6, 6, 6, STONE)
    b.fill(3, 7, 5, 5, 7, 6, "blackstone")
    b.put(4, 8, 5, "campfire", extinguished=Byte(1), **{"minecraft:cardinal_direction": String("north")})
    b.put(6, 1, 1, BRICK)
    b.put(3, 1, 5, "web")
    b.save("ruined_beacon")


if __name__ == "__main__":
    OUTPUT.mkdir(parents=True, exist_ok=True)
    for build in (mountain, woods, fields, drylands, wetlands, coast):
        build()
