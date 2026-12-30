# AetherCore website

The public-facing site lives in `website/`. Edit that copy rather than the earlier temporary preview. It is plain HTML, CSS and JavaScript, with no build step or server-side runtime. Development articles live in `website/articles/`.

The landing page flows from the hero and direct Play action into one image-led feature explorer, a grid of nine projects (why each exists and what it shows off), Get started (requirements, licence, build commands and a first script), a compact three-entry development-note preview, and a compact resource footer. Features come before projects so a visitor meets the engine first. The former workspace/showcase promotion blocks, oversized closing pitch and duplicate “Follow the systems” explorer are removed.

The hero uses a factual engine description, not an advertising slogan or repeated brand labels. It uses a foreground gradient into the page background on desktop and mobile. Keep that vertical fade above the horizontal text-contrast shade so the bottom edge reaches the exact background colour.

Headers follow the landing-page order: Projects, Features, Anime, Development, then direct Play, Docs and Get started links. The feature explorer uses desktop category tabs and a native mobile selector. Each panel has one large capture, six short lines with key terms in `<b>`, supporting pictures or real code, and a one-line limit. Panels share a CSS grid cell: the tallest content determines the space, so switching categories does not move later sections, and no fixed pixel height or nested scrolling is needed. Inactive panels are inert and hidden from accessibility APIs; without JavaScript every category remains readable in document order.

### Engine captures

The website hero is a native capture of the playable AnimeNPR street (`website/assets/website-hero.webp`); AetherCore branding is `website/assets/aethercore-app-icon.png`. Every feature category leads with its own real capture, and supporting pictures and notes may reuse one. Captions say what is visible and nothing more.

| Asset in `website/assets/` | Source |
| --- | --- |
| `website-hero.webp`, `anime-*.webp` | AnimeNPR street, native renderer (see below) |
| `sunset-sanctuary.webp`, `sunset-meadow.webp`, `sunset-trail.webp`, `feature-ui.webp`, `engine-publish.webp` | The published Sunset Sanctuary page: play, journal and the start screen |
| `share.jpg` | `website-hero.webp` cropped to 1200 × 630, for link previews. Every page names it in its `og:image` tag |
| `project-*.webp` | One per project card: the running game, native renderer |
| `oathmere-*.webp` | Oathmere on its test server, native renderer: `PostProcess.FinalColor` at 2560 × 1440, downsampled once |
| `twinsanity-*.webp` | The Twinsanity hub, native renderer. `twinsanity-normals` is Crash before and after smoothing |
| `feature-networking.webp` | A guest's view of a live Whisper match between separate processes |
| `editor-material-graph`, `-anime-material`, `-animation` | AnimeNPR in the editor |
| `editor-2d`, `editor-pixel-art`, `editor-scripting` | INKBOUND in the editor |
| `editor-physics`, `editor-agents`, `editor-assets`, `editor-render-graph` | Sandbox in the editor |
| `editor-play` | Ember Run playing in the editor |
| `editor-ui` | Hollowtide playing in the editor |
| `editor-look`, `editor-scene`, `editor-particles`, `editor-audio` | Sunset Sanctuary in the editor. For the shots its HUD was deleted and a chime entity and fire preset were added, none of it saved |

Editor pictures are the **whole editor window at 2560 × 1440, never cropped or composited**. To retake one, start the project through the control endpoint, apply the layout that suits the subject (for example `Rendering / Look-dev`, `2D / Sprites` or `UI / HUD`), and close the Project, Build and Console panels, which show local folder paths. Open the Inspector sections you need before Play, since they are locked while it runs. Take the shot with `viewport.screenshot`, run one editor at a time so the frame rate in the status bar is honest, and close with Discard. Save as WebP at quality 84.

The README's `docs/images/showcase.webp` tiles `sunset-sanctuary.webp` over four project captures with rounded corners on a transparent background. Rebuild it when those change, and update its content-version query in `README.md`.

### Anime captures

The `anime-*.webp` images and the README's `docs/images/anime-street.webp`, which tiles the same shots, come from the playable scene in `projects/AnimeNPR`. Open it in the native editor with the viewport on Native resolution at 2560 × 1440, set `graphics.renderScale=2` for the session, press Play, then 1 to 4 for each composed shot (0 returns to play). `anime-street`, `anime-street-above` and `anime-closeup` move the `Camera` entity with `scene.transform` after shots 1, 1 and 2. Capture `PostProcess.FinalColor` and downsample once to 2560 × 1440 with Lanczos. The images are not retouched.

### Hero capture

