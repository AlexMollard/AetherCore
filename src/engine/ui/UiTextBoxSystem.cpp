#include "ui/UiTextBoxSystem.hpp"

#include <algorithm>
#include <vector>

#include <entt/entt.hpp>

#include "platform/Input.hpp"
#include "scene/Entity.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/World.hpp"
#include "ui/FontRegistry.hpp"
#include "ui/UiComponents.hpp"
#include "ui/UiTextEdit.hpp"
#include "ui/UiLayoutSystem.hpp"

namespace aether::ui
{
	namespace
	{
		// Held keys repeat like an OS key-repeat: one immediate action, a pause, then a stream.
		constexpr float kRepeatDelay = 0.4f;
		constexpr float kRepeatRate = 0.03f;
		constexpr double kDoubleClickSeconds = 0.35;
		// A second click only pairs with the first if it lands on roughly the same spot. Without this,
		// two clicks at opposite ends of a long field select a word neither of them was near.
		constexpr float kDoubleClickRadius = 5.f;

		TextEditState ToEditState(const UITextBox& box)
		{
			TextEditState s;
			s.text = box.text;
			s.caret = box.caret;
			s.selectionAnchor = box.selectionAnchor;
			s.scrollX = box.scrollX;
			return s;
		}

		void FromEditState(const TextEditState& s, UITextBox& box)
		{
			box.text = s.text;
			box.caret = s.caret;
			box.selectionAnchor = s.selectionAnchor;
			box.scrollX = s.scrollX;
		}

		TextEditLimits LimitsOf(const UITextBox& box)
		{
			TextEditLimits limits;
			limits.contentType = box.contentType;
			limits.allowedChars = box.allowedChars;
			limits.maxLength = box.maxLength;
			return limits;
		}

		bool Focused(World& world, Entity e)
		{
			const auto* s = world.TryGet<UISelectable>(e);
			return s != nullptr && s->focused;
		}

		bool Activated(World& world, Entity e)
		{
			const auto* s = world.TryGet<UISelectable>(e);
			return s != nullptr && s->activated;
		}

		void SetCapture(World& world, Entity e, bool capture)
		{
			const bool has = world.Has<UIKeyboardCapture>(e);
			if (capture && !has)
			{
				world.Emplace<UIKeyboardCapture>(e);
			}
			else if (!capture && has)
			{
				world.Remove<UIKeyboardCapture>(e);
			}
		}

		// True on the down-edge, and again on the repeat schedule while held. One key repeats at a
		// time - the last one pressed - which is what a keyboard does.
		bool KeyAction(Input& input, UITextBox& box, Key key, float dt)
		{
			const auto code = static_cast<int>(key);
			if (input.IsKeyPressed(key))
			{
				box.repeatKey = code;
				box.repeatTimer = kRepeatDelay;
				return true;
			}
			if (box.repeatKey != code || !input.IsKeyDown(key))
			{
				return false;
			}
			box.repeatTimer -= dt;
			if (box.repeatTimer <= 0.f)
			{
				box.repeatTimer = kRepeatRate;
				return true;
			}
			return false;
		}
	} // namespace

