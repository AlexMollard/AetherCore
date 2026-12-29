# Models

AssetPacker reads everything the toon look needs from the character files themselves: MToon colours
and outlines, spring bones, face and hair handling, expressions. Nothing is hand-tuned in this project.

## Ember

`Ember/Ember.vrm` is Ember, AetherCore's mascot and the lead of the street scene, a VRM 1.0 model. She was
made in VRoid Studio 2.18.1 from its preset hair and clothes; the colours, hair streaks and the stitched
logo on her coat were then painted onto the exported file.

- Author: AetherCore
- License: [VRM 1.0](https://vrm.dev/licenses/1.0/) with the permissions in the model's embedded metadata: anyone may use her, personal use for profit, modification and redistribution allowed; corporate commercial use is not
- Attribution: not required
- VRoid Studio's [terms](https://policies.pixiv.net/en.html) also apply to the preset items she is made from

## Ash

`Ash/Ash.vrm` is Ash, Ember's male counterpart, made the same way. His shirt comes from a second export
of the same body and replaces the top that belongs to the coat preset; his eyes are Ember's. The author,
permissions and terms are the same as hers.

## City

`City/*.glb` and `../textures/petal.png` come from code; nothing is downloaded. The results are
checked in, so a fresh clone just opens. To change the street, edit and run the generator (needs
Python with numpy and Pillow, and Windows' Yu Gothic and Bahnschrift fonts for the signs):

    python projects/AnimeNPR/tools/city/build_corner.py

If a change adds, removes or renames a material on some part, delete the `Corner` entity and add the
model again: a scene keeps the list of parts it was saved with.

`Corner.glb` is what you see; `CornerCollision.glb` is the box version the player collides with.
