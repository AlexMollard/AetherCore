# Models

## Vita

`Vita/Vita.glb` is the unmodified VRoid character "Vita". AssetPacker reads everything the toon look
needs from the file itself: MToon colours and outlines, spring bones, face and hair handling,
expressions. Nothing about her is hand-tuned in this project.

- Author: VRoid Project
- Model title: Vita
- License: [VRoid Hub permissions](https://hub.vroid.com/license?allowed_to_use_user=everyone&characterization_allowed_user=everyone&corporate_commercial_use=allow&credit=unnecessary&modification=allow&personal_commercial_use=profit&redistribution=allow&sexual_expression=allow&version=1&violent_expression=allow), as recorded in the model's embedded VRM metadata: personal and commercial use, modification and redistribution allowed
- Attribution: not required

## City

`City/*.glb` and `../textures/petal.png` come from code; nothing is downloaded. The results are
checked in, so a fresh clone just opens. To change the street, edit and run the generator (needs
Python with numpy and Pillow, and Windows' Yu Gothic and Bahnschrift fonts for the signs):

    python projects/AnimeNPR/tools/city/build_corner.py

If a change adds, removes or renames a material on some part, delete the `Corner` entity and add the
model again: a scene keeps the list of parts it was saved with.

`Corner.glb` is what you see; `CornerCollision.glb` is the box version the player collides with.
