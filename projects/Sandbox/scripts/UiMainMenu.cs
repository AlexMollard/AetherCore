using System.Numerics;
using AetherCore;

namespace AetherGame;

/// <summary>
/// The game's front door: title, Play (the existing Host/Join lobby), Play Solo (skip
/// straight to the arena, offline), Settings, Quit. Built entirely from script, matching
/// every other Sandbox screen (NetSandboxConnectMenu, SpawnMenu) rather than
/// scene-authored widgets - see <see cref="UiSettingsScreen"/>'s own file comment for the
/// one place that convention runs into a real SDK limit (sliders/toggles have no
/// script-side factory at all, unlike Button/Image/Text/TextBox).
/// </summary>
/// <remarks>
/// <para>
/// <b>Today this is the only in-game path into multiplayer.</b> Before this scene existed,
/// <c>ProjectSettings.toml</c>'s <c>startupscene</c> pointed straight at the arena
/// ("Sandbox"), so a published build dropped a player into solo play with no way to reach
/// <c>SandboxMenu</c>'s Host/Join screen at all - repointing <c>startupscene</c> at this
/// scene is what restores that path. This scene does not replace
/// <c>NetSandboxConnectMenu</c>'s connect ceremony; "Play" only ever hands off to it via
/// <see cref="Scene.Load"/>, exactly the way that screen already expects to be reached.
/// </para>
/// <para>
/// No <see cref="Net.HasAuthority"/> gate anywhere here, unlike every per-player script in
/// the arena (FirstPersonPlayer, PhysicsGun, SpawnMenu, PropSpawner): this scene never
/// spawns a session or a player, so there is no ownership to resolve - every peer that
/// ever loads this scene is looking at their own private copy of it, the same reason
/// <c>NetSandboxConnectMenu</c> does not gate on authority either.
/// </para>
/// <para>
/// Settings is a sibling script on this same entity (<see cref="UiSettingsScreen"/>),
/// shared with the in-arena Pause Menu (a second, independent instance of the same
/// class). This script never owns Settings' own Back/Close behaviour - it only opens it
/// and notices, by polling <see cref="UiSettingsScreen.IsOpen"/>, when the screen has
/// closed itself again, so Settings does not need to know which screen opened it.
/// </para>
/// </remarks>
public sealed class UiMainMenu : EntityScript
{
    private enum Screen { Title, Settings }

    private Entity _canvas;
    private MenuList _menu = null!;

    private Screen _screen = Screen.Title;

    public override void OnAttach()
    {
        _canvas = UiTheme.CreateCanvas();

        UiTheme.CreateMenuHeading(_canvas, "Sandbox");
        _menu = new MenuList(_canvas, new Vector2(0.0f, 0.5f), new Vector2(UiTheme.MenuLeft, -110.0f), 380.0f,
                "Play", "Play Solo", "Settings", "Quit");
        _menu.SetActive(true);

        // Typing nothing, looking at nothing here - no pointer lock wanted, same
        // reasoning as NetSandboxConnectMenu's own OnAttach.
        Input.CursorLockRequested = false;
        Input.OsCursorVisible = true;
    }

    public override void OnUpdate(float deltaTime)
    {
        UiSettingsScreen? settings = GetScript<UiSettingsScreen>();

        if (_screen == Screen.Settings)
        {
            // Settings closes itself (its own Back button); this only notices the
            // transition back rather than owning Close() itself - see this class's
            // own file comment.
            if (settings == null || !settings.IsOpen)
            {
                ShowTitle();
            }
            return;
        }

        switch (_menu.Tick(deltaTime))
        {
            case 0:
                Scene.Load("SandboxMenu");
                break;
            case 1:
                Scene.Load("Sandbox");
                break;
            case 2 when settings != null:
                _canvas.SetActive(false);
                settings.Open();
                _screen = Screen.Settings;
                break;
            case 3:
                App.Quit();
                break;
        }
    }

    private void ShowTitle()
    {
        _screen = Screen.Title;
        _canvas.SetActive(true);
        _menu.SetActive(true);
    }
}
