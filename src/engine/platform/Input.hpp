#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <glm/glm.hpp>

struct GLFWwindow;

namespace aether
{
	enum class Key : int
	{
		Space = 32,
		Apostrophe = 39,
		Comma = 44,
		Minus = 45,
		Period = 46,
		Slash = 47,
		Num0 = 48,
		Num1,
		Num2,
		Num3,
		Num4,
		Num5,
		Num6,
		Num7,
		Num8,
		Num9,
		Semicolon = 59,
		Equal = 61,
		A = 65,
		B,
		C,
		D,
		E,
		F,
		G,
		H,
		I,
		J,
		K,
		L,
		M,
		N,
		O,
		P,
		Q,
		R,
		S,
		T,
		U,
		V,
		W,
		X,
		Y,
		Z,
		LeftBracket = 91,
		Backslash = 92,
		RightBracket = 93,
		GraveAccent = 96,
		Escape = 256,
		Enter = 257,
		Tab = 258,
		Backspace = 259,
		Insert = 260,
		Delete = 261,
		Right = 262,
		Left = 263,
		Down = 264,
		Up = 265,
		PageUp = 266,
		PageDown = 267,
		Home = 268,
		End = 269,
		CapsLock = 280,
		ScrollLock = 281,
		NumLock = 282,
		PrintScreen = 283,
		Pause = 284,
		F1 = 290,
		F2,
		F3,
		F4,
		F5,
		F6,
		F7,
		F8,
		F9,
		F10,
		F11,
		F12,
		Kp0 = 320,
		Kp1,
		Kp2,
		Kp3,
		Kp4,
		Kp5,
		Kp6,
		Kp7,
		Kp8,
		Kp9,
		KpDecimal = 330,
		KpDivide = 331,
		KpMultiply = 332,
		KpSubtract = 333,
		KpAdd = 334,
		KpEnter = 335,
		KpEqual = 336,
		LeftShift = 340,
		LeftCtrl = 341,
		LeftAlt = 342,
		LeftSuper = 343,
		RightShift = 344,
		RightCtrl = 345,
		RightAlt = 346,
		RightSuper = 347,
		Menu = 348,
	};

	enum class MouseButton : int
	{
		Left = 0,
		Right = 1,
		Middle = 2,
		B4 = 3,
		B5 = 4,
		B6 = 5,
		B7 = 6,
		B8 = 7,
	};

	// Standard-gamepad layout: GLFW's remapped view of any controller found in the SDL
	// controller database it bundles (944 entries), so an Xbox pad, a DualShock and a
	// no-name clone all report through these same names. Values match
	// GLFW_GAMEPAD_BUTTON_* and are cast straight across.
	enum class GamepadButton : int
	{
		A = 0,
		B = 1,
		X = 2,
		Y = 3,
		LeftBumper = 4,
		RightBumper = 5,
		Back = 6,
		Start = 7,
		Guide = 8,
		LeftThumb = 9,
		RightThumb = 10,
		DpadUp = 11,
		DpadRight = 12,
		DpadDown = 13,
		DpadLeft = 14,
	};

	// Values match GLFW_GAMEPAD_AXIS_*. Prefer GetGamepadStick and GetGamepadTrigger over
	// reading these raw - both fix a convention mismatch that stays invisible until a
	// player picks up a controller. See those two functions.
	enum class GamepadAxis : int
	{
		LeftX = 0,
		LeftY = 1,
		RightX = 2,
		RightY = 3,
		LeftTrigger = 4,
		RightTrigger = 5,
	};

	enum class GamepadStick : int
	{
		Left = 0,
		Right = 1,
	};

	enum class GamepadTrigger : int
	{
		Left = 0,
		Right = 1,
	};

	// A stick pushed far enough to count as a direction, for anything that wants a stick to
	// behave like a d-pad (menus, choice lists). See Input::IsGamepadStickFlicked.
	enum class GamepadDirection : int
	{
		Up = 0,
		Down = 1,
		Left = 2,
		Right = 3,
	};

	// Motor strengths, 0..1: `low` is the heavy left motor, `high` the light right one.
	struct RumbleMotors
	{
		float low = 0.0f;
		float high = 0.0f;

		bool operator==(const RumbleMotors&) const = default;
	};

