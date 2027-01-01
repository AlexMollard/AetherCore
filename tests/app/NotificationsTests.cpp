#include <doctest/doctest.h>

#include <algorithm>
#include <string>

#include "editor/Notifications.hpp"
#include "editor/ScriptProblems.hpp"

using namespace aether::editor;

namespace
{
	std::size_t Cards(const Notifications& store)
	{
		return static_cast<std::size_t>(std::ranges::count_if(store.Entries(), [](const auto& entry) { return entry.card && entry.leavingAt < 0.0; }));
	}
} // namespace

TEST_CASE("Good news fades, problems stay, and the history keeps both")
{
	Notifications store;
	store.Post({.kind = NoticeKind::Success, .title = "Published"});
	store.Post({.kind = NoticeKind::Error, .title = "Could not save"});
	store.Update(0.0, 0);
	CHECK(Cards(store) == 2);
	CHECK(store.Unread() == 2);

	store.Update(4.0, store.Find("Published")->id); // the pointer is on it
	store.Update(6.0, 0);
	CHECK(Cards(store) == 2);
	store.Update(9.5, 0);
	CHECK(Cards(store) == 1);
	CHECK(store.Entries().size() == 2);

	store.Resolve("Could not save");
	store.Update(10.0, 0);
	CHECK(Cards(store) == 0);
	CHECK(store.Find("Could not save") == nullptr);
}

TEST_CASE("Repeats share a card, and a dismissed one is left alone for a while")
{
	Notifications store;
	const auto fail = [&](const double now)
	{
		store.Post({.kind = NoticeKind::Warning, .title = "Autosave failed"});
		store.Update(now, 0);
	};
	fail(0.0);
	fail(1.0);
	REQUIRE(store.Entries().size() == 1);
	CHECK(store.Entries().front().count == 2);

	store.Dismiss(store.Entries().front().id, 2.0);
	store.Update(3.0, 0);
	fail(4.0);
	CHECK(Cards(store) == 0);
	CHECK(store.Entries().front().count == 3);
	fail(2.0 + Notifications::kStayAway);
	CHECK(Cards(store) == 1);
}

TEST_CASE("At most three cards, and good news makes room first")
{
	Notifications store;
	store.Post({.kind = NoticeKind::Error, .title = "first"});
	store.Post({.kind = NoticeKind::Success, .title = "good"});
	store.Post({.kind = NoticeKind::Error, .title = "second"});
	store.Post({.kind = NoticeKind::Progress, .title = "work"});
	store.Update(0.0, 0);
	CHECK(Cards(store) == Notifications::kMostCards);
	CHECK(store.Find("good")->leavingAt >= 0.0);

	store.Post({.kind = NoticeKind::Error, .title = "third"});
	store.Update(1.0, 0);
	CHECK(store.Find("first")->leavingAt >= 0.0);
	store.Raise("first", 2.0);
	CHECK(store.Find("first")->leavingAt < 0.0);
	CHECK(Cards(store) == Notifications::kMostCards);
}

TEST_CASE("Progress updates its card in place, and a hidden one returns when the work is done")
{
	Notifications store;
	const auto report = [&](const NoticeKind kind, const float progress, const double now)
	{
		store.Post({.kind = kind, .title = "Publishing", .key = "publish", .progress = progress, .replaces = true});
		store.Update(now, 0);
	};
	report(NoticeKind::Progress, 0.1f, 0.0);
	store.Dismiss(store.Working()->id, 0.5);
	report(NoticeKind::Progress, 0.6f, 1.0);
	CHECK(store.Entries().size() == 1);
	CHECK(store.Working()->count == 1);
	CHECK(Cards(store) == 0);
	report(NoticeKind::Success, 1.0f, 2.0);
	CHECK(store.Working() == nullptr);
	CHECK(Cards(store) == 1);
}

TEST_CASE("Popups can be turned down without losing the history")
{
	Notifications store;
	store.popups = Notifications::Popups::Problems;
	store.Post({.kind = NoticeKind::Success, .title = "good"});
	store.Post({.kind = NoticeKind::Error, .title = "bad"});
	store.Update(0.0, 0);
	CHECK(Cards(store) == 1);
	CHECK(store.Unread() == 2);
}

TEST_CASE("A build report gives each error once, with its place")
{
	const std::string line = R"(C:\game\scripts\Player.cs(12,9): error CS1002: ; expected [C:\game\scripts\AetherGame.csproj])";
	const std::string other = R"(C:\game\scripts\Enemy.cs(3,1): error CS0246: The type 'Foo' could not be found [C:\game\scripts\AetherGame.csproj])";
	const auto found = ParseScriptProblems("Project script build failed:\n  " + line + "\r\n  " + other + "\n" + line + "\n");
	REQUIRE(found.size() == 2);
	CHECK(found[0].file == R"(C:\game\scripts\Player.cs)");
	CHECK(found[0].line == 12);
	CHECK(found[0].code == "CS1002");
	CHECK(found[0].message == "; expected");
	CHECK(found[1].line == 3);

	ScriptProblems problems;
	CHECK(problems.Add(line));
	CHECK(problems.Broken());
	CHECK(problems.ForType("Game.Player") != nullptr);
	CHECK(problems.ForType("Enemy") == nullptr);
	CHECK(problems.CountIn(R"(C:\game\scripts\Player.cs)") == 1);

	// A fault while running says so once, and takes the place of the old build's errors.
	CHECK(problems.Add("NullReferenceException in Enemy.OnUpdate"));
	CHECK_FALSE(problems.Broken());
	CHECK(problems.All().size() == 1);
	CHECK_FALSE(problems.Add("NullReferenceException in Enemy.OnUpdate"));
}
