#pragma once

#include <cstddef>

#if !defined(AETHERCORE_WEB_RUNTIME)
#	include <algorithm>
#	include <atomic>
#	include <exception>
#	include <mutex>
#	include <system_error>
#	include <thread>
#	include <vector>
#endif

namespace aether::utils
{
	// Calls fn(0) .. fn(count - 1), in any order, on this thread and short-lived others, and returns
	// when all are done. An exception stops the calls not yet started and is thrown here. Starts
	// threads each time: for loading, not for frame work. Web games have one thread and no
	// exceptions: a plain loop there.
	template<typename Fn>
	void ParallelFor(std::size_t count, const Fn& fn)
	{
#if defined(AETHERCORE_WEB_RUNTIME)
		for (std::size_t i = 0; i < count; ++i)
		{
			fn(i);
		}
#else
		std::atomic<std::size_t> next = 0;
		std::exception_ptr failure;
		std::mutex failureMutex;
		const auto work = [&]
		{
			for (std::size_t i = next++; i < count; i = next++)
			{
				try
				{
					fn(i);
				}
				catch (...)
				{
					next = count;
					const std::scoped_lock lock(failureMutex);
					failure = std::current_exception();
				}
			}
		};
		{
			constexpr std::size_t kMaxThreads = 16;
			const std::size_t threads = std::min({count, kMaxThreads, static_cast<std::size_t>(std::max(1u, std::thread::hardware_concurrency()))});
			std::vector<std::jthread> helpers;
			helpers.reserve(threads);
			try
			{
				while (helpers.size() + 1 < threads)
				{
					helpers.emplace_back(work);
				}
			}
			catch (const std::system_error&)
			{
				// Out of threads: the ones that started, and this one, do the work.
			}
			work();
		}
		if (failure)
		{
			std::rethrow_exception(failure);
		}
#endif
	}
} // namespace aether::utils
