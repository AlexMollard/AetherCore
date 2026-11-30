# Willowmere client

One C# script and the `Willowmere` scene serve native Vulkan and `webgpu-3d-v1`.
The client sends only intents to the dedicated server. It has no offline movement,
inventory, damage, resource timer, quest reward or host-election simulation.

Click ground to walk, a willow to gather logs, a copper rock to gather ore, Guide
Elowen to talk/deliver five logs, or a Meadow Slime to approach and attack. The
Stop action button cancels the server action. The nickname field applies on the
next join. Disconnect and Reconnect preserve the server-issued profile credential.
Nicknames must fit the server's 32 UTF-8-byte limit; invalid or incomplete Unicode
names show a local validation message before connecting and are never truncated.
Only that opaque credential is written through `SaveData`; inventory stays on the
server. Browser saves use the engine's existing asynchronous storage bridge.

Native defaults: `127.0.0.1:27050`. Browser configuration lives under
`[publish.web.network]`: local gateway `ws://127.0.0.1:8788/net`, public routing
token `willowmere-local`, alias `willowmere`. These are local development defaults;
the gateway must use matching configuration. The browser token is public routing
configuration, never a privileged server credential.

## Art and picking

All village/art geometry is original, generated locally with Python's standard
library. No external models or textures are downloaded. Run
`python projects/Willowmere/tools/generate_art.py` after changing canonical
`assets/world/world.json`. It regenerates the static building layout, paths,
fountain, gardens, boundary trees, and six prefab glTF models with flat normals
and explicit material colors. Resources/guide/enemy positions are read directly
from that same world file by the client. Building footprints are server obstacles.

The fixed camera is a free orthographic camera, height 36, position
`(20.19,37.16,29.4)`, yaw 35 degrees/pitch -48 degrees, looking toward the center
near `(1,0,2)`. Window fronts face positive Z. Ground picking inverts projected
origin/unit-X/unit-Z; it uses the current viewport projection and does not guess
window dimensions. Targets use projected world centers, and HUD panels explicitly
block world clicks. Actor movement interpolates server snapshots for presentation.

## Verification and observation

`dotnet run --project projects/Willowmere/client-tests/ClientTests.csproj` exercises
the inverse projection under viewport translation/oblique axes and rejects singular
and nonfinite input. The browser publisher preflight checks the explicit dependency
closure, including every dynamically instantiated prefab and its model buffers.

`WillowmereClient` exposes `Connected`, `Status`, `PlayerId`, `PlayerCount`,
`ServerTick`, `Health`, `MaxHealth`, `Experience`, `Logs`, `Ore`, `Coins`,
`QuestComplete`, `CurrentAction`, `LastMessage` and `Ticks` for integration
assertions. Compilation/preflight are separate from actual native/browser gameplay
qualification. Integration reports and screenshots belong under `logs/willowmere/`.
The pure protocol validator rejects a malformed snapshot in full before rendering
or freshness updates, including duplicate/missing local players and invalid later
resource/enemy fields. Detach disposes the connection, removes every script-owned
entity hierarchy and restores the prior camera when it still exists.
Snapshots that arrive on the unreliable channel before the reliable welcome are
discarded without buffering, applying state or extending the join timeout. Once
joined, snapshots undergo full validation. Server command rejections keep the
connection alive and show a four-second notice that subsequent snapshots cannot
immediately overwrite; pre-welcome errors still reject the join. `Feedback` exposes
the currently displayed message for integration assertions.

The first prototype uses a fixed desktop-oriented HUD and a compact shared world.
HUD layout responds to `Ui.GetRect(canvas)` after layout and whenever the viewport
resizes. The lower-left panel occupies at most 46% of canvas width, leaving the
lower-right combat clearing clickable. Reconnect/name and disconnect/stop controls
use two rows. Below 900 pixels wide or 500 pixels tall, text and panels compact and
decorative subtitle/help lines hide; health, inventory, quest and controls remain.
`HudWidth`, `HudHeight`, `CompactHud`, `ReconnectPoint` and `DisconnectPoint`
expose actual canvas layout and button-center pixels to qualification tools.
Layout tests cover 640x360, 900x506, 1136x639 and 1920x1080, including the slime's
projected combat area. This does not establish mobile/touch-device qualification.
The prototype does not provide account authentication or camera controls.