	// One timed rumble pulse, kept apart from the XInput call so its timing is testable
	// without a controller. A new Start replaces the running pulse; it reads zero from the
	// moment its duration runs out, so nothing has to remember to switch it off.
	class RumblePulse
	{
	public:
		// Strengths clamp to 0..1; a duration that is not positive (or NaN) stops the pulse.
		void Start(float low, float high, float seconds, double now);
		void Stop();
		[[nodiscard]] RumbleMotors At(double now) const;

	private:
		RumbleMotors m_motors{};
		double m_until = 0.0;
	};

	class Input
	{
	public:
		Input() = default;
		~Input();

		Input(const Input&) = delete;
		Input& operator=(const Input&) = delete;

		void Init(GLFWwindow* window);

		void Update();

		// The host publishes modal ownership before input polling/cameras/scripts. ImGui
		// reads its own events; gameplay sees neutral input until the modal closes.
		// Releasing a modal never recaptures the pointer: a viewport click must reclaim it.
		void SetEditorModalInputBlocked(bool blocked);
		[[nodiscard]] bool IsEditorModalInputBlocked() const
		{
			return m_editorModalInputBlocked;
		}

		[[nodiscard]] bool IsKeyDown(Key key) const;

		[[nodiscard]] bool IsKeyPressed(Key key) const;

		// The (lowest-numbered) key that transitioned down THIS frame, or Key::None if
		// none did - the primitive a "press any key to rebind" prompt actually needs.
		// Without this, the only way to find out was a per-frame IsKeyPressed scan over
		// every value of the Key enum from script, which works but is the exact kind of
		// thing this class should answer directly: the per-key edge state
		// (m_currKeys/m_prevKeys) already exists here, so scanning it once, natively, is
		// strictly cheaper than kMaxKeys individual calls across the FFI boundary every
		// frame a rebind prompt is open. Ties (two keys land on the same frame - a fast
		// chord, or a synthetic multi-key test injection) resolve to whichever has the
		// lower Key value; there is no principled way to prefer one over the other
		// without knowing what the prompt considers a "real" key versus a modifier, and
		// the scan-based workaround this replaces had the exact same ambiguity.
		[[nodiscard]] Key GetKeyPressedThisFrame() const;

		[[nodiscard]] bool IsKeyReleased(Key key) const;

		// ── Key consumption ──────────────────────────────────────────────────
		// "This key has already been dealt with; nobody downstream gets it."
		//
		// A frame's keyboard is read by several independent consumers in a fixed order
		// - the UI pass, then scripts, then the editor's own shortcuts - and there is
		// no other way for the first of them to say that a key MEANT something. Without
		// it, Escape closing a text field is also Escape leaving the level, and both
		// happen: neither reader can see the other, and the only workarounds available
		// to a game are flags written by one script and read by another, which makes the
		// answer depend on script order and therefore on nothing the game controls.
		//
		// The rule is deliberately positional rather than a priority table: whoever
		// handles a key FIRST owns it, and everything after that frame's consume sees
		// the key as not pressed and not held. Consumers that ran EARLIER are
		// unaffected - a consume is not retroactive - so this can only ever remove an
		// ambiguity, never introduce one.
		//
		// Cleared at the top of every Update(), so a consumption lasts exactly one
		// frame and nothing has to remember to give a key back.
		void ConsumeKey(Key key);

		[[nodiscard]] bool IsKeyConsumed(Key key) const;

		[[nodiscard]] bool IsMouseButtonDown(MouseButton btn) const;
		[[nodiscard]] bool IsMouseButtonPressed(MouseButton btn) const;
		[[nodiscard]] bool IsMouseButtonReleased(MouseButton btn) const;

		[[nodiscard]] glm::vec2 GetMousePos() const;

		// The pixel-space size that GetMousePos() is expressed in: the game render
		// target when a viewport transform is active (editor play), otherwise the
		// window size (shipped game). Scripts need this to unproject the cursor.
		[[nodiscard]] glm::vec2 GetMouseTargetSize() const;

		[[nodiscard]] glm::vec2 GetMouseDelta() const;

		void SetMouseViewportTransform(glm::vec2 viewportMin, glm::vec2 viewportSize, glm::vec2 targetSize);
		void ClearMouseViewportTransform();

		void SetMouseViewportInputActive(bool active)
		{
			m_mouseViewportInputActive = active;
		}

