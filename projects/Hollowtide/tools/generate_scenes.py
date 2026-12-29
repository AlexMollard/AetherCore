"""Scaffold Hollowtide's authored UI chrome into its two scene files.

    python projects/Hollowtide/tools/generate_scenes.py --force

WHAT THIS IS FOR. The .scene.toml files are the source of truth: the chrome is authored, and
the point of authoring it is that layout is dragged in the editor rather than recompiled. This
script is the SCAFFOLDER that produced those files in the first place, kept because laying out
eighty elements by hand in TOML is not something anyone should have to do twice - adding a
batch of new elements, or resetting a screen after an experiment, is far quicker from here.

WHAT IT COSTS. Running it REPLACES both scenes wholesale. Anything moved, recoloured or added
in the editor since the last run is gone. That is why --force exists: without it the script
refuses to touch a file that already exists, so nobody loses an afternoon to muscle memory.
If you have edited a scene and still want to regenerate, port your change into the layout
below first - that is the whole discipline this file asks for.

Positions here mirror scripts/Palette.cs and the Bind() calls in the view classes. A name
changed in one place has to change in the other: the scripts find these entities by name.
"""

import argparse
import hashlib
import io
import os
import re
import sys

PALETTE_CS = os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "scripts", "Palette.cs")

# ── Palette ─────────────────────────────────────────────────────────────────────────
#
# READ from scripts/Palette.cs, not mirrored from it. It used to be a hand-copied block under a
# comment saying "mirrors scripts/Palette.cs", and it had stopped: seven of its colours differed
# from the ones the same names have in C#, and BONE - the colour most of the authored text is
# drawn in - was a warm near-white against a cool mid-grey, left behind when the C# ramp was
# reworked to move text off the surface steps. So every label this file authored was a different
# colour from every label the game builds at runtime, both of them claiming the same name.
#
# Nothing here can drift now, because there is only one set of numbers. The derived colours are
# computed by the same two operations Palette.cs uses, spelled out below.
def _palette():
    text = io.open(PALETTE_CS, encoding="utf-8").read()
    base = {}
    for name, digits in re.findall(r"Vector4 (\w+) = Hex\(0x([0-9A-Fa-f]{6})\)", text):
        base[name] = tuple(int(digits[i:i + 2], 16) / 255.0 for i in (0, 2, 4)) + (1.0,)
    missing = [n for n in ("Ink", "Pitch", "Slate", "Stone", "Ash", "Bone", "Pale", "Chalk",
                           "Ichor", "IchorDim", "Dread", "DreadDeep", "Sigil",
                           "Slab", "SlabHot", "Page", "PageText", "PageDim", "PageFaint", "PageIchor", "PageOchre") if n not in base]
    if missing:
        raise SystemExit("Palette.cs is missing " + ", ".join(missing) + " - has the ramp been renamed?")
    return base


def fade(c, a):
    return (c[0], c[1], c[2], a)


def mix(a, b, t):
    return tuple(a[i] + (b[i] - a[i]) * t for i in range(4))


P = _palette()

# The ramp, under the names this file already used for them.
VOID = P["Ink"]
CLEAR = (0.0, 0.0, 0.0, 0.0)

# Panels and rows, at the same weights Palette.cs fades them to.
PANEL = fade(P["Slate"], 0.90)
PANEL_DEEP = fade(P["Pitch"], 0.88)
ROW = fade(P["Stone"], 0.82)
ROW_HOT = fade(mix(P["Stone"], P["Ash"], 0.55), 0.97)
SLAB = P["Slab"]
SLAB_HOT = P["SlabHot"]

# Text. These are Palette.TextBright / TextBody / TextDim, which is what the authored labels are
# actually for - the old numbers here were the ramp's own steps, from before text was moved off
# the surface colours because a row highlight and the faintest text were the same grey.
BONE = P["Chalk"]
BONE_DIM = P["Pale"]
BONE_FAINT = mix(P["Bone"], P["Pale"], 0.55)

ICHOR = P["Ichor"]
ICHOR_DIM = P["IchorDim"]
DREAD = P["Dread"]
DREAD_DEEP = P["DreadDeep"]
SIGIL = P["Sigil"]

# What a surface is made of. The numbers are ui_skin.slang's, as UiKit.Skin's are.
SKINS = {name: float(i) for i, name in enumerate(
    ("iron", "book", "entry", "stroke", "tablet", "lintel", "shade", "wax", "slip"))}

# Every authored face is multiplied by this. One number, because the complaint was about the
# interface as a whole rather than any one label: at a short window the whole thing read small.
# Boxes that were sized tightly around their old text are grown alongside it below - a bigger
# face in an unchanged box clips, which is worse than a small one.
#
# READ from Typography.Authored rather than pasted beside it. The comment here used to say the
# two had to be moved together, "move both or neither, or half the interface grows and half
# stays where it was" - which is an instruction to a person, and the palette three lines up is
# what an instruction to a person is worth over time.
def _authored_scale():
    text = io.open(os.path.join(os.path.dirname(PALETTE_CS), "Typography.cs"), encoding="utf-8").read()
    found = re.search(r"float Authored = ([0-9.]+)f", text)
    if found is None:
        raise SystemExit("Typography.cs no longer states the scale the scenes are authored at")
    return float(found.group(1))


TYPE = _authored_scale()


# How far the keeper may take the type, read from the same file. The authored layout has to
# leave room for the LARGEST of them, or the slider's top end runs one line into the next.
def _type_bound(name):
    text = io.open(os.path.join(os.path.dirname(PALETTE_CS), "Typography.cs"), encoding="utf-8").read()
    found = re.search(r"float " + name + r" = ([0-9.]+)f", text)
    if found is None:
        raise SystemExit("Typography.cs no longer states " + name)
    return float(found.group(1))


SMALLEST_TYPE = _type_bound("Smallest")
LARGEST_TYPE = _type_bound("Largest")

