#include "editor/ScriptProblems.hpp"

#include <algorithm>
#include <cctype>
#include <regex>
#include <system_error>

namespace aether::editor
{
	namespace
	{
		// File names differ in case and slashes between the compiler and the file browser.
		std::string FileKey(const std::filesystem::path& path)
		{
			const std::u8string text = path.lexically_normal().generic_u8string();
			std::string key(text.begin(), text.end());
#ifdef _WIN32
			std::ranges::transform(key, key.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
			return key;
		}

		std::filesystem::path FilePath(const ScriptProblem& problem)
		{
			return std::filesystem::path(std::u8string(problem.file.begin(), problem.file.end()));
		}

		std::filesystem::file_time_type NewestFile(const std::vector<ScriptProblem>& problems)
		{
			auto newest = std::filesystem::file_time_type::min();
			for (const ScriptProblem& problem: problems)
			{
				std::error_code ec;
				const auto written = std::filesystem::last_write_time(FilePath(problem), ec);
				newest = ec ? newest : std::max(newest, written);
			}
			return newest;
		}

		std::string FirstLine(const std::string& text)
		{
			const std::size_t start = text.find_first_not_of(" \t\r\n");
			return start == std::string::npos ? std::string() : text.substr(start, text.find_first_of("\r\n", start) - start);
		}

		// The location is shown on its own, so the message does not repeat it.
		std::string WithoutLocation(const std::string& line)
		{
			if (const std::size_t paren = line.find(".cs("); paren != std::string::npos)
			{
				if (const std::size_t close = line.find("): ", paren); close != std::string::npos)
				{
					return line.substr(close + 3);
				}
			}
			if (const std::size_t colon = line.find(".cs:"); colon != std::string::npos)
			{
				if (const std::size_t separator = line.find(": ", colon + 4); separator != std::string::npos)
				{
					return line.substr(separator + 2);
				}
			}
			return line;
		}
	} // namespace

	void ParseScriptErrorLocation(const std::string& error, std::string& outPath, int& outLine)
	{
		outPath.clear();
		outLine = 0;

		// The C# toolchain writes "Foo.cs(10,17):"; the older runtime wrote "Foo.cs:10".
		// Only the second was handled, so a build error never offered its Open button.
		if (const auto paren = error.find(".cs("); paren != std::string::npos)
		{
			std::size_t start = paren;
			while (start > 0 && error[start - 1] != '\n' && error[start - 1] != '\r')
			{
				--start;
			}
			start = error.find_first_not_of(" \t", start);
			outPath = error.substr(start, paren + 3 - start);
			int parsed = 0;
			for (std::size_t i = paren + 4; i < error.size() && error[i] >= '0' && error[i] <= '9'; ++i)
			{
				parsed = parsed * 10 + (error[i] - '0');
			}
			outLine = parsed;
			return;
		}

		std::size_t searchPos = 0;
		while (searchPos < error.size())
		{
			const auto extPos = error.find(".cs:", searchPos);
			if (extPos == std::string::npos)
			{
				break;
			}

			std::size_t start = extPos;
			while (start > 0 && error[start - 1] != ' ' && error[start - 1] != '\n' && error[start - 1] != '\r')
			{
				--start;
			}
			outPath = error.substr(start, extPos + 3 - start);

			std::size_t lineStart = extPos + 4;
			if (error.compare(lineStart, 5, "line ") == 0)
			{
				lineStart += 5;
			}

			std::size_t lineEnd = lineStart;
			while (lineEnd < error.size() && (std::isdigit(static_cast<unsigned char>(error[lineEnd])) != 0))
			{
				++lineEnd;
			}

			if (lineEnd > lineStart)
			{
				try
				{
					outLine = std::stoi(error.substr(lineStart, lineEnd - lineStart));
				}
				catch (...)
				{
					outLine = 0;
				}
			}

			if (outLine > 0)
			{
				break;
			}

			outPath.clear();
			searchPos = extPos + 1;
		}
	}

	std::vector<ScriptProblem> ParseScriptProblems(const std::string& report)
	{
		static const std::regex compilerError(R"(error ([A-Z]+\d+): *)");
		std::vector<ScriptProblem> found;
		std::size_t pos = 0;
		while (pos < report.size())
		{
			const std::size_t end = std::min(report.find('\n', pos), report.size());
			std::string line = FirstLine(report.substr(pos, end - pos));
			pos = end + 1;
			std::smatch match;
			if (!std::regex_search(line, match, compilerError))
			{
				continue;
			}
			ScriptProblem problem{.code = match[1].str()};
			// Only what comes before "error" can be the place.
			ParseScriptErrorLocation(line.substr(0, static_cast<std::size_t>(match.position())), problem.file, problem.line);
			problem.message = line.substr(static_cast<std::size_t>(match.position() + match.length()));
			// The toolchain ends each line with the project it was building.
			problem.message.resize(std::min(problem.message.rfind(" ["), problem.message.size()));
			// It also says everything twice: as it goes, and in the summary.
			if (std::ranges::find(found, problem) == found.end())
			{
				found.push_back(std::move(problem));
			}
		}
		if (found.empty())
		{
			ScriptProblem fault{.message = WithoutLocation(FirstLine(report))};
			ParseScriptErrorLocation(report, fault.file, fault.line);
			found.push_back(std::move(fault));
		}
		return found;
	}

	bool ScriptProblems::Add(const std::string& report)
	{
		std::vector<ScriptProblem> parsed = ParseScriptProblems(report);
		const bool build = !parsed.front().code.empty();
		if (build || Broken())
		{
			m_problems.clear();
		}
		bool changed = build;
		for (ScriptProblem& problem: parsed)
		{
			// A script that fails every frame is still one problem.
			if (std::ranges::find(m_problems, problem) == m_problems.end())
			{
				m_problems.push_back(std::move(problem));
				changed = true;
			}
		}
		if (changed)
		{
			m_newestFile = NewestFile(m_problems);
		}
		return changed;
	}

	void ScriptProblems::Replace(std::vector<ScriptProblem> problems)
	{
		m_problems = std::move(problems);
		m_newestFile = NewestFile(m_problems);
	}

	void ScriptProblems::Clear()
	{
		m_problems.clear();
	}

	bool ScriptProblems::Broken() const
	{
		return !m_problems.empty() && !m_problems.front().code.empty();
	}

	int ScriptProblems::CountIn(const std::filesystem::path& file) const
	{
		if (m_problems.empty())
		{
			return 0;
		}
		const std::string key = FileKey(file);
		return static_cast<int>(std::ranges::count_if(m_problems, [&](const ScriptProblem& problem) { return !problem.file.empty() && FileKey(FilePath(problem)) == key; }));
	}

	const ScriptProblem* ScriptProblems::ForType(std::string_view typeName) const
	{
		// shortcut: goes by the file being named after its type, as every template here does; a
		// type in a file of another name shows no mark. Ask the compiler for it if that matters.
		typeName = typeName.substr(typeName.find_last_of('.') + 1);
		for (const ScriptProblem& problem: m_problems)
		{
			if (!problem.file.empty() && FilePath(problem).stem().string() == typeName)
			{
				return &problem;
			}
		}
		return nullptr;
	}

	bool ScriptProblems::EditedSince() const
	{
		return !m_problems.empty() && NewestFile(m_problems) > m_newestFile;
	}
} // namespace aether::editor