The hero comes from the same session as the anime captures, with the same settings. Press 1 for the crossing shot, then move the `Camera` entity with `scene.transform` to position (-2.9, 0.7, 8.6), aimed at (-2.05, 1.3, 5.2). That puts the pair on the right on desktop, clear of the text, with the sun between them and the headline. Capture and downsample it the same way.

Update both hero image URLs’ content-version query when replacing the image, to avoid stale cached previews.

### Adding development notes

Add the article under `website/articles/` and its image/title/description entry to `website/notes.html`. The archive uses an ordinary wrapping editorial grid; entries do not depend on JavaScript. Keep only the latest three entries on the homepage. Add its slug to the list in `tools/website/smoke.cjs`, and point the previous last note’s Next link at it.

Lead each section with the plain answer, put key terms and numbers in `<b>`, and prefer a `figure.diagram` (inline SVG), a table or a capture to another paragraph. Link source files without line numbers, which go stale.

## Local preview

From the repository root:

```powershell
python -m http.server 8000 --bind 127.0.0.1
```

Open <http://127.0.0.1:8000/website/>. Keeping the `/website/` prefix exercises relative asset and article URLs, as required for a GitHub Pages project site.

## Browser verification

Install the repository-pinned Playwright version into ignored local tooling:

```powershell
npm install --prefix .temp/website-checks --no-save --package-lock=false playwright@1.62.1
node .temp/website-checks/node_modules/playwright/cli.js install chromium
node tools/website/smoke.cjs http://127.0.0.1:8000/website/
```

The check exercises desktop and mobile navigation, sticky headers, category selection and keyboard navigation, stable content positions when switching features, image dialogs, image loading, overflow, browser errors, and article/archive navigation. All feature content remains available without JavaScript. It also rejects game-package downloads during ordinary homepage browsing before Play. Screenshots go into ignored `logs/website/`. `AETHER_PLAYWRIGHT_MODULE` can point to an existing Playwright installation instead.

## GitHub Pages

`.github/workflows/pages.yml` publishes the **contents** of `website/` as the site root, preserving `.nojekyll` and relative URLs. It runs only through `workflow_dispatch`: pushes, pull requests and schedules do not deploy. The job uses a standard Ubuntu runner and runs only while this repository is public.

After committing and pushing the workflow to `master`, open **Actions → Publish website → Run workflow**, select `master`, and run it. Alternatively:

```powershell
gh workflow run pages.yml --ref master
```

Repository **Settings → Pages → Source** must be **GitHub Actions**; this was already configured when the workflow was added. The deployment URL is <https://alexmollard.github.io/AetherCore/>. The workflow uses the built-in token and the `github-pages` environment; no personal access token or paid service is required.

The owner approved one narrow storage exception: the Pages deployment artifact, retained for one day. No general artifacts, dependency caches, engine builds or local untracked captures are uploaded. Checkout includes only committed files, so the WIP game package stays local until deliberately added. Adding this workflow does not publish the site; dispatch it explicitly and verify the resulting live URL.

The public repository is eligible for free GitHub Pages hosting. WebGPU gameplay runs on the visitor's device; Pages serves the static loader, WebAssembly, and game assets rather than renting a GPU per session. Published sites are limited to 1 GB, with a soft bandwidth limit of 100 GB per month. Large or popular demo downloads can reach those limits; GitHub may rate-limit or stop serving the site rather than provide unlimited hosting.