# One settings row's vertical step, with room for the largest type. Forty-four was fine for
# type authored at 1.30 and ran the rows into each other above it.
SETTINGS_STEP = 15.0 * LARGEST_TYPE + 12.0

# The three faces, read for the same reason the colours are. A font name that drifts does not
# look wrong, it looks MISSING: the renderer falls back, and one half of the interface quietly
# renders in something nobody chose.
def _font(name):
    found = re.search(r'string ' + name + r' = "([^"]+)"', io.open(PALETTE_CS, encoding="utf-8").read())
    if found is None:
        raise SystemExit("Palette.cs no longer names a font called " + name)
    return found.group(1)


BODY = _font("Body")
WHISPER = _font("Whisper")
DISPLAY = _font("Display")

LEDGER_W = 640.0  # paired with Hud.LedgerWidth
BAR_H = 112.0  # paired with Hud.BarHeight

# One margin around everything, and one inset inside every panel.
MARGIN = 24.0
INSET = 24.0

# The horizon, as a fraction of the nave: what stands on the parish is anchored to the line the
# shader draws at Layout.Horizon of the whole canvas.
HORIZON = (0.62 * 1080.0 - BAR_H) / (1080.0 - BAR_H)


def readable(font, size):
    """The display face is pixel lettering: a title, never a caption or a button."""
    return BODY if font == DISPLAY and size < 20.0 else font


def node_id(name):
    """Stable per-name node id, so regenerating does not churn every id in the file."""
    digest = hashlib.sha256(name.encode()).digest()
    value = int.from_bytes(digest[:8], "little", signed=True)
    return value if value != 0 else 1


class Scene:
    def __init__(self, features="[ 'sprites', 'tilemaps', 'physics_2d' ]"):
        self.entities = []
        self.features = features

    def add(self, name, parent=None, components=None, transform=True):
        index = len(self.entities)
        self.entities.append(
            {
                "name": name,
                "parent": parent,
                "components": components or [],
                "transform": transform,
            }
        )
        return index

    # ── component helpers ───────────────────────────────────────────────────────────
    @staticmethod
    def rect(anchor_min, anchor_max, offset_min, offset_max, pivot=(0.0, 0.0)):
        return (
            "ui_rect",
            [
                ("anchor_max", list(anchor_max)),
                ("anchor_min", list(anchor_min)),
                ("offset_max", list(offset_max)),
                ("offset_min", list(offset_min)),
                ("pivot", list(pivot)),
            ],
        )

    @classmethod
    def box(cls, x, y, w, h, pivot=(0.0, 0.0), anchor=(0.0, 0.0)):
        """A fixed box placed from an anchor point, honouring the pivot - the same maths
        Ui.SetRect does, so authored and script-built elements land identically."""
        return cls.rect(
            anchor,
            anchor,
            (x - pivot[0] * w, y - pivot[1] * h),
            (x + (1.0 - pivot[0]) * w, y + (1.0 - pivot[1]) * h),
            pivot,
        )

    @classmethod
    def stretch(cls, anchor_min, anchor_max, offset_min, offset_max):
        return cls.rect(anchor_min, anchor_max, offset_min, offset_max, (0.0, 0.0))

    @staticmethod
    def image(color, corner_radius=0.0, texture="", pixel_art=False):
        return (
            "ui_image",
            [
                ("color", list(color)),
                ("corner_radius", corner_radius),
                ("pixel_art", pixel_art),
                ("texture", texture),
            ],
        )

    @classmethod
    def skin(cls, kind, accent=None, seed=0.0):
        """A surface with nothing glowing in it unless an accent is asked for."""
        return cls.material("ui_skin", [SKINS[kind], seed, 0.0, 1.0], accent or CLEAR)

    @classmethod
    def surface(cls, kind, color, accent=None, seed=0.0):
        return [cls.image(color), cls.skin(kind, accent, seed)]

    @classmethod
    def carved(cls, label, size=15.0, tone=None, seed=0.0, fg=None):
        """A pointed iron plate. Lit by its tone while it holds focus."""
        return [cls.button(label, BODY, size, SLAB, mix(SLAB_HOT, tone, 0.35) if tone else SLAB_HOT, fg or BONE, BONE, 0.0),
                cls.skin("iron", fade(tone, 0.55) if tone else None, seed)]

    @classmethod
    def inked(cls, label, size=14.0):
        """A word on the page, reversed out of a bar of ink when it is the one chosen."""
        return [cls.button(label, BODY, size, fade(P["PageText"], 0.0), fade(P["PageIchor"], 0.90), P["PageDim"], P["Page"], 0.0),
                cls.skin("stroke")]

    @staticmethod
    def text(value, font=BODY, size=17.0, color=BONE, h="left", v="middle", wrap=False):
        # Sizes below are written at their original values and scaled here, in one place, so
        # the whole interface can be made more readable by moving one number rather than
        # thirty-odd. Playtested at a short window, everything on screen was hard to read.
        return (
            "ui_text",
            [
                ("color", list(color)),
                ("font", readable(font, size)),
                ("h_align", h),
                ("pixel_size", round(size * TYPE, 2)),
                ("text", value),
                ("v_align", v),
                ("wrap", wrap),
            ],
        )

    @staticmethod
    def button(label, font=DISPLAY, size=15.0, bg=SLAB, bg_focus=SLAB_HOT,
               fg=BONE_DIM, fg_focus=ICHOR, radius=6.0, h="center"):
        return (
            "ui_button",
            [
                ("bg_color", list(bg)),
                ("bg_color_focused", list(bg_focus)),
                ("corner_radius", radius),
                ("font", readable(font, size)),
                ("h_align", h),
                ("label", label),
                ("pixel_size", round(size * TYPE, 2)),
                ("text_color", list(fg)),
                ("text_color_focused", list(fg_focus)),
                ("v_align", "middle"),
            ],
        )

    @staticmethod
    def selectable(group="", interactable=True):
        return ("ui_selectable", [("group", group), ("interactable", interactable)])

    @staticmethod
    def effect(shader, color0, color1, background=False, sort_order=0):
        return (
            "ui_effect",
            [
                ("background", background),
                ("color0", list(color0)),
                ("color1", list(color1)),
                ("shader", shader),
                ("sort_order", sort_order),
            ],
        )

    @staticmethod
    def material(shader, color0, color1):
        return ("ui_material", [("color0", list(color0)), ("color1", list(color1)), ("shader", shader)])

    @staticmethod
    def progress(track, fill, radius=6.0):
        return (
            "ui_progress_bar",
            [("corner_radius", radius), ("fill_color", list(fill)), ("track_color", list(track)), ("value", 0.0)],
        )

    @staticmethod
    def mask():
        return ("ui_mask", [("enabled", True), ("padding", 0.0)])

    @staticmethod
    def text_box(placeholder, max_length, content_type, size=18.0):
        return (
            "ui_text_box",
            [
                ("bg_color", list(PANEL_DEEP)),
                ("bg_color_focused", list(ROW)),
                ("caret_color", list(ICHOR)),
                ("content_type", content_type),
                ("corner_radius", 0.0),
                ("font", BODY),
                ("max_length", max_length),
                ("padding", 10.0),
                ("pixel_size", round(size * TYPE, 2)),
                ("placeholder", placeholder),
                ("placeholder_color", list(BONE_FAINT)),
                ("selection_color", list(ICHOR_DIM)),
                ("text", ""),
                ("text_color", list(BONE)),
            ],
        )

    @staticmethod
    def toggle(on=True):
        return (
            "ui_toggle",
            [
                ("corner_radius", 13.0),
                ("knob_color", list(BONE)),
                ("knob_radius", 10.0),
                ("on", on),
                ("on_color", list(ICHOR_DIM)),
                ("track_color", list(PANEL_DEEP)),
            ],
        )

    @staticmethod
    def slider(lo, hi, step, value):
        return (
            "ui_slider",
            [
                ("corner_radius", 4.0),
                ("fill_color", list(DREAD)),
                ("handle_color", list(BONE)),
                ("handle_radius", 8.0),
                ("max", hi),
                ("min", lo),
                ("step", step),
                ("track_color", list(PANEL_DEEP)),
                ("value", value),
            ],
        )

    # ── emit ────────────────────────────────────────────────────────────────────────
    def render(self, header_comment):
        out = [header_comment, "[scene]", f"features = {self.features}", "kind = '2d'", "name = ''", "version = 16", ""]
        for entity in self.entities:
            out.append("[[entities]]")
            if entity["transform"]:
                out.append("euler = [ 0.0, 0.0, 0.0 ]")
            out.append(f"name = '{entity['name']}'")
            out.append(f"node = {node_id(entity['name'])}")
            parent = entity["parent"]
            out.append(f"parent = {-1 if parent is None else parent}")
            if parent is not None:
                out.append(f"parent_node = {node_id(self.entities[parent]['name'])}")
            if entity["transform"]:
                out.append("position = [ 0.0, 0.0, 0.0 ]")
                out.append("scale = [ 1.0, 1.0, 1.0 ]")
            out.append("")
            for table, fields in entity["components"]:
                out.append(f"    [entities.{table}]")
                for key, value in fields:
                    out.append(f"    {key} = {fmt(value)}")
                out.append("")
        return "\n".join(out).rstrip() + "\n"


