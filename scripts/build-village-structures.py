"""Build TerraReshape's village structures. Run with Python 3 and nbtlib."""
from pathlib import Path

from nbtlib import Byte, Compound, File, Int, List, String

OUTPUT = Path(__file__).resolve().parents[1] / "packs/TerraReshape_BP/structures/terrareshape/village"
# North entrance at (width // 2, 0, 0). Dimensions are X, Y, Z.
SIZES = {
    "cabin": (7, 8, 7), "family_house": (11, 10, 13),
    "barn": (13, 11, 11), "hall": (15, 13, 13), "chapel": (9, 15, 13),
    "allotment": (11, 6, 9), "orchard": (13, 8, 13), "pasture": (13, 6, 11),
}
PALETTES = {
    "plateau": ("acacia", "hardened_clay", "smooth_sandstone", "orange_wool"),
    "alpine": ("spruce", "stone_bricks", "cobblestone", "green_wool"),
    "marsh": ("mangrove", "mud_bricks", "mangrove_planks", "gray_wool"),
    "jungle": ("jungle", "bamboo_planks", "mossy_cobblestone", "lime_wool"),
    "plains": ("oak", "stripped_oak_wood", "cobblestone", "yellow_wool"),
    "desert": ("acacia", "smooth_sandstone", "cut_sandstone", "white_wool"),
    "savanna": ("acacia", "orange_terracotta", "stone", "orange_wool"),
    "taiga": ("spruce", "spruce_planks", "cobblestone", "brown_wool"),
    "snowy": ("spruce", "white_terracotta", "stone_bricks", "blue_wool"),
}

# Bedrock PaletteColor，按村型和户型搭配，顺序与模板中的床位一致。
DYES = ("white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
        "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black")
BED_COLORS = {
    "plateau": {
        "house": ("orange", "yellow"), "longhouse": ("brown", "white"),
        "veranda": ("red", "orange"), "tower_house": ("yellow", "cyan"),
    },
    "alpine": {
        "house": ("green", "white"), "longhouse": ("blue", "light_gray"),
        "veranda": ("light_blue", "green"), "tower_house": ("purple", "gray"),
        "wayhouse": ("brown",),
    },
    "marsh": {
        "house": ("cyan", "light_gray"), "longhouse": ("green", "brown"),
        "veranda": ("blue", "light_blue"), "tower_house": ("cyan", "purple"),
    },
    "jungle": {
        "house": ("lime", "yellow"), "longhouse": ("green", "orange"),
        "veranda": ("pink", "magenta"), "tower_house": ("cyan", "lime"),
    },
    "taiga": {"hunters_lodge": ("brown", "green")},
    "snowy": {"warmhouse": ("light_blue", "blue")},
}


def block_states(name):
    states = {}
    if name == "oak_leaves":
        states.update(persistent_bit=Byte(1), update_bit=Byte(0))
    if name.endswith(("_log", "_wood")) or name == "hay_block":
        states["pillar_axis"] = String("y")
    if name == "hay_block":
        states["deprecated"] = Int(0)
    if name.endswith("_fence") or name == "glass_pane":
        states.update({"minecraft:connection_" + side: Byte(0) for side in ("east", "west", "north", "south")})
    if name.endswith("_fence_gate"):
        states.update({"in_wall_bit": Byte(0), "open_bit": Byte(0), "minecraft:cardinal_direction": String("north")})
    if name.endswith("_stairs"):
        states.update({"minecraft:corner": String("none"), "weirdo_direction": Int(0), "upside_down_bit": Byte(0)})
    if name in {"smoker", "furnace", "stonecutter_block"}:
        states["minecraft:cardinal_direction"] = String("north")
    specific = {
        "barrel": {"open_bit": Byte(0), "facing_direction": Int(1)},
        "cauldron": {"cauldron_liquid": String("water"), "fill_level": Int(6)},
        "composter": {"composter_fill_level": Int(0)},
        "decorated_pot": {"direction": Int(0)}, "loom": {"direction": Int(0)},
        "lantern": {"hanging": Byte(0)}, "water": {"liquid_depth": Int(0)},
        "lectern": {"minecraft:cardinal_direction": String("north"), "powered_bit": Byte(0)},
    }
    return states | specific.get(name, {})