		[[nodiscard]] bool IsMouseViewportInputActive() const
		{
			return m_mouseViewportInputActive;
		}

		// An editor view beside the running game has the real mouse and keyboard, so the game
		// reads neither: flying around it must not also walk the player. Injected input still
		// arrives, because a playtest drives the game, not the editor.
		void SetDeviceInputWithheld(bool withheld)
		{
			m_deviceInputWithheld = withheld;
		}

		// True when mouse coordinates are being remapped into a game viewport, i.e. the game is being
		// hosted inside a tool rather than owning the window. A shipped game never sets one.
		[[nodiscard]] bool HasMouseViewportTransform() const
		{
			return m_mouseViewportTransformActive;
		}

		[[nodiscard]] glm::vec2 GetScrollDelta() const;

		// Whether the user did anything at all this frame. Used to decide if the editor may
		// idle: an editor sitting untouched has no reason to redraw at full rate, but it must
		// come back the instant a mouse moves, so this errs towards reporting activity.
		[[nodiscard]] bool HadActivityThisFrame() const;

		// layout, dead keys, and IME - far more reliable than manual key->char mapping.
		[[nodiscard]] const std::string& GetTypedChars() const;

		// OS clipboard. With no window (unit tests) both fall back to an internal string, so
		// cut/copy/paste logic is exercisable headless.
		[[nodiscard]] std::string GetClipboardText() const;
		void SetClipboardText(std::string_view text);

		// A delivered paste event carries text independently of the shortcut that requested it.
		void SetPendingPasteText(std::string_view text) { m_pendingPasteText = text; }
		[[nodiscard]] std::optional<std::string> TakePendingPasteText();

		void SetMouseCaptured(bool captured)
		{
			m_mouseCaptured = captured;
		}

		// Hide the OS pointer so a game can draw its own. HIDDEN, not DISABLED: the pointer keeps its
		// real screen position and reports normally, it simply is not painted - so mouse input, window
		// chrome and alt-tab all behave exactly as before. DISABLED would lock the pointer to the window
		// and switch to raw virtual motion, which is what an FPS wants and what a game drawing a pointer
		// at a true screen position very much does not.
		void SetOsCursorVisible(bool visible);

		[[nodiscard]] bool IsOsCursorVisible() const
		{
			return m_osCursorVisible || m_editorModalReclaimRequired;
		}

		[[nodiscard]] bool IsMouseCaptured() const
		{
			return m_mouseCaptured || m_editorModalInputBlocked;
		}

		// -- Cursor lock (FPS-style pointer lock) --------------------------------
		// Distinct from SetMouseCaptured/IsMouseCaptured above (an unrelated flag: "something
		// else consumed this frame's mouse", e.g. an ImGui widget being dragged) and from
		// SetOsCursorVisible (HIDDEN keeps the pointer's real absolute screen position and
		// just stops painting it). Locked switches GLFW to CURSOR_DISABLED: the pointer is
		// hidden, confined to the window, and GetMouseDelta() reports unbounded relative
		// motion instead of an absolute position that stops dead at the screen edge - what a
		// first-person camera needs and what a custom-drawn (HIDDEN) pointer very much does
		// not. See UpdateCursorLock for how a request actually becomes the applied state.

		// What the current game/script wants (persists across frames until changed). Does
		// not by itself touch GLFW - see UpdateCursorLock, the only thing that applies it,
		// and only when its caller says Play is actually active (see Application::OnUpdate).
		void RequestCursorLock(bool requested)
		{
			m_cursorLockRequested = requested;
		}

		[[nodiscard]] bool IsCursorLockRequested() const
		{
			return m_cursorLockRequested;
		}

		// Called once per frame by the app layer while Play is active, never outside it - a
		// game that requests capture has zero effect in edit mode. Combines the request with
		// window focus and the escape hatch (Escape) into the actual lock state, and also
		// updates GameOwnsInput below off the same key press - see that method's own doc
		// comment for why the two are handled together but are not the same flag. A request
		// that goes false clears the escape latch, so the next fresh request locks again
		// rather than staying silently vetoed forever.
		//
		// Escape is NOT consumed here: a script's own Escape-driven UI (a pause menu) must
		// see the identical press in the identical frame this unlocks the cursor, or it
		// waits for a second press while the game silently re-requests the lock it was
		// just released from (FirstPersonPlayer-style scripts gate their re-request on
		// their own menu's IsOpen, which needs this exact press to become true at all).
		void UpdateCursorLock(bool windowFocused);