def fmt(value):
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, str):
        return "'" + value.replace("'", "") + "'"
    if isinstance(value, list):
        return "[ " + ", ".join(f"{v:.4g}" for v in value) + " ]"
    if isinstance(value, int):
        return str(value)
    return f"{value:.6g}"


CAMERA = """[[entities]]
euler = [ 0.0, 0.0, 0.0 ]
name = 'Main Camera'
node = {node}
parent = -1
position = [ 0.0, 0.0, 10.0 ]
scale = [ 1.0, 1.0, 1.0 ]

    [entities.camera]
    background = 'solid_colour'
    clear_color = [ {clear} ]
    far = 1000.0
    fov = 60.0
    gradient_angle = 0.0
    main = true
    near = 0.1
    orthographic_height = 10.0
    projection = 'orthographic'

        [[entities.camera.gradient_stops]]
        colour = [ 0.02, 0.024, 0.032 ]
        position = 0.0

        [[entities.camera.gradient_stops]]
        colour = [ 0.008, 0.008, 0.012 ]
        position = 1.0
"""

CANVAS = """[[entities]]
name = '{name}'
node = {node}
parent = -1

    [entities.ui_canvas]
    reference = [ 1920.0, 1080.0 ]
    scale_mode = 'scale_with_reference'
    sort_bias = 0

    [entities.ui_rect]
    anchor_max = [ 1.0, 1.0 ]
    anchor_min = [ 0.0, 0.0 ]
    offset_max = [ 0.0, 0.0 ]
    offset_min = [ 0.0, 0.0 ]
    pivot = [ 0.5, 0.5 ]
"""

ART = "project://assets/textures/"
CENTRE = (0.5, 0.5)
MID = (0.5, 0.5)


