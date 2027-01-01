#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "editor/ScriptProblems.hpp"

namespace aether::app
{
	struct LayerContext;
}

namespace aether::editor
{
	enum class NoticeKind : std::uint8_t
	{
		Error,
		Warning,
		Success,
		Progress,
		Info,
	};

	struct NoticeAction
	{
		std::string label;
		std::function<void(app::LayerContext&)> run;
		// Leaves the card up, for actions that do not deal with what it says.
		bool keepsCard = false;
	};

	struct Notice
	{
		NoticeKind kind = NoticeKind::Info;
		std::string title;
		std::string detail;
		// Notices with the same key share one card. Empty means the title.
		std::string key;
		std::vector<NoticeAction> actions;
		std::vector<ScriptProblem> problems;
		// Taken away once this says no. Empty for what stays true.
		std::function<bool(const app::LayerContext&)> stillTrue;
		// 0 to 1 for work in progress; negative when there is no telling.
		float progress = -1.0f;
		// Shows how long is left to act on it.
		bool countdown = false;
		// Takes the place of the last one with its key instead of being counted as a repeat.
		bool replaces = false;
	};

	// What the editor has to tell the user: cards in the corner, and a history behind the bell.
	// Post and Resolve work from any thread. Everything else belongs to the main thread.
	class Notifications
	{
	public:
		static constexpr std::size_t kMostCards = 3;
		static constexpr std::size_t kMostKept = 60;
		static constexpr double kFadeAfter = 5.0;
		static constexpr double kLeaveSeconds = 0.25;
		// A repeat of something dismissed this recently does not bring its card back.
		static constexpr double kStayAway = 30.0;

		enum class Popups : std::uint8_t
		{
			All,
			Problems,
			None,
		};

		struct Entry
		{
			Notice notice;
			std::uint64_t id = 0;
			int count = 1;
			double raisedAt = 0.0;
			// What the time to fade counts from: later than raisedAt once the pointer has held it.
			double fadeFrom = 0.0;
			// When its card started to leave. Negative while it stays.
			double leavingAt = -1.0;
			double dismissedAt = -1.0;
			bool card = false;
			bool unread = false;
		};

		[[nodiscard]] static Notifications& Get();

		void Post(Notice notice);
		// Takes away everything about `key`: it has been fixed, or no longer applies.
		void Resolve(std::string_view key);

		// Once a frame. `held` is the card under the pointer, which stays.
		void Update(double now, std::uint64_t held);
		void Dismiss(std::uint64_t id, double now);
		// Brings a card back that was dismissed or pushed out.
		void Raise(std::string_view key, double now);
		void MarkRead();
		// Empties the history, except for work still going on.
		void Clear();

		// Oldest first.
		[[nodiscard]] const std::deque<Entry>& Entries() const
		{
			return m_entries;
		}
		[[nodiscard]] const Entry* Find(std::string_view key) const;
		[[nodiscard]] std::size_t Unread() const;
		// The newest piece of work going on.
		[[nodiscard]] const Entry* Working() const;

		Popups popups = Popups::All;

	private:
		struct Incoming
		{
			Notice notice;
			bool resolve = false;
		};

		void Take(Notice notice, double now);
		void MakeRoom(double now);
		[[nodiscard]] bool PopsUp(NoticeKind kind) const;

		std::mutex m_mutex;
		std::vector<Incoming> m_incoming;
		std::deque<Entry> m_entries;
		std::uint64_t m_nextId = 1;
	};
} // namespace aether::editor