class Blueprint:
    def __init__(self, style, name):
        self.style = style
        self.width, self.height, self.depth = SIZES.get(name, (9, 9, 9))
        self.bed_colors = iter(BED_COLORS.get(style, {}).get(name, {"cabin": ("white",), "family_house": ("red", "blue", "yellow")}.get(name, ())))
        wood, self.wall, self.base, self.cloth = PALETTES[style]
        self.plank, self.post, self.fence = wood + "_planks", wood + "_log", wood + "_fence"
        self.palette = []
        self.blocks = [-1] * (self.width * self.height * self.depth)
        self.actors = {}

    def put(self, x, y, z, name, **states):
        assert 0 <= x < self.width and 0 <= y < self.height and 0 <= z < self.depth
        entry = Compound({"name": String("minecraft:" + name), "states": Compound(block_states(name) | states),
                          "version": Int(18168865)})
        if entry not in self.palette:
            self.palette.append(entry)
        self.blocks[(x * self.height + y) * self.depth + z] = self.palette.index(entry)

    def fill(self, x1, y1, z1, x2, y2, z2, name):
        for x in range(x1, x2 + 1):
            for y in range(y1, y2 + 1):
                for z in range(z1, z2 + 1):
                    self.put(x, y, z, name)

    def posts(self, corners, height):
        for x, z in corners:
            self.fill(x, 1, z, x, height, z, self.post)

    def bed(self, x, z):
        color = DYES.index(next(self.bed_colors))
        for dz, head in [(0, 0), (1, 1)]:
            self.put(x, 1, z + dz, "bed", direction=Int(0), head_piece_bit=Byte(head), occupied_bit=Byte(0))
            index = (x * self.height + 1) * self.depth + z + dz
            self.actors[str(index)] = Compound({"block_entity_data": Compound({
                "id": String("Bed"), "color": Byte(color), "x": Int(x), "y": Int(1), "z": Int(z + dz),
                "isMovable": Byte(1),
            })})

    def pavilion(self, x1, z1, x2, z2, roof, height=4):
        self.posts([(x1,z1), (x2,z1), (x1,z2), (x2,z2)], height)
        self.fill(x1, height, z1, x2, height, z2, roof)

    def door(self, front):
        door = "wooden_door" if self.style == "plains" else PALETTES[self.style][0] + "_door"
        for y in (1, 2):
            self.put(self.width // 2, y, front, door, **{"minecraft:cardinal_direction": String("north"),
                     "upper_block_bit": Byte(y == 2), "open_bit": Byte(0), "door_hinge_bit": Byte(0)})

    def cottage(self, wide=False):
        x1, x2, front = (1, 7, 2) if wide else (2, 7, 1)
        self.fill(x1, 1, front, x2, 3, 7, self.wall)
        self.fill(x1 + 1, 1, front + 1, x2 - 1, 3, 6, "air")
        self.posts([(x1,front), (x2,front), (x1,7), (x2,7)], 3)
        self.door(front)
        self.put(x1, 2, 4, "glass_pane")
        self.put(x2, 2, 5, "glass_pane")
        self.put(5, 2, 7, "glass_pane")
        self.fill(x1-1, 4, front-1, x2+1, 4, 8, self.plank)
        if self.style in {"plateau", "desert"}:
            self.fill(x1, 5, front, x2, 5, front, self.base)
            self.fill(x1, 5, 7, x2, 5, 7, self.base)
        else:
            for tier in range(1, 4):
                self.fill(x1-1+tier, 4+tier, front-1, x2+1-tier, 4+tier, 8, self.plank)
        self.put(x2-1, 3, front+1, "lantern", hanging=Byte(1))
        if wide:
            self.fill(1, 0, 0, 7, 0, 1, self.plank)
            self.put(1, 1, 0, self.fence)
            self.put(7, 1, 0, self.fence)

    def veranda(self):
        # Deep porch wrapping around the west side, with a transverse roof ridge.
        self.fill(0, 0, 0, 7, 0, 7, self.plank)
        self.fill(2, 1, 3, 7, 3, 7, self.wall)
        self.fill(3, 1, 4, 6, 3, 6, "air")
        self.posts([(1, 0), (7, 0), (1, 7), (2, 3), (7, 3), (2, 7), (7, 7)], 3)
        self.door(3)
        self.fill(5, 2, 3, 6, 2, 3, "glass_pane")
        self.fill(2, 2, 4, 2, 2, 5, "glass_pane")
        self.put(7, 2, 5, "glass_pane")
        self.fill(0, 1, 1, 0, 1, 6, self.fence)
        self.fill(5, 1, 1, 6, 1, 1, self.plank)
        self.fill(0, 4, 0, 8, 4, 8, self.plank)
        for x in range(2, 7):
            self.put(x, 4, 0, self.cloth if x % 2 else "white_wool")
        self.fill(1, 5, 2, 7, 5, 7, self.base if self.style == "plateau" else self.plank)
        if self.style != "plateau":
            self.fill(1, 6, 4, 7, 6, 5, self.post)
        self.put(2, 3, 1, "lantern", hanging=Byte(1))
        self.put(6, 3, 6, "lantern", hanging=Byte(1))
        self.bed(3, 4)
        self.bed(5, 5)
        self.put(3, 1, 6, "crafting_table")

    def tower_house(self):
        # Compact square room with a high window band and a projecting cap.
        self.fill(2, 1, 2, 6, 3, 6, self.wall)
        self.fill(3, 1, 3, 5, 3, 5, "air")
        self.posts([(2, 2), (6, 2), (2, 6), (6, 6)], 6)
        self.door(2)
        for x in (2, 6):
            self.put(x, 2, 4, "glass_pane")
            self.fill(x, 1, 1, x, 3, 1, self.fence)
        self.fill(1, 4, 1, 7, 4, 7, self.plank)
        self.fill(3, 4, 3, 5, 4, 5, "air")
        for n in (2, 6):
            self.fill(n, 5, 3, n, 5, 5, "glass_pane")
            self.fill(3, 5, n, 5, 5, n, "glass_pane")
        self.fill(1, 6, 1, 7, 6, 7, self.plank)
        self.fill(2, 7, 2, 6, 7, 6, self.base if self.style == "plateau" else self.plank)
        if self.style != "plateau":
            self.fill(3, 8, 3, 5, 8, 5, self.plank)
        self.put(4, 5, 4, "lantern", hanging=Byte(1))
        self.bed(3, 3)
        self.bed(5, 4)
        self.put(3, 1, 5, "crafting_table")
        self.put(7, 1, 2, "decorated_pot")
        self.fill(1, 1, 5, 1, 1, 6, self.post)

    def gable(self, left, front, right, back, y):
        # Open attic enclosed by stepped gables, ridge runs along Z.
        while left <= right:
            for x in (left, right):
                self.fill(x, y, front, x, y, back, self.plank)
            if right - left >= 2:
                for z in (front + 1, back - 1):
                    self.fill(left + 1, y, z, right - 1, y, z, self.wall)
            left, right, y = left + 1, right - 1, y + 1

    def lodge(self, name):
        mid, end, rear = self.width // 2, self.width - 2, self.depth - 2
        front = 1 if name == "cabin" else 2
        eaves = 5 if name in ("hall", "chapel") else 4
        for z in (front, rear):
            self.fill(1, 1, z, end, eaves - 1, z, self.wall)
        for x in (1, end):
            self.fill(x, 1, front, x, eaves - 1, rear, self.wall)
            for z in range(front + 2, rear, 3):
                self.fill(x, 2, z, x, eaves - 2, z, "glass_pane")
            self.posts([(x, front), (x, rear)], eaves - 1)
        self.door(front)
        for x in (mid - 1, mid + 1):
            self.put(x, 2, front, "glass_pane")
        self.gable(0, front - 1, end + 1, rear + 1, eaves)
        self.fill(1, eaves, front, end, eaves, rear, self.plank)
        self.put(mid, eaves - 1, front + 1, "lantern", hanging=Byte(1))
        if name == "cabin":
            self.bed(mid - 1, 3)
            self.put(4, 1, 4, "crafting_table")
        elif name == "family_house":
            self.bed(mid - 1, 6)
            self.bed(2, 9)
            self.bed(8, 9)
            self.fill(2, 1, 8, 4, 3, 8, self.wall)
            self.fill(6, 1, 8, 8, 3, 8, self.wall)
            self.fill(2, 1, 4, 2, 1, 6, self.plank)
            self.put(8, 1, 4, "furnace")
            self.fill(8, 2, 4, 8, 7, 4, "brick_block")
            self.pavilion(3, 0, 7, 2, self.plank, 3)
            self.put(mid, 3, 9, "lantern", hanging=Byte(1))
        elif name == "barn":
            self.fill(mid - 1, 1, front, mid + 1, 3, front, "air")
            for x in (2, end - 3):
                self.fill(x, 1, 5, x + 2, 2, rear - 1, "hay_block")
                self.fill(x, 3, 7, x + 1, 3, rear - 1, "hay_block")
            self.put(3, 1, 3, "composter")
            self.put(end - 1, 1, 3, "cauldron")
        elif name == "chapel":
            for z in (5, 7):
                for x in (2, 5):
                    self.fill(x, 1, z, x + 1, 1, z, self.plank)
            self.put(mid, 1, 9, "lectern")
            self.fill(3, 2, rear, 5, 3, rear, "glass")
            self.pavilion(2, 0, 6, 3, self.base, 9)
            self.fill(3, 5, 0, 5, 8, 3, self.wall)
            self.fill(3, 6, 0, 5, 7, 0, "glass_pane")
            for x in (3, 5):
                for z in (0, 2):
                    self.fill(x, 10, z, x, 11, z, self.post)
            self.put(4, 11, 1, "lantern", hanging=Byte(1))
            self.fill(2, 12, 0, 6, 12, 3, self.plank)
            self.fill(3, 13, 0, 5, 13, 2, self.plank)
            self.put(4, 14, 1, self.post)
        else:
            self.fill(mid - 1, 1, front, mid + 1, 3, front, "air")
            self.pavilion(3, 0, end - 2, 2, self.base, 4)
            for x in (3, end - 2):
                self.posts([(x, 4), (x, 9)], 4)
                self.fill(x, 1, 5, x, 1, 8, self.plank)
                self.fill(x, 3, 4, x, 3, 4, self.cloth)
                self.put(x, 3, 8, "lantern", hanging=Byte(1))
            self.fill(6, 1, 6, 8, 1, 7, self.plank)
            self.put(7, 1, 10, "lectern")
            self.fill(5, 1, rear, 9, 2, rear, "bookshelf")

    def garden(self, name):
        mid, end, rear = self.width // 2, self.width - 1, self.depth - 1
        self.fill(1, 0, 1, end - 1, 0, rear - 1, "grass_block")
        self.fill(mid, 0, 0, mid, 0, rear, self.plank)
        for x in (0, end):
            self.fill(x, 1, 0, x, 1, rear, self.fence)
        for z in (0, rear):
            self.fill(1, 1, z, end - 1, 1, z, self.fence)
        self.put(mid, 1, 0, PALETTES[self.style][0] + "_fence_gate")
        if name == "allotment":
            for x in range(1, end):
                if x == mid:
                    continue
                for z in range(2, rear - 1):
                    if x in (3, end - 3):
                        self.put(x, 0, z, "water")
                    else:
                        self.put(x, 0, z, "farmland", moisturized_amount=Int(7))
                        self.put(x, 1, z, "carrots" if x < mid else "beetroot", growth=Int(2 + (x + z) % 6))
            self.put(1, 1, 1, "composter")
            self.pavilion(7, 0, 9, 1, self.cloth, 4)
        elif name == "orchard":
            for x in (3, 9):
                for z in (3, 9):
                    self.fill(x - 2, 3, z - 2, x + 2, 4, z + 2, "oak_leaves")
                    self.fill(x - 1, 5, z - 1, x + 1, 5, z + 1, "oak_leaves")
                    self.fill(x, 1, z, x, 4, z, "oak_log")
            self.put(1, 1, 6, "composter")
            self.fill(11, 1, 5, 11, 1, 7, self.plank)
        else:
            self.pavilion(1, 6, 6, 9, self.plank, 4)
            self.fill(2, 1, 8, 4, 1, 8, "hay_block")
            self.put(10, 1, 3, "cauldron")

    def save(self, name):
        path = OUTPUT / self.style / (name + ".mcstructure")
        path.parent.mkdir(parents=True, exist_ok=True)
        layer = List[Int](self.blocks)
        data = {"format_version": Int(1), "size": List[Int]([self.width, self.height, self.depth]),
                "structure_world_origin": List[Int]([0, 0, 0]), "structure": Compound({
                    "block_indices": List[List[Int]]([layer, List[Int]([-1] * len(layer))]),
                    "entities": List[Compound]([]), "palette": Compound({"default": Compound({
                        "block_palette": List[Compound](self.palette), "block_position_data": Compound(self.actors),
                    })}),
                })}
        File(data, byteorder="little").save(path, gzipped=False)