# ══════════════════════════════════════════════════════════════════════════════════════
# The settings rows, authored identically wherever they appear.
#
# There are two settings pages - the threshold's and the one over the vigil - because a setting
# you can only reach from the title screen is a setting you cannot judge, and type size most of
# all: the complaint it answers is about the parish's text, which the title screen has none of.
# Two pages would be two chances to add a row to one and forget the other, so both are built
# from here and the prefix is the only difference.
def settings_rows(place, prefix, top, group):
    H = 30.0
    rows = (
        ("WhisperLabel", "Show whispers", None),
        ("ShakeLabel", "", ("ShakeSlider", Scene.slider(0.0, 1.5, 0.1, 1.0))),
        ("TypeLabel", "", ("TypeSlider", Scene.slider(SMALLEST_TYPE, LARGEST_TYPE, 0.05, TYPE))),
    )
    for i, (label, words, slider) in enumerate(rows):
        y = top + i * SETTINGS_STEP
        place(prefix + label, [Scene.text(words, BODY, 15.0, BONE_DIM)], -95, y, 230, H)
        if slider is None:
            place(prefix + "WhisperToggle", [Scene.toggle(True), Scene.selectable(group)], 182, y, 56, 28)
        else:
            place(prefix + slider[0], [slider[1], Scene.selectable(group)], 130, y, 160, 26)


# Threshold - entirely static, so all of it is authored.
# ══════════════════════════════════════════════════════════════════════════════════════
def threshold():
    s = Scene()
    # Placeholders so parent indices line up with the hand-written prologue below.
    s.add("Main Camera", transform=True)
    s.add("Threshold", transform=True)
    canvas = s.add("ThresholdUI", transform=False)

    s.add("ThParish", canvas, [
        Scene.stretch((0, 0), (1, 1), (0, 0), (0, 0)),
        Scene.image(VOID, texture=ART + "parish_sky.png"),
        Scene.material("ui_parish", VOID, DREAD),
    ])
    # A few of the rites, standing where the vigil stands them: (rite, x, size, how far forward).
    STANDING = [
        (5, "drowned_chapel", 835, 330, 0.0), (6, "pale_shepherd", 1118, 330, 0.030),
        (7, "hollow_mouth", 1745, 330, 0.0), (2, "weeping_statue", 1455, 280, 0.040),
        (0, "grave_lantern", 975, 210, 0.085),
    ]
    for prefix, growth in (("ThMirror", True), ("ThRite", False)):
        for rite, art, x, size, forward in STANDING:
            y = 0.632 + forward
            at = Scene.box(0, -size * 0.09, size, size, (0.5, 0.0), (x / 1920.0, y)) if growth else \
                Scene.box(0, 0, size, size, (0.5, 1.0), (x / 1920.0, y))
            s.add(f"{prefix}{rite}", canvas, [at, Scene.image(VOID, texture=f"{ART}rites/{art}.png"),
                                              Scene.material("ui_rite", BONE, ICHOR)])

    # The column everything is asked in, down the left, so the parish has the rest of the screen.
    COLUMN = 360.0
    s.add("ThShade", canvas, [
        Scene.stretch((0, 0), (0, 1), (0, 0), (820, 0)),
        Scene.image((1.0, 1.0, 1.0, 1.0)),
        ("ui_image_style", [("fill", "linear"), ("gradient_angle", 90.0), ("gradient_end", list(fade(VOID, 0.0))),
                            ("gradient_middle", list(fade(VOID, 0.80))), ("gradient_middle_stop", 0.62),
                            ("gradient_start", list(fade(VOID, 0.92))), ("gradient_stops", 3)]),
    ])

    def place(name, comps, x, y, w, h):
        return s.add(name, canvas, [Scene.box(COLUMN + x, y, w, h, MID, (0.0, 0.5))] + comps)

    # Layout is authored at one scale and the glyphs inside it grow with the keeper's setting, so
    # every vertical gap is at least the written size of the label above it times the largest
    # scale the slider offers.
    def room(written, padding=8.0):
        return written * LARGEST_TYPE + padding

    FIELD_W = 420.0
    ROW_H = 48.0

    place("ThTitle", [Scene.image((1.0, 1.0, 1.0, 1.0), texture=ART + "logo.png")], 0, -338, 560, 140)
    place("ThSubtitle", [Scene.text("Keep the parish. Count what it costs you.", BODY, 18.0, BONE_DIM, "center")], 0, -248, 520, 30)
    y = -248 + room(15.0)
    # What this keeper already is, for a keeper who is already something.
    place("ThStanding", [Scene.text("", BODY, 14.0, BONE_FAINT, "center", wrap=True)], 0, y + 10, 480, 48)
    COLUMN_TOP = y + 62.0
    place("ThStatus", [Scene.text("", BODY, 14.0, BONE_DIM, "center", wrap=True)], 0, 420, 520, 56)

    at = COLUMN_TOP
    place("ThNameLabel", [Scene.text("Your name", BODY, 15.0, BONE_FAINT)], 0, at, FIELD_W, 22)
    at += room(15.0, padding=10.0)
    place("ThNameBox", [Scene.text_box("Keeper", 20, "alphanumeric")], 0, at, FIELD_W, 48)
    at += room(18.0, padding=34.0)
    place("ThPlay", [*Scene.carved("Keep vigil", 20.0, ICHOR, 1.0), Scene.selectable("threshold")], 0, at, FIELD_W, 58)
    at += room(18.0, padding=28.0)
    place("ThCongregation", [*Scene.carved("Congregation", 17.0, seed=2.0), Scene.selectable("threshold")], 0, at, FIELD_W, ROW_H)
    at += room(15.0, padding=28.0)
    place("ThSettings", [*Scene.carved("Settings", 17.0, seed=3.0), Scene.selectable("threshold")], 0, at, FIELD_W, ROW_H)
    at += room(15.0, padding=28.0)
    place("ThLeave", [*Scene.carved("Leave", 17.0, seed=4.0), Scene.selectable("threshold")], 0, at, FIELD_W, ROW_H)

    at = COLUMN_TOP
    place("ThAddressLabel", [Scene.text("Host address", BODY, 15.0, BONE_FAINT)], 0, at, FIELD_W, 22)
    at += room(15.0, padding=10.0)
    place("ThAddressBox", [Scene.text_box("127.0.0.1:7777", 48, "host")], 0, at, FIELD_W, 48)
    at += room(18.0, padding=34.0)
    place("ThHost", [*Scene.carved("Host a congregation", tone=SIGIL, seed=5.0), Scene.selectable("threshold")], 0, at, FIELD_W, ROW_H)
    at += room(15.0, padding=28.0)
    place("ThJoin", [*Scene.carved("Join one", seed=6.0), Scene.selectable("threshold")], 0, at, FIELD_W, ROW_H)

    settings_rows(place, "Th", COLUMN_TOP, "threshold")
    # Beginning again asks twice before it does anything, and sits on the page a player has to go
    # looking for.
    place("ThWipe", [*Scene.carved("Begin a new vigil", 14.0, DREAD, 7.0), Scene.selectable("threshold")], 0, COLUMN_TOP + SETTINGS_STEP * 3 + 26.0, 280, 42)

    # One back, shared by every page that is not the root - which is the page it goes to.
    place("ThBack", [*Scene.carved("Back", seed=8.0), Scene.selectable("threshold")], 0, 330, 200, 44)

    body = s.render("# Hollowtide - the threshold. Authored chrome; ThresholdScreen only binds and drives it.\n")
    # Splice the hand-written camera / script-root / canvas prologue over the placeholders.
    prologue = (
        CAMERA.format(node=node_id("Main Camera"), clear="0.012, 0.014, 0.018")
        + "\n"
        + """[[entities]]
euler = [ 0.0, 0.0, 0.0 ]
name = 'Threshold'
node = %d
parent = -1
position = [ 0.0, 0.0, 0.0 ]
scale = [ 1.0, 1.0, 1.0 ]

    [[entities.scripts]]
    type = 'ThresholdScreen'
""" % node_id("Threshold")
        + "\n"
        + CANVAS.format(name="ThresholdUI", node=node_id("ThresholdUI"))
    )
    return splice(body, prologue, 3)