		void SetCursorLocked(bool locked);

		[[nodiscard]] bool IsCursorLocked() const
		{
			return m_cursorLocked;
		}

		// -- Input ownership (game vs. editor panels) ----------------------------
		// A THIRD, independent concept alongside cursor lock (FPS relative motion) and OS
		// cursor visibility (SetOsCursorVisible) - none of the three implies either of the
		// others. A paused game with its own menu open wants exactly: owns input (so the
		// editor's docked panels - File Explorer, Console, anything else - do not receive
		// the click meant for the menu's own Resume button), lock OFF, cursor VISIBLE. That
		// combination is unrepresentable through lock/visibility alone, which is what let a
		// free OS cursor sit over live editor panels with nothing asking for it - the whole
		// point of adding this rather than widening RequestCursorLock to cover it (that
		// would re-conflate two of the three states this exists to keep apart).
		//
		// Granted when Play starts and by clicking into the viewport (see ViewportPanel);
		// released by Escape - see UpdateCursorLock, which updates both flags off the same
		// press. The editor's own panel loop (DebugLayer) is what actually enforces this,
		// by disabling every panel except the viewport while IsPlaying() && GameOwnsInput().
		void SetGameOwnsInput(bool owns)
		{
			if (owns && m_editorModalInputBlocked)
			{
				return;
			}
			m_gameOwnsInput = owns;
			if (owns)
			{
				m_editorModalReclaimRequired = false;
				m_cursorLockEscaped = false;
				ApplyCursorMode();
			}
		}

		[[nodiscard]] bool GameOwnsInput() const
		{
			return m_gameOwnsInput;
		}

		// Synthetic key injection (headless playtesting via the control server). A
		// synthetic key is OR'd into the real GLFW state each Update(), so held keys
		// drive IsKeyDown and the down-edge still fires IsKeyPressed exactly once.
		void SetSyntheticKey(int key, bool down, bool seedWindowlessState = true)
		{
			if (key >= 0 && key < kMaxKeys)
			{
				m_syntheticKeys[key] = down;
				// Seed the live state ONLY when there is no window. A windowless unit test
				// never calls Update(), which is what normally derives m_currKeys, so without
				// this it would observe nothing.
				//
				// With a window this write is actively harmful and must not happen: Update()
				// owns both arrays and begins with `m_prevKeys = m_currKeys`. Seeding
				// m_currKeys here means the next Update() copies the already-pressed state
				// into m_prevKeys, so curr and prev are both true and the down-edge is gone -
				// IsKeyPressed never fires for injected keys, while IsKeyDown still works.
				// That silently breaks every headless playtest that waits on a key press.
				if (m_window == nullptr && seedWindowlessState)
				{
					m_currKeys[key] = m_currKeys[key] || down;
				}
			}
		}

		void ClearSyntheticKeys()
		{
			m_syntheticKeys.fill(false);
			// Symmetric with SetSyntheticKey: a windowless caller has no Update() to
			// re-derive m_currKeys, so without this a cleared key would stay down forever.
			if (m_window == nullptr)
			{
				m_currKeys.fill(false);
			}
		}

		// Synthetic TEXT injection, the character-level counterpart to SetSyntheticKey: the
		// string is appended to the next frame's GetTypedChars(), so a headless test types
		// through exactly the path a real keyboard does. Consumed and cleared each Update().
		void SetSyntheticChars(std::string_view chars)
		{
			m_pendingChars.append(chars);
			// Seed the live buffer too, the way SetSyntheticKey seeds m_currKeys. Only when there is
			// no window: Update() rebuilds m_typedChars from m_pendingChars every frame, so seeding a
			// windowed Input would deliver the text twice. Windowless unit tests never call Update(),
			// and without this they could never observe a typed character at all.
			if (m_window == nullptr)
			{
				m_typedChars.append(chars);
			}
		}

		void ClearSyntheticChars()
		{
			m_pendingChars.clear();
			if (m_window == nullptr)
			{
				m_typedChars.clear();
			}
		}

