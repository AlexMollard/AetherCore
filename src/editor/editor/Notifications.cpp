#include "editor/Notifications.hpp"

#include <algorithm>
#include <ranges>
#include <utility>

namespace aether::editor
{
	namespace
	{
		bool Fades(const NoticeKind kind)
		{
			return kind == NoticeKind::Success || kind == NoticeKind::Info;
		}
	} // namespace

	Notifications& Notifications::Get()
	{
		static Notifications instance;
		return instance;
	}

	void Notifications::Post(Notice notice)
	{
		if (notice.key.empty())
		{
			notice.key = notice.title;
		}
		const std::scoped_lock lock(m_mutex);
		m_incoming.push_back({.notice = std::move(notice)});
	}

	void Notifications::Resolve(const std::string_view key)
	{
		const std::scoped_lock lock(m_mutex);
		m_incoming.push_back({.notice = {.key = std::string(key)}, .resolve = true});
	}

	bool Notifications::PopsUp(const NoticeKind kind) const
	{
		return popups == Popups::All || (popups == Popups::Problems && (kind == NoticeKind::Error || kind == NoticeKind::Warning));
	}

	void Notifications::Take(Notice notice, const double now)
	{
		const auto same = std::ranges::find_if(m_entries, [&](const Entry& entry) { return entry.notice.key == notice.key; });
		const bool pops = PopsUp(notice.kind);
		if (same == m_entries.end())
		{
			m_entries.push_back({.notice = std::move(notice), .id = m_nextId++, .raisedAt = now, .fadeFrom = now, .card = pops, .unread = true});
			return;
		}

		Entry entry = std::move(*same);
		const bool ongoing = entry.notice.kind == NoticeKind::Progress && notice.kind == NoticeKind::Progress;
		if (ongoing)
		{
			entry.notice = std::move(notice);
			*same = std::move(entry);
			return;
		}
		const bool repeat = !notice.replaces && entry.notice.kind == notice.kind;
		const bool stayAway = repeat && entry.dismissedAt >= 0.0 && now - entry.dismissedAt < kStayAway;
		entry.count = repeat ? entry.count + 1 : 1;
		entry.notice = std::move(notice);
		entry.raisedAt = now;
		entry.fadeFrom = now;
		if (!stayAway)
		{
			entry.card = pops;
			entry.leavingAt = -1.0;
			entry.dismissedAt = -1.0;
			entry.unread = true;
		}
		// The latest news goes to the end, where the newest card and history row are.
		m_entries.erase(same);
		m_entries.push_back(std::move(entry));
	}

	void Notifications::MakeRoom(const double now)
	{
		const auto stays = [](const Entry& entry) { return entry.card && entry.leavingAt < 0.0; };
		auto cards = static_cast<std::size_t>(std::ranges::count_if(m_entries, stays));
		while (cards > kMostCards)
		{
			// Good news goes first, then the oldest problem. The newest one always gets its turn.
			const auto last = std::prev(m_entries.end());
			auto out = std::find_if(m_entries.begin(), last, [&](const Entry& entry) { return stays(entry) && Fades(entry.notice.kind); });
			if (out == last)
			{
				out = std::find_if(m_entries.begin(), last, [&](const Entry& entry) { return stays(entry) && entry.notice.kind != NoticeKind::Progress; });
			}
			if (out == last)
			{
				break;
			}
			out->leavingAt = now;
			--cards;
		}
	}

	void Notifications::Update(const double now, const std::uint64_t held)
	{
		std::vector<Incoming> incoming;
		{
			const std::scoped_lock lock(m_mutex);
			incoming.swap(m_incoming);
		}
		for (Incoming& item: incoming)
		{
			if (item.resolve)
			{
				std::erase_if(m_entries, [&](const Entry& entry) { return entry.notice.key == item.notice.key; });
			}
			else
			{
				Take(std::move(item.notice), now);
			}
		}

		for (Entry& entry: m_entries)
		{
			if (!entry.card)
			{
				continue;
			}
			if (entry.id == held && entry.leavingAt < 0.0)
			{
				// Counted again from the moment the pointer leaves.
				entry.fadeFrom = now;
			}
			else if (entry.leavingAt < 0.0 && Fades(entry.notice.kind) && now - entry.fadeFrom >= kFadeAfter)
			{
				entry.leavingAt = now;
			}
			else if (entry.leavingAt >= 0.0 && now - entry.leavingAt >= kLeaveSeconds)
			{
				entry.card = false;
				entry.leavingAt = -1.0;
			}
		}
		MakeRoom(now);
		while (m_entries.size() > kMostKept)
		{
			m_entries.pop_front();
		}
	}

	void Notifications::Dismiss(const std::uint64_t id, const double now)
	{
		const auto it = std::ranges::find_if(m_entries, [&](const Entry& entry) { return entry.id == id; });
		if (it != m_entries.end())
		{
			it->leavingAt = now;
			it->dismissedAt = now;
			it->unread = false;
		}
	}

	void Notifications::Raise(const std::string_view key, const double now)
	{
		const auto it = std::ranges::find_if(m_entries, [&](const Entry& entry) { return entry.notice.key == key; });
		if (it == m_entries.end())
		{
			return;
		}
		Entry entry = std::move(*it);
		entry.card = true;
		entry.leavingAt = -1.0;
		entry.dismissedAt = -1.0;
		entry.raisedAt = now;
		entry.fadeFrom = now;
		m_entries.erase(it);
		m_entries.push_back(std::move(entry));
		MakeRoom(now);
	}

	void Notifications::MarkRead()
	{
		for (Entry& entry: m_entries)
		{
			entry.unread = false;
		}
	}

	void Notifications::Clear()
	{
		std::erase_if(m_entries, [](const Entry& entry) { return entry.notice.kind != NoticeKind::Progress; });
	}

	const Notifications::Entry* Notifications::Find(const std::string_view key) const
	{
		const auto it = std::ranges::find_if(m_entries, [&](const Entry& entry) { return entry.notice.key == key; });
		return it == m_entries.end() ? nullptr : &*it;
	}

	std::size_t Notifications::Unread() const
	{
		return static_cast<std::size_t>(std::ranges::count_if(m_entries, [](const Entry& entry) { return entry.unread; }));
	}

	const Notifications::Entry* Notifications::Working() const
	{
		for (const Entry& entry: std::views::reverse(m_entries))
		{
			if (entry.notice.kind == NoticeKind::Progress)
			{
				return &entry;
			}
		}
		return nullptr;
	}
} // namespace aether::editor
