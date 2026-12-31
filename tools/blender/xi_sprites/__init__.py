"""Blender add-on: draws a character's DS sprites without leaving Blender.

The panel is in the 3D view's sidebar, tab "XI Sprites". "Draw sprite"
runs tools/sprite_nds.py as a separate process, so Blender's own Python
needs none of the tools' packages (numpy, Pillow). The process runs in
the background and Blender stays usable; the sprite, one facing or the
whole 8-facing sheet, opens in an Image Editor when it is done.

Set the tools folder, the Python that runs them and the game folder in
the add-on's preferences. The sprites are drawn from the game's files,
as sprite_nds.py draws them for the card. Drawing the scene's own model
(glTF in, plan step A2), the rig check and "Load from game" (A1) come
with those steps.

Install: zip the xi_sprites folder, then Edit > Preferences > Add-ons >
Install from Disk (Blender 4.2 or later).
"""
import os
import subprocess
import tempfile

import bpy

bl_info = {
    'name': 'XI Sprites',
    'author': 'xi-on-anything',
    'version': (0, 1, 0),
    'blender': (4, 2, 0),
    'location': 'View3D > Sidebar > XI Sprites',
    'description': 'Draws DS sprites with tools/sprite_nds.py',
    'category': 'Import-Export',
}

FACINGS = ('s', 'se', 'e', 'ne', 'n', 'nw', 'w', 'sw')
MOTIONS = (('idl', 'Idle', ''), ('wlk', 'Walk', ''), ('run', 'Run', ''),
           ('btl', 'Battle stance', ''), ('at0', 'Attack 1', ''),
           ('at1', 'Attack 2', ''), ('at2', 'Attack 3', ''))
RACES = (('1', 'Hume male', ''), ('2', 'Hume female', ''),
         ('3', 'Elvaan male', ''), ('4', 'Elvaan female', ''),
         ('5', 'Tarutaru male', ''), ('6', 'Tarutaru female', ''),
         ('7', 'Mithra', ''), ('8', 'Galka', ''))
# how much the Image Editor enlarges a sprite
ZOOM = 4.0
DEFAULT_LOOK = '0x8,0x101d,0x201d,0x301d,0x401d,0x501d,0x6161,0x7021,0'

# the running draw, one at a time: (process, log path, out folder, name)
_job = None


def prefs(context):
    return context.preferences.addons[__package__].preferences


class XiSpritePrefs(bpy.types.AddonPreferences):
    """Where the tools, their Python and the game are."""

    bl_idname = __package__

    tools: bpy.props.StringProperty(
        name='Tools folder', subtype='DIR_PATH',
        description='The folder holding sprite_nds.py')
    python: bpy.props.StringProperty(
        name='Python', default='py -3.12',
        description='The command that runs Python with numpy and Pillow')
    game: bpy.props.StringProperty(
        name='Game folder', subtype='DIR_PATH',
        description='The FINAL FANTASY XI install the sprites come from')
    image: bpy.props.StringProperty(
        name='Client image', subtype='FILE_PATH',
        description='The unpacked FFXiMain.dll; empty for the tools\' '
        'default')

    def draw(self, context):  # pylint: disable=unused-argument
        for prop in ('tools', 'python', 'game', 'image'):
            self.layout.prop(self, prop)


class XiSpriteSettings(bpy.types.PropertyGroup):
    race: bpy.props.EnumProperty(name='Race', items=RACES)
    look: bpy.props.StringProperty(
        name='Look', default=DEFAULT_LOOK,
        description='face,head,body,hands,legs,feet,main,sub,ranged')
    motion: bpy.props.EnumProperty(name='Motion', items=MOTIONS)
    frames: bpy.props.IntProperty(name='Frames', default=1, min=1, max=32)
    show: bpy.props.EnumProperty(
        name='Show',
        items=[('sheet', 'Sheet', 'Every facing and frame')] +
        [(f, f.upper(), f'Facing {f}, first frame') for f in FACINGS])
    status: bpy.props.StringProperty()


def command(p, s, out, name):
    """The sprite_nds.py command line, as a list for subprocess."""
    script = os.path.join(bpy.path.abspath(p.tools), 'sprite_nds.py')
    cmd = p.python.split() + [script, bpy.path.abspath(p.game),
                              '--race', s.race, '--look', s.look,
                              '--motion', s.motion,
                              '--frames', str(s.frames),
                              '--out', out, '--name', name]
    if p.image:
        cmd += ['--image', bpy.path.abspath(p.image)]
    return cmd