		// Synthetic MOUSE injection, same contract as keys: buttons OR into the real
		// state each Update() so IsMouseButtonDown and the Pressed/Released edges all
		// fire. A synthetic cursor position, once set, overrides the real one until
		// cleared - together these let a headless test drive click-and-drag tools
		// (drawing, painting) exactly like a player would.
		void SetSyntheticMouseButton(int button, bool down)
		{
			if (button >= 0 && button < kMaxMouseButtons)
			{
				m_syntheticMouseButtons[button] = down;
			}
		}

		// Position is in the same pixel space GetMousePos() reports (see GetMouseTargetSize).
		void SetSyntheticMousePos(glm::vec2 pos)
		{
			m_syntheticMousePos = pos;
			m_hasSyntheticMousePos = true;
		}

		// Explicit browser samples also support windowless tests. Native polling never enables this override.
		void SetBrowserMouseDelta(glm::vec2 delta)
		{
			m_browserMouseDelta = delta;
			m_hasBrowserMouseDelta = true;
		}
		void SetBrowserScrollDelta(glm::vec2 delta) { m_scrollDelta = delta; }
		void ClearBrowserDeltas()
		{
			SetBrowserMouseDelta({});
			SetBrowserScrollDelta({});
		}
		// Use after discarding an unfocused sample; the next focused sample establishes its own origin.
		void RequestMouseResync() { m_mouseNeedsResync = true; }

		void ClearSyntheticMouse()
		{
			m_syntheticMouseButtons.fill(false);
			m_hasSyntheticMousePos = false;
		}

		// -- Gamepads ---------------------------------------------------------
		// Polled in Update() alongside the keyboard, through GLFW's *gamepad* view rather
		// than raw joystick axes: GLFW ships the SDL controller database, so a recognised
		// pad reports one fixed button/axis layout whatever the vendor. A pad GLFW cannot
		// map is reported as not connected rather than as a scrambled pile of axes, which
		// is the honest answer - nothing useful can be done with an unmapped stick.
		//
		// `pad` is a slot in [0, kMaxGamepads). kAnyGamepad reads whichever slot is
		// connected first, and is the default everywhere including the script API: GLFW
		// slots are not compacted, so a single controller routinely enumerates as slot 1
		// or 2 with a virtual device, a wheel or a dormant receiver holding slot 0.
		// Hardcoding slot 0 is the classic gamepad bug that works on the developer's
		// machine and does nothing at all on someone else's.
		static constexpr int kAnyGamepad = -1;

		[[nodiscard]] bool IsGamepadConnected(int pad = kAnyGamepad) const;

		// The concrete slot `pad` names, or -1 when nothing is connected there.
		[[nodiscard]] int ResolveGamepad(int pad) const;

		// Human-readable pad name from the mapping database ("Xbox Controller"), for a
		// bindings screen or a "controller connected" toast. Empty when disconnected.
		[[nodiscard]] std::string_view GetGamepadName(int pad = kAnyGamepad) const;

		[[nodiscard]] bool IsGamepadButtonDown(GamepadButton button, int pad = kAnyGamepad) const;
		[[nodiscard]] bool IsGamepadButtonPressed(GamepadButton button, int pad = kAnyGamepad) const;
		[[nodiscard]] bool IsGamepadButtonReleased(GamepadButton button, int pad = kAnyGamepad) const;

		// Stick position with a radial, rescaled deadzone, y flipped so +1 is up.
		//
		// RADIAL, not per-axis: a per-axis deadzone carves a SQUARE dead region out of a
		// round stick, so a fully diagonal push reads (1, 1) - magnitude 1.41, and the
		// character moves 41% faster diagonally - while a stick just off-axis snaps to a
		// pure cardinal and diagonal aiming becomes impossible. Both are the same bug.
		//
		// RESCALED: the magnitude ramps from 0 at the deadzone edge instead of jumping
		// straight to the deadzone value, so there is no visible lurch as the stick
		// leaves the dead region.
		//
		// Y FLIPPED: GLFW follows SDL, where pushing a stick up reports -1, but this
		// engine's world is y-up - a positive velocity moves something up the screen.
		// Passing GLFW's sign through would make every gamepad-driven character walk in
		// the opposite direction to the stick.
		[[nodiscard]] glm::vec2 GetGamepadStick(GamepadStick stick, int pad = kAnyGamepad) const;