	void UiTextBoxSystem::Update(World& world, Input& input, FontRegistry* fonts, float time)
	{
		// Frame delta from the absolute time this system is handed, matching UiWidgetSystem.
		// Clamped so a pause or scene switch cannot jump the caret blink or key repeat.
		static float s_prevTime = time;
		const float dt = std::clamp(time - s_prevTime, 0.f, 0.1f);
		s_prevTime = time;

		const glm::vec2 mouse = input.GetMousePos();
		const bool mouseDown = input.IsMouseButtonDown(MouseButton::Left);
		const bool mousePressed = input.IsMouseButtonPressed(MouseButton::Left);
		const bool shift = input.IsKeyDown(Key::LeftShift) || input.IsKeyDown(Key::RightShift);
		const bool ctrl = input.IsKeyDown(Key::LeftCtrl) || input.IsKeyDown(Key::RightCtrl);
		// Drain once per UI pass, including when no field can accept it, so paste cannot be banked across focus changes.
		auto pendingPaste = input.TakePendingPasteText();

		world.View<UITextBox, UIRect>().each(
		        [&](entt::entity ent, UITextBox& box, UIRect& rect)
		        {
			        const Entity e = World::FromEntt(ent);
			        box.changed = false;
			        box.submitted = false;
			        box.cancelled = false;

			        if (ecs::HasDisabledAncestor(world, e))
			        {
				        box.editing = false;
				        box.dragging = false;
				        box.lastClickTime = -1.0;
				        box.pendingEdit = false; // do not let a stale request fire once re-enabled
				        SetCapture(world, e, false);
				        return;
			        }

			        const glm::vec4 r = rect.resolvedRect;
			        const float scale = rect.resolvedScale;
			        const float innerX = r.x + box.padding * scale;
			        const float innerW = std::max(r.z / scale - 2.f * box.padding, 1.f);
			        const bool hovered = UiHitTest(rect, mouse);
			        const float mouseX = UiScreenToLocal(rect, mouse).x; // along the field as drawn

			        // Losing focus commits and releases the keyboard.
			        if (box.editing && !Focused(world, e))
			        {
				        box.editing = false;
				        box.dragging = false;
				        box.lastClickTime = -1.0;
				        SetCapture(world, e, false);
				        box.pendingEdit = false; // leaving editing drops any stale request too
				        // Entry does a SelectAll and only Escape ever undoes it, so an idle field
				        // would otherwise keep a full-width highlight bar drawn over it forever.
				        box.selectionAnchor = box.caret;
			        }

			        // Activation (click, or Enter/Space while focused) starts editing.
			        bool justActivated = false;
			        if (!box.editing && (Activated(world, e) || box.pendingEdit))
			        {
				        box.editing = true;
				        box.committedText = box.text;
				        box.caretTimer = 0.f;
				        box.repeatKey = 0;
				        justActivated = true;
				        box.pendingEdit = false; // one-shot: consumed on entry, same path as a click/Enter activation
				        SetCapture(world, e, true);
				        TextEditState s = ToEditState(box);
				        SelectAll(s); // entering a field selects it, so typing replaces
				        FromEditState(s, box);
			        }

			        if (!box.editing)
			        {
				        box.pendingEdit = false; // a request cannot outlive this tick if entry never happened
				        return;
			        }

			        const FontAsset* font = fonts != nullptr ? fonts->Load(box.fontName) : nullptr;
			        TextEditState s = ToEditState(box);
			        bool textChanged = false;

			        // ── Mouse: click places the caret, drag extends, double-click selects a word ──
			        if (font != nullptr && mousePressed && hovered)
			        {
				        const std::string display = DisplayText(s.text, box.password);
				        const float localX = (mouseX - innerX) / scale + s.scrollX;
				        const int index = CaretFromPixelX(*font, display, box.pixelSize, localX);
				        const double now = static_cast<double>(time);
				        const glm::vec2 fromLast = mouse - box.lastClickPos;
				        const bool nearLast = glm::dot(fromLast, fromLast) <= kDoubleClickRadius * kDoubleClickRadius * scale * scale;
				        if (box.lastClickTime >= 0.0 && now - box.lastClickTime < kDoubleClickSeconds && nearLast)
				        {
					        SelectWordAt(s, index);
				        }
				        else
				        {
					        s.caret = index;
					        if (!shift)
					        {
						        ClearSelection(s);
					        }
					        box.dragging = true;
				        }
				        box.lastClickTime = now;
				        box.lastClickPos = mouse;
				        box.caretTimer = 0.f;
			        }
			        else if (font != nullptr && box.dragging && mouseDown)
			        {
				        const std::string display = DisplayText(s.text, box.password);
				        s.caret = CaretFromPixelX(*font, display, box.pixelSize, (mouseX - innerX) / scale + s.scrollX);
			        }
			        if (!mouseDown)
			        {
				        box.dragging = false;
			        }

			        // ── Clipboard ───────────────────────────────────────────────────────────────
			        if (ctrl && input.IsKeyPressed(Key::A))
			        {
				        SelectAll(s);
			        }
			        // A masked field never publishes its plaintext: SelectedText reads the real string, so
			        // without this Ctrl+C on a password box hands the OS clipboard the password verbatim.
			        // Cut still deletes - it just has nowhere to put what it removed.
			        if (ctrl && input.IsKeyPressed(Key::C) && HasSelection(s) && !box.password)
			        {
				        input.SetClipboardText(SelectedText(s));
			        }
			        if (ctrl && input.IsKeyPressed(Key::X) && HasSelection(s))
			        {
				        if (!box.password)
				        {
					        input.SetClipboardText(SelectedText(s));
				        }
				        textChanged = DeleteSelection(s) || textChanged;
			        }
			        if (pendingPaste)
			        {
				        if (!justActivated)
				        {
					        textChanged = InsertText(s, LimitsOf(box), *pendingPaste) || textChanged;
				        }
				        pendingPaste.reset();
			        }
			        else if (ctrl && input.IsKeyPressed(Key::V))
			        {
				        textChanged = InsertText(s, LimitsOf(box), input.GetClipboardText()) || textChanged;
			        }

			        // ── Typed characters ────────────────────────────────────────────────────────
			        // Ctrl chords are shortcuts, not text; GLFW does not emit chars for them anyway,
			        // but skipping keeps a stray char from a chord out of the field.
			        // The activation frame is skipped too: nav activates on the Space down-edge and GLFW
			        // emits a char for that same Space, which would land on the just-selected-all field
			        // and replace the entire contents with a single space.
			        if (!ctrl && !justActivated && !input.GetTypedChars().empty())
			        {
				        textChanged = InsertText(s, LimitsOf(box), input.GetTypedChars()) || textChanged;
			        }

			        // ── Caret and deletion ──────────────────────────────────────────────────────
			        if (KeyAction(input, box, Key::Left, dt))
			        {
				        MoveCaret(s, ctrl ? CaretMove::WordLeft : CaretMove::Left, shift);
			        }
			        if (KeyAction(input, box, Key::Right, dt))
			        {
				        MoveCaret(s, ctrl ? CaretMove::WordRight : CaretMove::Right, shift);
			        }
			        if (KeyAction(input, box, Key::Home, dt))
			        {
				        MoveCaret(s, CaretMove::Home, shift);
			        }
			        if (KeyAction(input, box, Key::End, dt))
			        {
				        MoveCaret(s, CaretMove::End, shift);
			        }
			        if (KeyAction(input, box, Key::Backspace, dt))
			        {
				        textChanged = DeleteBackward(s, ctrl) || textChanged;
			        }
			        if (KeyAction(input, box, Key::Delete, dt))
			        {
				        textChanged = DeleteForward(s, ctrl) || textChanged;
			        }

			        // ── Commit / cancel ─────────────────────────────────────────────────────────
			        // Not on the activation frame: nav activates on the Enter down-edge, and that same
			        // edge is still pressed here, so an unguarded commit would take and release the
			        // keyboard inside one frame and pulse `submitted` on a field nobody ever edited -
			        // leaving a keyboard-only user with no way into a text box at all.
			        //
			        // EACH BRANCH CONSUMES THE KEY IT ACTED ON. An editing field is the frame's
			        // first reader of the keyboard - this system runs before any script - and
			        // without the consume the same Escape that cancels a message also reaches
			        // whatever else is listening for it, so one keypress both discards the draft
			        // and quits the level. That was a real defect in Whisper's chat box, and the
			        // flag-shaped workarounds for it (one script publishing "I am typing" for
			        // another to read) can only be right when the two happen to update in the
			        // right order, which nothing guarantees.
			        bool leaveEditing = false;
			        if (justActivated)
			        {
				        // the activation key is not a commit
			        }
			        else if (input.IsKeyPressed(Key::Enter) || input.IsKeyPressed(Key::KpEnter))
			        {
				        box.submitted = true;
				        leaveEditing = true;
				        input.ConsumeKey(Key::Enter);
				        input.ConsumeKey(Key::KpEnter);
			        }
			        else if (input.IsKeyPressed(Key::Escape))
			        {
				        if (s.text != box.committedText)
				        {
					        s.text = box.committedText;
					        s.caret = static_cast<int>(s.text.size());
					        ClearSelection(s);
					        // `changed` fires alongside `cancelled` here: the text really did change, back
					        // to what it was. A consumer reading `changed` as "the user edited this" will
					        // see one phantom edit on cancel, so check `cancelled` first if that matters.
					        textChanged = true;
				        }
				        box.cancelled = true;
				        leaveEditing = true;
				        input.ConsumeKey(Key::Escape);
			        }
			        else if (input.IsKeyPressed(Key::Tab))
			        {
				        // Only reachable when this box is the sole interactable candidate and Tab wrapped
				        // focus back onto it: any other layout moves focus, and the focus-loss branch above
				        // has already ended editing before the code gets here.
				        leaveEditing = true;
				        input.ConsumeKey(Key::Tab);
			        }

			        if (font != nullptr)
			        {
				        ScrollToCaret(s, *font, box.pixelSize, innerW, box.password);
			        }
			        FromEditState(s, box);

			        box.changed = textChanged;
			        box.caretTimer += dt;
			        if (leaveEditing)
			        {
				        box.editing = false;
				        box.dragging = false;
				        box.repeatKey = 0;
				        box.lastClickTime = -1.0; // leaving and clicking back in places a caret, not a word select
				        box.committedText = box.text;
				        box.pendingEdit = false;         // leaving editing drops any stale request too
				        box.selectionAnchor = box.caret; // an idle field must not keep a highlight bar drawn
				        SetCapture(world, e, false);
			        }
		        });

		// Sweep stranded capture markers, so "no capture without an editing box" is an invariant
		// rather than something inferred from the paths above. The loop can only release capture for
		// entities it still sees, and three things put an entity out of its reach: losing the
		// UITextBox, losing the UIRect (the inspector and MCP remove_component both do this), or
		// having `editing` cleared from outside (it is a plain public field). Any of them would keep
		// the marker forever and navigation would go on handing arrows, Enter and Space to a dead
		// element with no recovery short of a scene reload.
		//
		// If a second widget type ever claims the keyboard (the dropdown/spinner UIKeyboardCapture was
		// designed for), it has to be taught here too or this sweep will pull the marker out from under it.
		std::vector<Entity> stranded;
		for (const entt::entity ent : world.View<UIKeyboardCapture>())
		{
			const Entity e = World::FromEntt(ent);
			auto* box = world.TryGet<UITextBox>(e);
			// A box that lost its UIRect drops out of the driving view above, so its `editing`
			// is never cleared from inside it. Clearing it here rather than only pulling the
			// marker keeps the two in step: a rect put back later re-enters through activation,
			// not through a stale `editing` flag nobody set.
			if (box != nullptr && !world.Has<UIRect>(e))
			{
				box->editing = false;
				box->dragging = false;
				box->pendingEdit = false;
			}
			if (box == nullptr || !box->editing)
			{
				stranded.push_back(e);
			}
		}
		// Collected first: mutating a view's own storage while iterating it is not safe in EnTT.
		for (const Entity e : stranded)
		{
			world.Remove<UIKeyboardCapture>(e);
		}
	}
} // namespace aether::ui
