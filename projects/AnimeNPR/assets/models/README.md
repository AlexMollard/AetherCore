# Models

AssetPacker reads everything the toon look needs from the character files themselves: MToon colours
and outlines, spring bones, face and hair handling, expressions. Nothing is hand-tuned in this project.

## Mascot

`Mascot/Mascot.vrm` is AetherCore's mascot and the lead of the street scene, a VRM 1.0 model. She was
made in VRoid Studio 2.18.1 from its preset hair and clothes; the colours, hair streaks and the stitched
logo on her coat were then painted onto the exported file.

- Author: AetherCore
- License: [VRM 1.0](https://vrm.dev/licenses/1.0/) with the permissions in the model's embedded metadata: anyone may use her, personal use for profit, modification and redistribution allowed; corporate commercial use is not
- Attribution: not required
- VRoid Studio's [terms](https://policies.pixiv.net/en.html) also apply to the preset items she is made from

## Vita

`Vita/Vita.glb` is the unmodified VRoid character "Vita", a VRM 0.x model kept as a second test character.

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