		// 0 released .. 1 fully pressed, past a small deadzone.
		//
		// GLFW reports triggers on the same -1..+1 scale as sticks, so an untouched
		// trigger reads -1 and a pass-through reads as "half pressed, backwards". That
		// holds both for pads whose mapping drives the trigger from a real axis and for
		// the ~320 database entries that map it to a plain button, which GLFW converts
		// with `button * 2 - 1` - so one conversion is correct for both.
		[[nodiscard]] float GetGamepadTrigger(GamepadTrigger trigger, int pad = kAnyGamepad) const;

		// Untouched GLFW value in [-1, 1]: no deadzone, no y flip, no trigger remap, for a
		// game that wants its own response curve. Offered because deadzone taste genuinely
		// varies, and withholding the raw value only means it gets reimplemented worse.
		[[nodiscard]] float GetGamepadAxisRaw(GamepadAxis axis, int pad = kAnyGamepad) const;

		// Defaults follow XInput's documented thresholds - 7849/32767 for a thumbstick and
		// 30/255 for a trigger - which is what the hardware is physically built around.
		// Clamped to leave headroom above the deadzone; a deadzone of 1 has no meaning.
		void SetGamepadDeadzones(float stick, float trigger);

		[[nodiscard]] float GetStickDeadzone() const
		{
			return m_stickDeadzone;
		}

		[[nodiscard]] float GetTriggerDeadzone() const
		{
			return m_triggerDeadzone;
		}

		// A stick pushed past the threshold THIS frame, having been inside it last frame -
		// a stick behaving like a d-pad.
		//
		// Menus and choice lists need one step per push, and a stick has no press edge of
		// its own: it is a position, so "is it pushed up" is true every frame it is held and
		// a menu written against it scrolls at one entry per frame. Latched here rather than
		// by each caller because every caller needs the identical thing, and the per-caller
		// version has to invent its own idea of "this frame" - which is how it ends up
		// firing twice when something reads it twice.
		//
		// Release uses a lower threshold than engagement, so a stick resting near the line
		// does not chatter between the two. Both are measured against the DEADZONED magnitude
		// - the same value GetGamepadStick returns - rather than the raw axis, so raising the
		// deadzone raises the physical lean a flick needs, which is what a player adjusting it
		// for a worn stick means.
		[[nodiscard]] bool IsGamepadStickFlicked(GamepadStick stick, GamepadDirection dir, int pad = kAnyGamepad) const;

		// Gamepad-button counterpart of ConsumeKey, and needed for exactly the same reason:
		// the button that activates a menu item must not also reach the game. Without it,
		// the A that picks "Resume" is read a moment later by the player controller and the
		// character jumps as the menu closes.
		//
		// Cleared at the top of every frame's poll, so a consumption lasts one frame and
		// nothing has to remember to give the button back.
		void ConsumeGamepadButton(GamepadButton button, int pad = kAnyGamepad);
		[[nodiscard]] bool IsGamepadButtonConsumed(GamepadButton button, int pad = kAnyGamepad) const;

		// Force feedback: a timed pulse on every connected XInput pad (GLFW has no rumble,
		// so this talks to XInput directly; a pad that is not XInput, and every non-Windows
		// build, keeps the timer but feels nothing). A new pulse replaces the running one and
		// it switches itself off after `seconds`. Play Stop, Pause and Step stop it, so a
		// paused game never buzzes on. Windowless instances (tests) never touch the hardware.
		void Rumble(float low, float high, float seconds);
		void StopRumble();
		// What the motors are being driven at right now.
		[[nodiscard]] RumbleMotors GetRumble() const;

		// Synthetic gamepad injection, same contract as synthetic keys and mouse: an
		// injected pad presents as connected, injected buttons OR into the real state, and
		// an injected axis overrides the real one until cleared. This is what lets a
		// headless playtest drive controller paths with no controller attached - and it is
		// the only way the deadzone and trigger conversions above are testable at all.
		void SetSyntheticGamepadConnected(int pad, bool connected);
		void SetSyntheticGamepadButton(int pad, GamepadButton button, bool down);
		void SetSyntheticGamepadAxis(int pad, GamepadAxis axis, float value);
		void ClearSyntheticGamepads();