# ══════════════════════════════════════════════════════════════════════════════════════
# Vigil - the fixed chrome. Ledger ROWS stay script-built under LedgerViewport.
# ══════════════════════════════════════════════════════════════════════════════════════
def vigil():
    s = Scene()
    s.add("Main Camera", transform=True)
    s.add("Parish", transform=True)
    canvas = s.add("HollowUI", transform=False)
    s.add("Session", transform=True)
    for i in range(4):
        s.add(f"Spawn{i}", transform=True)

    # ── backdrop ────────────────────────────────────────────────────────────────────
    s.add("ParishBackdrop", canvas, [
        Scene.stretch((0, 0), (1, 1), (0, 0), (0, 0)),
        Scene.image(VOID, texture=ART + "parish_sky.png"),
        Scene.material("ui_parish", VOID, DREAD),
    ])

    def at(parent, name, comps, x, y, w, h, pivot=(0.0, 0.0), anchor=(0.0, 0.0)):
        return s.add(name, parent, [Scene.box(x, y, w, h, pivot, anchor)] + comps)

    # ── the nave ────────────────────────────────────────────────────────────────────
    # Everything in it hangs from the horizon. The left is the parish; the sigil and what it can
    # be asked for stand in one column on the right, in front of the moon.
    nave = s.add("HudNave", canvas, [
        Scene.stretch((0, 0), (1, 1), (0, BAR_H), (-LEDGER_W, 0)),
        Scene.image(CLEAR),
    ])
    ALTAR, GROUND = (1.0, HORIZON), (0.0, HORIZON)
    AX, WIDE = -200.0, 380.0
    # The well stands on the flags in front of everything else, with what it gives written under it.
    # The moon is behind it, so its shadow comes toward the viewer and puts out the light on the water.
    at(nave, "NaveWellShadow", Scene.surface("shade", fade(VOID, 0.94)), AX, 90, 600, 300, (0.5, 0.0), ALTAR)
    at(nave, "NaveWellMirror", [Scene.image(VOID, texture=ART + "rites/ichor_well.png"), Scene.material("ui_rite", BONE, ICHOR)], AX, 158, 352, 190, (0.5, 0.0), ALTAR)
    at(nave, "NaveSigil", [Scene.image(VOID, texture=ART + "rites/ichor_well.png"), Scene.material("ui_rite", BONE, ICHOR), Scene.selectable("nave")], AX, 170, 352, 352, (0.5, 1.0), ALTAR)
    plate = at(nave, "NavePlate", Scene.surface("shade", fade(VOID, 0.70)), AX, 214, WIDE, 134, (0.5, 0.0), ALTAR)
    at(plate, "NaveHint", [Scene.text("Gather", DISPLAY, 20.0, BONE, "center")], 20, 18, WIDE - 40, 36)
    at(plate, "NaveHandValue", [Scene.text("", BODY, 15.0, ICHOR, "center")], 0, 56, WIDE, 30)
    # Fervour: the one meter filled by hand, between what a hand is worth and what it can buy.
    at(plate, "NaveFervourBar", [Scene.image(CLEAR), Scene.progress(fade(P["Ash"], 0.55), ICHOR, 0.0)], 60, 96, WIDE - 120, 4)
    # The dock: everything a keeper can do about the dark, along the foot of the nave. The bell
    # needs a congregation, so Hud shares its third out when there is nobody to hear it.
    DOCK_H, FOOT = 64.0, (0.0, 1.0)
    for i, (nm, label, tone) in enumerate((("NaveStoke", "Stoke the dark", DREAD), ("NaveWard", "Set a ward", ICHOR), ("NaveBell", "Ring the bell", SIGIL))):
        at(nave, nm, [*Scene.carved(label, 18.0, tone, 11.0 + i), Scene.selectable("nave")],
           MARGIN + i * 416.0, -MARGIN, 400, DOCK_H, (0.0, 1.0), FOOT)

    # ── the visitation ──────────────────────────────────────────────────────────────
    # Hidden unless something is walking. For nine seconds it is the only thing in the game that
    # matters, so it stands over the parish and not in a corner.
    # In front of the nave rather than in it: the script raises the rites there, and they would
    # stand on top of anything authored beside them.
    front = s.add("HudFront", canvas, [Scene.stretch((0, 0), (1, 1), (0, BAR_H), (-LEDGER_W, 0))])
    vis = at(front, "VisitationPanel", Scene.surface("tablet", fade(P["Slab"], 0.97), fade(DREAD, 0.75), 21.0), MARGIN, -204, 884, 184, (0.0, 0.0), GROUND)
    at(vis, "VisitationName", [Scene.text("", DISPLAY, 21.0, DREAD, "center")], INSET, 16, 836, 44)
    at(vis, "VisitationLine", [Scene.text("", BODY, 15.0, BONE, "center", wrap=True)], 60, 64, 764, 62)
    at(vis, "VisitationClock", [Scene.text("", BODY, 14.0, BONE_FAINT, "center")], INSET, 134, 836, 32)
    # All four answers, always, including the ones this keeper cannot pay for: seeing that a ward
    # was the thing to have bought is how the next encounter goes better.
    ANSWERS = [("AnswerWard", "Ward it"), ("AnswerOffer", "Offer"), ("AnswerBell", "The bell"), ("AnswerStill", "Stand still")]
    for i, (nm, label) in enumerate(ANSWERS):
        at(front, nm, [
            *Scene.carved(label, 15.0, DREAD, 31.0 + i),
            Scene.selectable("nave"),
        ], MARGIN + i * 224.0, -10, 212, 60, (0.0, 0.0), GROUND)

    # ── something turned up ─────────────────────────────────────────────────────────
    # On the water, below where a keeper is looking while they gather.
    found = at(front, "FoundPanel", Scene.surface("slip", P["Page"], seed=5.0), MARGIN, 18, 780, 142, (0.0, 0.0), GROUND)
    # VOID, not white: ui_relic computes its own colour, so on any frame before the material
    # resolves the plain image draws instead.
    at(found, "FoundArt", [Scene.image(VOID), Scene.material("ui_relic", ICHOR, DREAD)], INSET, INSET, 94, 94)
    at(found, "FoundGrade", [Scene.text("", BODY, 13.0, P["PageIchor"])], 142, 16, 614, 26)
    at(found, "FoundName", [Scene.text("", BODY, 20.0, P["PageText"])], 142, 48, 614, 36)
    at(found, "FoundPowers", [Scene.text("", BODY, 15.0, P["PageIchor"])], 142, 94, 614, 30)

    # ── the bar ─────────────────────────────────────────────────────────────────────
    # Three ideas, left to right: what you have, who you are, how close it is.
    bar = s.add("HudBar", canvas, [
        Scene.stretch((0, 0), (1, 0), (0, 0), (-LEDGER_W, BAR_H)),
    ] + Scene.surface("lintel", mix(P["Stone"], P["Slab"], 0.35), seed=9.0))
    at(bar, "HudIchor", [Scene.text("0", DISPLAY, 33.0, ICHOR)], 32, 4, 370, 58)
    at(bar, "HudRate", [Scene.text("0/s", BODY, 17.0, BONE_DIM)], 32, 62, 170, 28)
    at(bar, "HudMultiplier", [Scene.text("", BODY, 17.0, SIGIL)], 214, 62, 190, 28)
    at(bar, "HudKeeper", [Scene.text("", DISPLAY, 20.0, BONE)], 446, 12, 290, 42)
    at(bar, "HudSigils", [Scene.text("", BODY, 17.0, SIGIL)], 446, 62, 290, 28)
    for i, x in enumerate((418.0, 748.0)):
        at(bar, f"HudDivider{i}", [Scene.image(fade(P["Bone"], 0.30))], x, 20, 1, 62)
    at(bar, "HudDreadCaption", [Scene.text("Dread", BODY, 17.0, BONE_FAINT)], -500, 14, 240, 34, anchor=(1.0, 0.0))
    at(bar, "HudDreadValue", [Scene.text("0.0%", BODY, 17.0, DREAD, "right")], -250, 14, 222, 34, anchor=(1.0, 0.0))
    at(bar, "HudDreadBar", [Scene.image(CLEAR, 7.0), Scene.progress(fade(P["Ash"], 0.45), DREAD, 7.0)], -500, 62, 472, 10, anchor=(1.0, 0.0))

    # ── the congregation ────────────────────────────────────────────────────────────
    # Two by two in the sky, clear of the rites below and the moon beside it.
    CARD_W, CARD_H, CARD_GAP = 436.0, 130.0, 10.0
    CARDS = 36.0
    cong = s.add("CongregationPanel", canvas, [
        Scene.box(MARGIN, BAR_H + 18, CARD_W * 2 + CARD_GAP, CARD_H * 2 + CARD_GAP + CARDS), Scene.image(CLEAR),
    ])
    at(cong, "CongHeading", [Scene.text("The congregation", DISPLAY, 20.0, BONE_DIM)], 4, 0, 420, 28)
    for i in range(4):
        row = at(cong, f"CongRow{i}", Scene.surface("tablet", fade(P["Slab"], 0.94), seed=41.0 + i), (i % 2) * (CARD_W + CARD_GAP), CARDS + (i // 2) * (CARD_H + CARD_GAP), CARD_W, CARD_H)
        at(row, f"CongRow{i}Name", [Scene.text("", BODY, 18.0, BONE)], 28, 12, 240, 32)
        at(row, f"CongRow{i}Ping", [Scene.text("", BODY, 12.0, BONE_FAINT, "right")], 252, 12, CARD_W - 280, 32)
        at(row, f"CongRow{i}Rate", [Scene.text("", BODY, 15.0, BONE_DIM)], 28, 45, CARD_W - 56, 27)
        track = at(row, f"CongRow{i}Track", [Scene.image(PANEL_DEEP, 2.0)], 28, CARD_H - 13, CARD_W - 56, 3)
        at(track, f"CongRow{i}Fill", [Scene.image(DREAD, 2.0)], 0, 0, 1, 4)
        # Three verbs on one line: give them ichor, your dread, or something you dug up.
        for k, (verb, tone) in enumerate((("Tithe", ICHOR), ("Shunt", DREAD), ("Give", ICHOR))):
            at(row, f"CongRow{i}{verb}", [Scene.button(verb, BODY, 13.0, CLEAR, fade(tone, 0.55), BONE_DIM, BONE, 0.0), Scene.skin("stroke", fade(P["Bone"], 0.45)), Scene.selectable("congregation")], 28 + k * 134.0, 78, 124, 34)

    # ── inspecting a relic ──────────────────────────────────────────────────────────
    # Beside the ledger and outside it: the ledger's viewport is masked, and a panel over the list
    # would hide the row being pointed at. Hidden unless something is under the pointer.
    INSPECT_W = 480.0
    inspect = s.add("RelicInspect", canvas, [
        Scene.box(-(LEDGER_W + INSPECT_W + MARGIN), BAR_H + MARGIN, INSPECT_W, 516, (0, 0), (1, 0)),
    ] + Scene.surface("slip", P["Page"], seed=3.0))
    ACROSS = INSPECT_W - INSET * 2.0
    at(inspect, "InspectArt", [Scene.image(VOID), Scene.material("ui_relic", ICHOR, DREAD)], INSET, INSET, 110, 110)
    at(inspect, "InspectName", [Scene.text("", BODY, 19.0, P["PageText"], wrap=True)], 156, 20, INSPECT_W - 156 - INSET, 72)
    at(inspect, "InspectGrade", [Scene.text("", BODY, 13.0, P["PageIchor"])], 156, 102, INSPECT_W - 156 - INSET, 28)
    at(inspect, "InspectRule", [Scene.image(fade(P["PageText"], 0.45))], INSET, 156, ACROSS, 1)
    at(inspect, "InspectWhat", [Scene.text("What it does", BODY, 14.0, P["PageFaint"])], INSET, 172, 260, 24)
    for i in range(5):
        at(inspect, f"InspectPower{i}", [Scene.text("", BODY, 16.0, P["PageIchor"])], INSET, 204 + i * 34, ACROSS, 30)
    at(inspect, "InspectFlavour", [Scene.text("", WHISPER, 15.0, P["PageFaint"], wrap=True)], INSET, 388, ACROSS, 50)
    at(inspect, "InspectFoot", [Scene.text("", BODY, 14.0, P["PageDim"], wrap=True)], INSET, 448, ACROSS, 44)

    # ── the ledger ──────────────────────────────────────────────────────────────────
    ledger = s.add("LedgerPanel", canvas, [
        Scene.stretch((1, 0), (1, 1), (-LEDGER_W, 0), (0, 0)),
    ] + Scene.surface("book", P["Page"], P["PageFaint"]))
    SIDE = 40.0  # paired with Ledger.kPad
    inner = LEDGER_W - SIDE * 2.0
    at(ledger, "LedgerHeading", [Scene.text("The Ledger", DISPLAY, 20.0, P["PageText"])], SIDE + 4, 36, 290, 40)
    LEDGER_TABS = ["Rites", "Offerings", "Communion", "Marks", "Relics", "Voices"]
    tab_w = (inner - 8.0 * 2) / 3
    for i, label in enumerate(LEDGER_TABS):
        at(ledger, f"LedgerTab{i}", [*Scene.inked(label, 16.0), Scene.selectable("ledger")], SIDE + (i % 3) * (tab_w + 8.0), 90 + (i // 3) * 48.0, tab_w, 42)
    # Shares the strip the buy-amount buttons use, which is empty on every tab but the rites.
    at(ledger, "LedgerWearBest", [*Scene.inked("Wear the best three"), Scene.selectable("ledger")], LEDGER_W - SIDE - 282, 36, 282, 40)
    for i, label in enumerate(["x1", "x10", "x100", "Max"]):
        at(ledger, f"LedgerAmount{i}", [*Scene.inked(label, 15.0), Scene.selectable("ledger")], LEDGER_W - SIDE - 282 + i * 72.0, 36, 66, 40)
    s.add("LedgerViewport", ledger, [
        Scene.stretch((0, 0), (1, 1), (SIDE, 196), (-SIDE, -30)),
        Scene.image(CLEAR),
        Scene.mask(),
    ])

    # The whisper feed: a fixed pool of lines above the dock, newest last, spaced for the largest
    # type the slider offers, over a shade so they read against the water.
    WHISPER_STEP, LINES = 15.0 * LARGEST_TYPE + 8.0, 4  # paired with Whispers.kLines
    DOCK_TOP = MARGIN + DOCK_H + 16.0
    s.add("WhisperShade", canvas, [
        Scene.box(0, -DOCK_TOP + 6.0, 1000, LINES * WHISPER_STEP + 12.0, (0.0, 1.0), (0.0, 1.0)),
        Scene.image((1.0, 1.0, 1.0, 1.0)),
        ("ui_image_style", [("fill", "linear"), ("gradient_angle", 90.0), ("gradient_end", list(fade(VOID, 0.0))),
                            ("gradient_start", list(fade(VOID, 0.72)))]),
    ])
    for i in range(LINES):
        s.add(f"WhisperLine{i}", canvas, [
            Scene.box(MARGIN + 8.0, -DOCK_TOP - (LINES - 1 - i) * WHISPER_STEP, 900, WHISPER_STEP, (0.0, 1.0), (0.0, 1.0)),
            Scene.text("", WHISPER, 15.0, BONE_DIM),
        ])

    # ── the offline report ──────────────────────────────────────────────────────────
    # Its own veil, so the report is the only thing on the screen until it has been read.
    veil = s.add("OfflinePanel", canvas, [
        Scene.stretch((0, 0), (1, 1), (0, 0), (0, 0)), Scene.image(fade(VOID, 0.78)),
    ])
    offline = at(veil, "OfflineCard", Scene.surface("slip", P["Page"], seed=7.0), 0, 0, 760, 384, MID, CENTRE)
    at(offline, "OfflineHeading", [Scene.text("While you were away", DISPLAY, 23.0, P["PageText"])], 44, 36, 672, 46)
    at(offline, "OfflineBody", [Scene.text("", BODY, 17.0, P["PageDim"], "left", "top", True)], 44, 104, 672, 156)
    at(offline, "OfflineDismiss", [Scene.button("Take up the vigil", BODY, 17.0, fade(P["PageText"], 0.90), fade(P["PageIchor"], 0.95), P["Page"], BONE, 0.0), Scene.skin("stroke"), Scene.selectable("offline")], 44, 280, 672, 60)

    # ── The vigil's own menu ────────────────────────────────────────────────────────
    # It does NOT pause: a menu that stopped the meter would suspend the game's one bargain while
    # you think about it.
    def vg(name, comps, x, y, w, h):
        return s.add(name, canvas, [Scene.box(x, y, w, h, MID, CENTRE)] + comps)

    # The veil dims the parish without hiding it; the script sets its weight per page.
    s.add("VgMenuVeil", canvas, [
        Scene.stretch((0, 0), (1, 1), (0, 0), (0, 0)),
        Scene.image((VOID[0], VOID[1], VOID[2], 0.82), 0.0),
    ])
    vg("VgMenuTitle", [Scene.text("The vigil stands", DISPLAY, 30.0, BONE, "center")], 0, -190, 900, 56)

    MENU_W = 400.0
    vg("VgResume", [*Scene.carved("Return to it", 17.0, ICHOR, 51.0), Scene.selectable("vigilmenu")], 0, -90, MENU_W, 56)
    vg("VgSettings", [*Scene.carved("Settings", seed=3.0), Scene.selectable("vigilmenu")], 0, -26, MENU_W, 50)
    vg("VgLeave", [*Scene.carved("Leave the parish", seed=52.0), Scene.selectable("vigilmenu")], 0, 32, MENU_W, 50)

    settings_rows(vg, "Vg", -90, "vigilmenu")
    vg("VgBack", [*Scene.carved("Back", seed=8.0), Scene.selectable("vigilmenu")], 0, 96, 200, 46)

    # Flash last: an overlay drawn above everything, gated by its own sort order.
    s.add("VigilFlash", canvas, [
        Scene.stretch((0, 0), (1, 1), (0, 0), (0, 0)),
        Scene.effect("ui_gloom", DREAD, VOID, background=False, sort_order=1000),
    ])

    body = s.render("# Hollowtide - the vigil. Authored chrome; only the ledger ROWS are script-built,\n"
                    "# because they come from the content tables and are re-filled per tab.\n")
    spawns = "".join(
        """[[entities]]
euler = [ 0.0, 0.0, 0.0 ]
name = 'Spawn%d'
node = %d
parent = -1
position = [ %.1f, -0.1, 0.0 ]
scale = [ 1.0, 1.0, 1.0 ]

""" % (i, node_id(f"Spawn{i}"), x)
        for i, x in enumerate([2.6, 3.9, 5.2, 6.5])
    )
    prologue = (
        CAMERA.format(node=node_id("Main Camera"), clear="0.016, 0.019, 0.024")
        + "\n"
        + """[[entities]]
euler = [ 0.0, 0.0, 0.0 ]
name = 'Parish'
node = %d
parent = -1
position = [ 0.0, 0.0, 0.0 ]
scale = [ 1.0, 1.0, 1.0 ]

    [entities.light_2d_settings]
    ambientIntensity = 0.42
    ambient_color = [ 0.1, 0.12, 0.16 ]
    shadowSoftness = 2.4
    shadowStrength = 0.85

    [[entities.scripts]]
    type = 'HollowtideGame'
""" % node_id("Parish")
        + "\n"
        + CANVAS.format(name="HollowUI", node=node_id("HollowUI"))
        + "\n"
        + """[[entities]]
euler = [ 0.0, 0.0, 0.0 ]
name = 'Session'
node = %d
parent = -1
position = [ 0.0, 0.0, 0.0 ]
scale = [ 1.0, 1.0, 1.0 ]

    [[entities.scripts]]
    type = 'HollowtideSession'

""" % node_id("Session")
        + spawns
    )
    return splice(body, prologue, 8)


def splice(body, prologue, placeholder_count):
    """Replace the first N generated placeholder entities with the hand-written prologue."""
    blocks = body.split("[[entities]]")
    head = blocks[0]
    rest = blocks[1 + placeholder_count:]
    return head + prologue + "\n" + "[[entities]]".join([""] + rest).lstrip("\n")


# ── entry point ─────────────────────────────────────────────────────────────────────────

SCENES = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "scenes"))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--force", action="store_true",
                        help="overwrite scenes that already exist, discarding any editor edits")
    parser.add_argument("--out", default=SCENES, help="directory to write into (default: the project's scenes/)")
    args = parser.parse_args()

    written = []
    for name, build in (("Threshold", threshold), ("Vigil", vigil)):
        path = os.path.join(args.out, name + ".scene.toml")
        if os.path.exists(path) and not args.force:
            print(f"refusing to overwrite {path}", file=sys.stderr)
            print("  It may hold editor edits this script knows nothing about.", file=sys.stderr)
            print(f"  Port them into the layout in {os.path.basename(__file__)} first,"
                  " then re-run with --force.", file=sys.stderr)
            return 1
        io.open(path, "w", encoding="utf-8", newline="\n").write(build())
        written.append(path)

    for path in written:
        print("wrote", path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