def problems(p):
    """What stops a draw, in words, or an empty list."""
    out = []
    tools = bpy.path.abspath(p.tools)
    if not os.path.isfile(os.path.join(tools, 'sprite_nds.py')):
        out.append('No sprite_nds.py in the tools folder')
    if not os.path.isdir(bpy.path.abspath(p.game)):
        out.append('The game folder is not set')
    if p.image and not os.path.isfile(bpy.path.abspath(p.image)):
        out.append('The client image is not found')
    return out


def image_editor(context):
    """An Image Editor's (window, area), opening a window when none is."""
    for window in context.window_manager.windows:
        for area in window.screen.areas:
            if area.type == 'IMAGE_EDITOR':
                return window, area
    bpy.ops.wm.window_new()
    window = context.window_manager.windows[-1]
    area = window.screen.areas[0]
    area.type = 'IMAGE_EDITOR'
    return window, area


def show_image(context, path):
    """Load path afresh and put it in an Image Editor, enlarged."""
    name = os.path.basename(path)
    old = bpy.data.images.get(name)
    if old:
        bpy.data.images.remove(old)
    img = bpy.data.images.load(path)
    window, area = image_editor(context)
    area.spaces.active.image = img
    region = next(r for r in area.regions if r.type == 'WINDOW')
    with context.temp_override(window=window, area=area, region=region):
        bpy.ops.image.view_zoom_ratio(ratio=ZOOM)


def _poll():
    """Timer: waits for the draw process, then shows its result."""
    global _job  # pylint: disable=global-statement
    proc, log, out, name = _job
    if proc.poll() is None:
        return 0.25
    _job = None
    context = bpy.context
    s = context.scene.xi_sprites
    if proc.returncode:
        with open(log, encoding='utf-8', errors='replace') as f:
            last = [line for line in f.read().splitlines() if line]
        s.status = (last[-1] if last else 'failed')[:200]
        print(f'XI Sprites: draw failed, log in {log}')
        return None
    pick = 'sheet' if s.show == 'sheet' else f'{s.show}_0'
    show_image(context, os.path.join(out, f'{name}_{pick}.png'))
    s.status = 'Drawn'
    return None


# Blender wants _OT_ and _PT_ in these names.
class XI_OT_draw_sprite(bpy.types.Operator):  # pylint: disable=invalid-name
    """Draw the sprite with tools/sprite_nds.py and show it"""
    bl_idname = 'xi_sprites.draw'
    bl_label = 'Draw sprite'

    def execute(self, context):
        global _job  # pylint: disable=global-statement
        if _job:
            self.report({'WARNING'}, 'A sprite is still being drawn')
            return {'CANCELLED'}
        p = prefs(context)
        bad = problems(p)
        if bad:
            for line in bad:
                self.report({'ERROR'}, line)
            return {'CANCELLED'}
        s = context.scene.xi_sprites
        out = os.path.join(tempfile.gettempdir(), 'xi_sprites')
        os.makedirs(out, exist_ok=True)
        name = f'race{s.race}_{s.motion}'
        log = os.path.join(out, f'{name}.log')
        # pylint: disable-next=consider-using-with
        with open(log, 'w', encoding='utf-8') as f:
            proc = subprocess.Popen(command(p, s, out, name), stdout=f,
                                    stderr=subprocess.STDOUT,
                                    cwd=bpy.path.abspath(p.tools))
        _job = (proc, log, out, name)
        s.status = 'Drawing...'
        bpy.app.timers.register(_poll, first_interval=0.25)
        return {'FINISHED'}


class XI_PT_sprites(bpy.types.Panel):  # pylint: disable=invalid-name
    """The sidebar panel with the sprite's settings and its button."""

    bl_label = 'XI Sprites'
    bl_space_type = 'VIEW_3D'
    bl_region_type = 'UI'
    bl_category = 'XI Sprites'

    def draw(self, context):
        s = context.scene.xi_sprites
        col = self.layout.column()
        for prop in ('race', 'look', 'motion', 'frames', 'show'):
            col.prop(s, prop)
        for line in problems(prefs(context)):
            col.label(text=line, icon='ERROR')
        col.operator(XI_OT_draw_sprite.bl_idname, icon='RENDER_STILL')
        if s.status:
            col.label(text=s.status)


CLASSES = (XiSpritePrefs, XiSpriteSettings, XI_OT_draw_sprite,
           XI_PT_sprites)


def register():
    for cls in CLASSES:
        bpy.utils.register_class(cls)
    bpy.types.Scene.xi_sprites = bpy.props.PointerProperty(
        type=XiSpriteSettings)


def unregister():
    del bpy.types.Scene.xi_sprites
    for cls in reversed(CLASSES):
        bpy.utils.unregister_class(cls)