		// Timed synthetic-input playback for auto-testing. A sequence is a list of
		// events (seconds-from-start, key, down/up); keyCode kSequenceClear means
		// "release all", kSequenceStick sets gamepad 0's left stick to (stickX, stickY).
		// Driven off a wall clock in Update(), so it survives variable framerate and
		// needs no per-frame dt. See engine.play_input_sequence.
		static constexpr int kSequenceClear = -1;
		static constexpr int kSequenceStick = -2;
		struct InputSequenceEvent
		{
			float time = 0.0f;
			int keyCode = 0; // kSequenceClear / kSequenceStick, else a GLFW key code
			bool down = false;
			float stickX = 0.0f;
			float stickY = 0.0f;
		};

		void PlayInputSequence(std::vector<InputSequenceEvent> events);
		void StopInputSequence();
		// Sequence times are game seconds, not wall seconds: the app advances this
		// clock by each simulated frame's dt (0 while paused), so a tuned sequence
		// replays identically at any frame rate or play speed.
		void AdvanceInputSequence(double seconds)
		{
			m_inputSequenceElapsed += seconds;
		}

		// Parses the engine.play_input_sequence text format: lines of
		// "<seconds> <op> [keys...]"; op is hold (keys stay down), press/tap
		// (down now, auto-released ~0.1s later - a real key edge every time),
		// release/up, clear, or "stick <x> <y>" (gamepad 0's left stick, raw -1..1,
		// held until the next stick line; clear centres it). Sets 'error' and returns
		// {} on a bad line.
		// Static so the control endpoint and the test suite share one definition
		// of the format - the press-vs-hold distinction is semantics, not syntax.
		static std::vector<InputSequenceEvent> ParseInputSequence(const std::string& text, std::string& error);

		// GLFW key code for a key name (same vocabulary as engine.send_input):
		// a-z, 0-9, or left/right/up/down/space/enter/escape/tab/shift/ctrl/alt.
		// -1 if unknown.
		static int KeyCodeFromName(std::string name);

		[[nodiscard]] bool IsInputSequenceActive() const
		{
			return m_inputSequenceActive;
		}

	private:
		friend struct InputFocusTestAccess;
		void ApplyNativeMouseSample(glm::vec2 position, bool focused);
		void ApplyNativeFocusEvent(bool focused);
		void TickInputSequence();
		void CentreSequenceStick();

		static void OnScroll(GLFWwindow* window, double xOffset, double yOffset);
		static void OnChar(GLFWwindow* window, unsigned int codepoint);
		static void OnWindowFocus(GLFWwindow* window, int focused);

		static constexpr int kMaxKeys = 349;
		static constexpr int kMaxMouseButtons = 8;
		// Four rather than GLFW's sixteen: four is what XInput exposes, what console local
		// co-op assumes, and what a couch seats. Raising it is a one-line change.
		static constexpr int kMaxGamepads = 4;
		static constexpr int kMaxGamepadButtons = 15;
		static constexpr int kMaxGamepadAxes = 6;

		struct GamepadState
		{
			std::array<bool, kMaxGamepadButtons> curr{};
			std::array<bool, kMaxGamepadButtons> prev{};
			// Seeded to GLFW's RESTING values rather than zero: triggers idle at -1 there,
			// so a zero-filled array reports both triggers as half pressed on any pad that
			// is connected but not yet polled - which a synthetic pad always is.
			std::array<float, kMaxGamepadAxes> axes{0.0f, 0.0f, 0.0f, 0.0f, -1.0f, -1.0f};
			std::array<bool, kMaxGamepadButtons> synthetic{};
			std::array<float, kMaxGamepadAxes> syntheticAxes{0.0f, 0.0f, 0.0f, 0.0f, -1.0f, -1.0f};
			std::array<bool, kMaxGamepadAxes> hasSyntheticAxis{};
			std::array<bool, kMaxGamepadButtons> consumed{};
			std::array<bool, kMaxGamepadButtons> modalSuppressed{};
			// [stick][direction] - whether the stick was past the threshold last frame, and
			// whether it crossed on this one. Derived during the poll rather than on read, so
			// reading a flick twice in one frame gives the same answer both times.
			std::array<std::array<bool, 4>, 2> stickHeld{};
			std::array<std::array<bool, 4>, 2> stickFlicked{};
			std::string name;
			bool connected = false;
			bool syntheticConnected = false;
		};

		void UpdateGamepads();
		// Pushes the pulse's current level to the pads when it changed since the last push.
		void ApplyRumble();
		RumblePulse m_rumble;
		RumbleMotors m_rumbleSent{};
		std::chrono::steady_clock::time_point m_rumbleEpoch = std::chrono::steady_clock::now();