See [GitHub Pages limits](https://docs.github.com/en/pages/getting-started-with-github-pages/github-pages-limits) and [publishing source configuration](https://docs.github.com/en/pages/getting-started-with-github-pages/configuring-a-publishing-source-for-your-github-pages-site).

## WebGPU demos

Use self-contained published game output described in [Web export](web-export.md), not the Python development-gallery server. A static demo must load entirely over HTTPS with project-relative paths and be verified in a WebGPU-capable browser.

### SunsetSanctuary

SunsetSanctuary's self-contained package is tracked in `website/demos/sunset-sanctuary/`. It is copied byte-for-byte from the verified local publisher output, including the manifest and exactly its listed files. `website/demos/fox-showcase/index.html` forwards the demo's old address. The homepage links to [the published player](https://alexmollard.github.io/AetherCore/demos/sunset-sanctuary/) without downloading the game during ordinary homepage browsing.

The package includes the completed grass, direct third-person camera and illustrated journal work. Manual Pages run `40637287836` deployed the authored-graphics fix. The actual HTTPS player was then exercised on hardware WebGPU (NVIDIA, non-fallback): Play, keyboard movement, journal open/close, Stop and Restart all worked with no browser runtime errors or engine diagnostics. Hosted `project.js` exposed the authored `exposureKey: 0.06` and `gtaoStrength: 0.65`. Evidence images are `logs/website/current-captures/browser/hosted-journal.png` and `hosted-movement.png`. Replacement packages still require local export and nested-path/iframe checks followed by target-host verification.

Keep gameplay behind an explicit visitor action and use the player's Play gesture for keyboard focus and audio. Do not ship the development-gallery server. The staged game is approximately 46 MB; measure the complete site again after changing media or packages rather than treating this as a future release budget.

Run the existing production-export verifier against the replacement:

```powershell
$env:AETHER_PLAYWRIGHT_MODULE = (Resolve-Path .temp/website-checks/node_modules/playwright).Path
node tools/browser-tests/verify-export.mjs --root=website/demos/sunset-sanctuary --report=logs/website/fox-staged-export.json
```

Build updates with the normal publisher described in [Web export](web-export.md). Distribute the manifest and exactly its listed files; preserve their bytes and hashes rather than editing generated loader/runtime files. Requalify the replacement before deployment. Keep ZIPs, verification reports, toolchains, and build caches out of `website/`.

`website/demos/**` disables Git text conversion: generated HTML and JavaScript are covered by manifest hashes just like the binary payloads. Keep that byte-preservation rule when adding another staged export.

### Exported player layout

`resources/web/index.html` is the shared source for published players and development previews. Change it rather than hand-editing a generated package. Its Night Amber palette, typography and controls follow the public website while keeping the game central. Standalone exports keep relative runtime paths and do not depend on website CSS or hosted fonts. The game fills the window. The title, `instructions` and Play cover it until it starts; after that only a fullscreen button remains, shown while the pointer is near the top edge. The page says when the game is paused, has stopped or could not load, and offers Play again or Try again. Stop, Restart, Capture frame and gallery comparisons appear only in development previews. Preserve keyboard focus, fullscreen, loading and failure guidance, and diagnostics when changing the layout.

Live `?scene=` previews read the source template immediately. `/projects/` links serve existing exported packages unchanged, so those pages receive layout updates only after re-exporting.

The fullscreen player focuses the canvas and requests Keyboard Lock for `Escape` only. With browser permission, a short Escape press reaches the game without leaving fullscreen; Chrome retains its roughly two-second held-Escape exit gesture. Unsupported or denied capture leaves the browser's normal Escape behavior intact. This applies to JavaScript fullscreen, not the browser's F11 mode. Keyboard Lock support in embedded players is browser-limited. See Chrome's [Keyboard Lock behavior](https://developer.chrome.com/docs/capabilities/web-apis/keyboard-lock) and [permission requirements](https://developer.chrome.com/blog/keyboard-lock-pointer-lock-permission).

Layout verification used the published Sunset Sanctuary package on hardware WebGPU: loading, Play, canvas focus, fullscreen, the paused message, sound returning after a click, stopping, and missing-WebGPU guidance, at 1440 × 900. The start screen was also checked at 390 × 844, 844 × 390 and 2560 × 1080.

### Hard requirement: free playable games and tests

Visitors should be able to launch supported AetherCore games and interactive engine tests from the public website, without installing the engine. Hosting, deployment, and ongoing operation must cost the owner nothing.

- Prefer GitHub Pages with self-contained static WebGPU exports and the free GitHub-provided domain. Compute and rendering run on the visitor's device, not a hosted GPU.
- Do not introduce paid backends, metered services, paid runners, paid storage, automatic upgrades, or a paid fallback. Keep builds local and publishing deliberate; do not enable automatic workflows.
- Load game packages only after an explicit Play action, not on landing-page load. Keep the combined published site within the 1 GB limit and account for game downloads against the 100 GB/month soft bandwidth limit.
- Before publishing each game or test, verify its real export on the target HTTPS host: asset loading, WebGPU startup, input, and gameplay/test behavior. A working local development gallery is not proof of static-host compatibility. Unsupported browsers must receive a clear message rather than a paid or server-rendered fallback.
- GitHub Pages is not a multiplayer server or native test runner. Only browser-compatible games and tests that need no paid server-side runtime are eligible.
- If a required export or deployment cannot operate entirely for free, evaluate another hosting method against its current free-tier terms and technical requirements. Do not switch providers or accept overage billing automatically.
- If no verified zero-cost option fits, omit the playable demo or remove it from hosting and retain screenshots, video, or source links. The website remains useful without live gameplay. Free hosting takes precedence over having a playable demo.

This is a bounded free-hosting requirement, not a promise of unlimited traffic or compatibility with every AetherCore game. Live demos remain unpublished until those checks pass.
