#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace aether::editor
{
	// One thing wrong in a script.
	struct ScriptProblem
	{
		std::string file;
		int line = 0;
		std::string message;
		// The compiler's own code for it, such as CS1002. Empty for a fault while running.
		std::string code;

		bool operator==(const ScriptProblem&) const = default;
	};

	// "Foo.cs(10,17)" or the older "Foo.cs:10" out of a compiler message. Shared so that
	// anything offering to open the offending file agrees on where it is.
	void ParseScriptErrorLocation(const std::string& error, std::string& outPath, int& outLine);

	// Each compiler error in a build report once, or the whole text as one fault.
	[[nodiscard]] std::vector<ScriptProblem> ParseScriptProblems(const std::string& report);

	// The script problems that stand right now, for everything that marks them.
	class ScriptProblems
	{
	public:
		// A new build report takes the place of everything before it. Returns whether anything changed.
		bool Add(const std::string& report);
		// The same from a build that already lists its errors. Each needs a code.
		void Replace(std::vector<ScriptProblem> problems);
		void Clear();

		[[nodiscard]] const std::vector<ScriptProblem>& All() const
		{
			return m_problems;
		}
		// Whether the scripts do not compile, rather than one having failed while running.
		[[nodiscard]] bool Broken() const;
		[[nodiscard]] int CountIn(const std::filesystem::path& file) const;
		// The first problem in the file a script type is written in, or null.
		[[nodiscard]] const ScriptProblem* ForType(std::string_view typeName) const;
		// Whether one of the files was saved again since, so the next build may well succeed.
		[[nodiscard]] bool EditedSince() const;

	private:
		std::vector<ScriptProblem> m_problems;
		std::filesystem::file_time_type m_newestFile{};
	};
} // namespace aether::editor