		// Shared by the real poll and by synthetic injection: a windowless test never calls
		// Update(), so without this the flick latch would only ever exist on a real frame and
		// nothing about it would be testable.
		static void DeriveStickFlicks(GamepadState& pad, float deadzone);

		// Resolves kAnyGamepad and range-checks the slot in one place, so every public
		// accessor is a null check rather than its own copy of the bounds logic.
		[[nodiscard]] const GamepadState* Pad(int pad) const;

		GLFWwindow* m_window = nullptr;
		bool m_osCursorVisible = true;
		bool m_cursorLockRequested = false;
		bool m_cursorLocked = false;
		// Set when Escape releases an active lock; cleared the moment the request itself
		// goes false (see UpdateCursorLock) so a fresh request is never silently vetoed.
		bool m_cursorLockEscaped = false;
		// See GameOwnsInput's own doc comment. Defaults false: nothing owns the panels
		// until Play actually starts (EnterPlayingMode grants it), so edit mode is
		// unaffected and a stray true can never survive into it (StopPlaySession clears it).
		bool m_gameOwnsInput = false;

		std::array<bool, kMaxKeys> m_currKeys{};
		std::array<bool, kMaxKeys> m_prevKeys{};
		std::array<bool, kMaxKeys> m_consumedKeys{};
		std::array<bool, kMaxKeys> m_syntheticKeys{};
		std::array<bool, kMaxMouseButtons> m_syntheticMouseButtons{};
		glm::vec2 m_syntheticMousePos{0.0f};
		glm::vec2 m_browserMouseDelta{};
		bool m_hasBrowserMouseDelta = false;
		bool m_hasSyntheticMousePos = false;
		std::array<bool, kMaxMouseButtons> m_currMouseButtons{};
		std::array<bool, kMaxMouseButtons> m_prevMouseButtons{};

		std::array<GamepadState, kMaxGamepads> m_gamepads{};
		float m_stickDeadzone = 0.24f;
		float m_triggerDeadzone = 0.12f;

		glm::vec2 m_mousePos{};
		glm::vec2 m_prevMousePos{};

		glm::vec2 m_scrollDelta{};
		glm::vec2 m_pendingScroll{};

		std::string m_typedChars;
		std::string m_pendingChars;
		std::string m_clipboardFallback;
		std::optional<std::string> m_pendingPasteText;

		bool m_firstUpdate = true;
		// Set whenever SetCursorLocked actually flips the lock state (see its own
		// comment): the raw GLFW cursor position lives in one coordinate space in
		// NORMAL mode and a separately-integrated virtual one in DISABLED mode, so
		// m_prevMousePos from just before a transition is not comparable to
		// m_mousePos just after one - the mismatch alone reads as a huge delta,
		// on top of whatever real motion happened while a menu had the cursor
		// unlocked. Consumed by Update() exactly like m_firstUpdate: resync once,
		// then get out of the way.
		bool m_mouseNeedsResync = false;
		bool m_mouseCaptured = false;
		bool m_editorModalInputBlocked = false;
		bool m_editorModalReclaimRequired = false;
		std::array<bool, kMaxKeys> m_modalSuppressedKeys{};
		std::array<bool, kMaxMouseButtons> m_modalSuppressedMouseButtons{};
		bool m_mouseViewportInputActive = false;
		bool m_deviceInputWithheld = false;

		std::vector<InputSequenceEvent> m_inputSequence;
		std::size_t m_inputSequenceNext = 0;
		bool m_inputSequenceActive = false;
		bool m_sequenceStickSet = false; // a sequence moved pad 0's left stick: clear/stop centre it
		double m_inputSequenceElapsed = 0.0;

		bool m_mouseViewportTransformActive = false;
		glm::vec2 m_mouseViewportMin{};
		glm::vec2 m_mouseViewportSize{};
		glm::vec2 m_mouseViewportTargetSize{};

		[[nodiscard]] glm::vec2 TransformMousePos(glm::vec2 windowMousePos) const;

		// Shared by SetOsCursorVisible and SetCursorLocked so the two never race over which
		// GLFW cursor-mode call ran last - see SetCursorLocked's comment.
		void ApplyCursorMode();
	};
} // namespace aether