def make(style, name):
    b = Blueprint(style, name)
    wet = style in {"marsh", "jungle"}
    b.fill(0, 0, 0, b.width - 1, 0, b.depth - 1, b.plank if wet else b.base)
    # Explicit air gives each interior, door and roof clearance in wooded terrain.
    b.fill(0, 1, 0, b.width - 1, b.height - 1, b.depth - 1, "air")
    if name in ("pasture", "orchard", "allotment"):
        b.garden(name)
    elif name in SIZES:
        b.lodge(name)
    elif name == "square":
        b.pavilion(1, 1, 3, 4, b.plank)
        b.put(2, 1, 2, b.base)
        b.put(2, 2, 2, "bell", attachment=String("standing"), direction=Int(0), toggle_bit=Byte(0))
        b.fill(6, 1, 5, 7, 1, 5, b.plank)
        b.fill(7, 1, 2, 7, 2, 2, b.fence)
        b.put(7, 3, 2, "lantern")
    elif name == "veranda":
        b.veranda()
    elif name == "tower_house":
        b.tower_house()
    elif name in {"house", "longhouse", "warmhouse", "hunters_lodge"}:
        b.cottage(wide=name != "house")
        b.bed(3, 4)
        b.bed(6, 4)
        b.put(5, 1, 6, "crafting_table" if name != "hunters_lodge" else "fletching_table")
        if name == "warmhouse":
            b.put(6, 1, 3, "furnace")
    elif name in {"cistern", "courtyard"}:
        b.fill(1, 1, 2, 5, 1, 6, b.base)
        b.fill(2, 1, 3, 4, 1, 5, "water")
        b.pavilion(1, 2, 5, 6, b.plank)
        b.put(7, 1, 6, "decorated_pot")
    elif name in {"stoneworks", "bakery", "woodworks", "fletcher", "map_room", "fishery", "wayhouse"}:
        b.cottage(wide=name in {"map_room", "wayhouse", "bakery"})
        benches = {"stoneworks":"stonecutter_block", "bakery":"smoker", "woodworks":"crafting_table",
                   "fletcher":"fletching_table", "map_room":"cartography_table", "fishery":"barrel", "wayhouse":"lectern"}
        b.put(3, 1, 5, benches[name])
        b.fill(5, 1, 6, 6, 1, 6, b.plank)
        if name == "bakery":
            b.fill(6, 1, 4, 6, 6, 4, "brick_block")
            b.put(6, 1, 4, "furnace")
        elif name == "stoneworks":
            b.put(1, 1, 4, "chiseled_stone_bricks")
        elif name == "woodworks":
            b.fill(0, 1, 4, 1, 1, 6, b.post)
        elif name == "fishery":
            b.put(1, 1, 2, "barrel")
        elif name == "wayhouse":
            b.bed(5, 3)
    elif name in {"granary", "winter_store", "drying_barn", "freight", "net_loft", "boat_shed"}:
        b.pavilion(1, 1, 7, 7, b.plank)
        b.fill(1, 1, 7, 7, 3, 7, b.wall)
        cargo = {"granary":"hay_block", "winter_store":"hay_block", "drying_barn":"hay_block",
                 "freight":b.post, "net_loft":"white_wool", "boat_shed":b.plank}[name]
        b.fill(2, 1, 4, 3, 2, 6, cargo)
        b.fill(5, 1, 5, 6, 1, 6, cargo)
        if name == "boat_shed":
            b.fill(5, 1, 2, 5, 1, 5, "jungle_stairs")
            b.put(6, 1, 2, "crafting_table")
        elif name == "net_loft":
            b.fill(2, 3, 4, 5, 3, 4, "web")
        elif name == "granary":
            b.put(6, 1, 2, "composter")
        elif name == "winter_store":
            b.fill(1, 1, 2, 1, 3, 6, b.wall)
            b.fill(7, 1, 2, 7, 3, 6, b.wall)
        elif name == "drying_barn":
            b.fill(1, 1, 0, 2, 1, 0, "hay_block")
    elif name in {"sheepfold", "stockyard"}:
        b.fill(1, 0, 1, 7, 0, 7, "grass_block")
        for i in range(1, 8):
            b.put(1, 1, i, b.fence)
            b.put(7, 1, i, b.fence)
            b.put(i, 1, 7, b.fence)
            if i != 4:
                b.put(i, 1, 1, b.fence)
        b.put(4, 1, 1, PALETTES[style][0] + "_fence_gate")
        b.pavilion(1, 5, 7, 7, b.plank, 3)
        b.put(2, 1, 6, "hay_block")
        b.put(6, 1, 6, "cauldron")
        if name == "sheepfold":
            b.put(0, 1, 4, "loom")
    elif name == "cocoa_garden":
        b.fill(1, 0, 2, 7, 0, 7, "grass_block")
        for x in (2, 6):
            b.fill(x, 1, 4, x, 3, 4, "jungle_log")
            b.put(x, 2, 3, "cocoa", age=Int(2), direction=Int(0))
        b.put(7, 1, 6, "composter")
    elif name == "kitchen_garden":
        b.fill(0, 0, 0, 8, 0, 8, "grass_block")
        b.fill(4, 0, 0, 4, 0, 8, "grass_path")
        for x, crop in ((1, "carrots"), (2, "carrots"), (6, "beetroot"), (7, "beetroot")):
            for z in range(2, 7):
                b.put(x, 0, z, "farmland", moisturized_amount=Int(7))
                b.put(x, 1, z, crop, growth=Int(2 + (x + z) % 6))
        b.fill(3, 0, 3, 3, 0, 5, "water")
        b.put(6, 1, 7, "composter")
        b.pavilion(1, 0, 2, 1, b.plank, 3)
    elif name in {"weaver", "rug_stall"}:
        # Loom and hanging samples under a striped awning.
        b.pavilion(1, 2, 7, 7, b.cloth)
        for x in (2, 4, 6):
            b.fill(x, 4, 2, x, 4, 7, "white_wool" if style == "plateau" else "red_wool")
        b.fill(1, 1, 7, 7, 3, 7, b.wall)
        for x, color in ((2, "red"), (4, "yellow"), (6, "blue")):
            b.fill(x, 2, 6, x, 3, 6, color + "_wool")
        b.put(2, 1, 4, "loom")
        b.put(4, 3, 3, "lantern", hanging=Byte(1))
        if style == "plateau":
            b.fill(6, 1, 3, 6, 1, 5, b.plank)
            b.fill(6, 2, 4, 6, 2, 5, "white_wool")
            b.put(2, 1, 1, "cauldron")
            b.put(1, 1, 6, "decorated_pot")
        else:
            b.fill(2, 0, 0, 6, 0, 3, "red_wool")
            b.fill(3, 0, 1, 5, 0, 2, "yellow_wool")
            b.fill(5, 1, 4, 7, 1, 4, b.base)
            b.put(6, 2, 4, "decorated_pot")
            b.fill(0, 1, 3, 0, 2, 7, b.wall)
    elif name == "smithy":
        b.pavilion(1, 1, 7, 7, b.plank)
        b.fill(1, 1, 7, 7, 3, 7, b.base)
        b.fill(1, 1, 2, 1, 3, 6, b.wall)
        for tier in range(1, 4):
            b.fill(1 + tier, 4 + tier, 1, 7 - tier, 4 + tier, 7, b.plank)
        b.fill(2, 1, 5, 4, 3, 6, b.wall)
        b.fill(3, 4, 6, 3, 8, 6, b.wall)
        b.put(3, 1, 5, "furnace")
        b.put(3, 2, 5, "furnace")
        b.put(6, 1, 4, "smithing_table")
        b.put(2, 1, 2, "cauldron")
        b.fill(7, 1, 5, 7, 1, 6, b.post)
        b.put(5, 3, 1, "lantern", hanging=Byte(1))
    elif name == "smokehouse":
        if style == "taiga":
            b.cottage()
            b.fill(0, 1, 3, 1, 1, 6, b.post)
            b.put(6, 1, 5, "crafting_table")
        else:
            b.pavilion(1, 3, 7, 7, b.plank)
            b.fill(1, 1, 7, 7, 3, 7, b.wall)
            b.fill(0, 1, 1, 0, 1, 7, b.fence)
            b.posts([(6, 1), (6, 5)], 3)
            b.fill(6, 3, 2, 6, 3, 4, b.plank)
            b.fill(6, 2, 2, 6, 2, 3, "web")
            b.put(2, 1, 2, "barrel")
        b.fill(3, 1, 6, 4, 3, 6, "brick_block")
        b.fill(3, 4, 6, 3, 7, 6, "brick_block")
        b.put(3, 1, 5, "smoker")
        b.put(4, 1, 5, "furnace")
        b.put(5, 3, 4, "lantern", hanging=Byte(1))
    elif name in {"seed_nursery", "greenhouse"}:
        if style == "snowy":
            b.fill(1, 1, 1, 7, 3, 7, "glass")
            b.fill(2, 1, 2, 6, 3, 6, "air")
            b.posts([(1, 1), (7, 1), (1, 7), (7, 7)], 4)
            b.door(1)
            b.fill(1, 4, 1, 7, 4, 7, "glass")
            for z in (1, 4, 7):
                b.fill(1, 4, z, 7, 4, z, b.plank)
            b.put(4, 3, 4, "lantern", hanging=Byte(1))
        else:
            b.pavilion(1, 4, 7, 7, b.plank)
            for x in (1, 3, 5, 7):
                b.fill(x, 4, 2, x, 4, 7, b.cloth)
            b.posts([(1, 2), (7, 2)], 3)
            b.fill(1, 3, 2, 7, 3, 2, b.plank)
            b.put(4, 3, 6, "lantern", hanging=Byte(1))
        for x, crop in ((2, "carrots"), (6, "beetroot")):
            for z in range(2, 7):
                b.put(x, 0, z, "farmland", moisturized_amount=Int(7))
                b.put(x, 1, z, crop, growth=Int(z))
        b.fill(3, 0, 3, 3, 0, 5, "water")
        b.put(5, 1, 6, "composter")
    elif name == "windmill":
        b.fill(2, 1, 2, 6, 5, 6, b.wall)
        b.fill(3, 1, 3, 5, 4, 5, "air")
        b.posts([(2, 2), (6, 2), (2, 6), (6, 6)], 5)
        b.door(2)
        b.put(2, 2, 4, "glass_pane")
        b.put(6, 2, 4, "glass_pane")
        b.fill(1, 6, 1, 7, 6, 7, b.plank)
        b.fill(2, 7, 2, 6, 7, 6, b.plank)
        b.fill(3, 8, 3, 5, 8, 5, b.plank)
        for z in (0, 1):
            b.put(4, 5, z, b.post, pillar_axis=String("z"))
        for dx in (-1, 1):
            for dy in (-1, 1):
                for n in range(1, 4):
                    b.put(4 + n * dx, 5 + n * dy, 0, b.plank)
                    b.put(4 + n * dx, 5 + (n - 1) * dy, 0, "white_wool")
        b.put(3, 1, 5, "grindstone", attachment=String("standing"), direction=Int(0))
        b.put(5, 1, 5, "composter")
        b.fill(7, 1, 4, 8, 1, 6, "hay_block")
        b.put(7, 2, 5, "hay_block")
        b.put(4, 4, 4, "lantern", hanging=Byte(1))
    elif name == "tannery":
        b.pavilion(1, 2, 3, 7, b.plank)
        b.fill(1, 1, 3, 1, 2, 6, b.wall)
        for z in (3, 5):
            b.put(2, 1, z, "cauldron")
        b.posts([(5, 2), (5, 7), (7, 2), (7, 7)], 3)
        for x in (5, 7):
            b.fill(x, 3, 3, x, 3, 6, b.plank)
            b.fill(x, 2, 3, x, 2, 4, "brown_wool")
            b.put(x, 2, 6, "orange_wool")
        b.fill(3, 1, 7, 5, 1, 7, b.plank)
        b.put(4, 2, 7, "lantern")
        b.put(2, 1, 1, "crafting_table")
    elif name == "pottery_kiln":
        b.fill(1, 1, 3, 4, 3, 7, "brick_block")
        b.fill(2, 1, 3, 3, 2, 5, "air")
        b.put(2, 1, 6, "furnace")
        b.fill(2, 4, 6, 2, 6, 6, "brick_block")
        b.pavilion(5, 2, 8, 7, b.cloth)
        b.fill(6, 1, 5, 7, 1, 6, b.plank)
        b.put(6, 2, 5, "decorated_pot")
        b.put(7, 2, 6, "decorated_pot")
        b.fill(1, 1, 0, 2, 1, 1, "clay")
    elif name == "dye_yard":
        b.pavilion(1, 4, 7, 7, b.cloth)
        b.put(2, 1, 5, "loom")
        b.put(6, 1, 4, "cauldron")
        b.posts([(1, 1), (6, 1)], 3)
        b.fill(2, 3, 1, 5, 3, 1, b.plank)
        for x, color in ((2, "yellow"), (3, "orange"), (5, "red")):
            b.put(x, 2, 1, color + "_wool")
    elif name == "sawmill":
        b.pavilion(1, 2, 7, 7, b.plank)
        for z in (4, 6):
            b.fill(2, 1, z, 3, 1, z, b.fence)
        for z in range(3, 8):
            b.put(2, 2, z, b.post, pillar_axis=String("z"))
        b.put(5, 1, 5, "crafting_table")
        for z in range(3, 7):
            b.put(8, 1, z, b.post, pillar_axis=String("z"))
    elif name == "repair_shop":
        b.cottage(wide=True)
        b.put(2, 1, 5, "smithing_table")
        b.put(6, 1, 4, "grindstone", attachment=String("standing"), direction=Int(0))
        b.put(6, 1, 6, "furnace")
        b.fill(1, 1, 1, 2, 1, 1, b.post)
    else:  # Covered market, caravan stop and alpine woodshed.
        b.pavilion(1, 1, 7, 6, b.cloth)
        for x in (2, 4, 6):
            b.fill(x, 4, 1, x, 4, 6, "white_wool" if name == "market" else b.plank)
        b.fill(2, 1, 4, 6, 1, 4, b.plank)
        b.put(2, 2, 4, "decorated_pot" if style == "desert" else "lantern")
        if name == "woodshed":
            b.fill(2, 1, 5, 6, 2, 6, b.post)
    b.save(name)


if __name__ == "__main__":
    villages = {"plateau": ("stoneworks", "granary", "cistern", "weaver"),
                "alpine": ("wayhouse", "sheepfold", "woodshed", "smithy"),
                "marsh": ("fishery", "boat_shed", "net_loft", "smokehouse"),
                "jungle": ("fletcher", "map_room", "cocoa_garden", "seed_nursery")}
    for style, unique in villages.items():
        for name in ("square", "house", "longhouse", "veranda", "tower_house", *unique, *SIZES):
            make(style, name)
    extensions = {"plains": ("bakery", "market", "kitchen_garden", "windmill"),
                  "desert": ("courtyard", "caravan_stop", "pottery_kiln", "rug_stall"),
                  "savanna": ("stockyard", "drying_barn", "dye_yard", "tannery"),
                  "taiga": ("woodworks", "hunters_lodge", "sawmill", "smokehouse"),
                  "snowy": ("warmhouse", "winter_store", "repair_shop", "greenhouse")}
    for style, names in extensions.items():
        for name in (*names, "barn"):
            make(style, name)
