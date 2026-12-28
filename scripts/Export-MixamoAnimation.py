import os
import sys

import bpy


def argument_after(prefix):
    for index, argument in enumerate(sys.argv):
        if argument == prefix:
            return sys.argv[index + 1]
    raise RuntimeError(f"missing {prefix}")


source = os.path.abspath(argument_after("--source"))
destination = os.path.abspath(argument_after("--destination"))

bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.fbx(filepath=source, automatic_bone_orientation=False)

for obj in list(bpy.data.objects):
    if obj.type not in {"ARMATURE", "EMPTY"}:
        bpy.data.objects.remove(obj, do_unlink=True)

os.makedirs(os.path.dirname(destination), exist_ok=True)
bpy.ops.export_scene.gltf(
    filepath=destination,
    export_format="GLTF_SEPARATE",
    export_animations=True,
    export_skins=False,
    export_morph=False,
    export_yup=True,
)
