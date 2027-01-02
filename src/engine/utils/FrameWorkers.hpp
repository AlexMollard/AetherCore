#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace aether::utils
{
	// ParallelFor for work that repeats every frame: its threads start with the first Run and then wait
	// for the next one. Run is for one caller at a time and must not be called from inside itself.
	class FrameWorkers
	{
	public:
		FrameWorkers() = default;
		FrameWorkers(const FrameWorkers&) = delete;
		FrameWorkers& operator=(const FrameWorkers&) = delete;

		~FrameWorkers()
		{
			{
				const std::scoped_lock lock(m_mutex);
				m_stop = true;
			}
			m_wake.notify_all();
		}

		// Calls fn(0) .. fn(count - 1), in any order, and returns when all are done. An exception stops
		// the calls not yet started and is thrown here.
		void Run(std::size_t count, const std::function<void(std::size_t)>& fn)
		{
			if (count > 1)
			{
				Start();
			}
			{
				const std::scoped_lock lock(m_mutex);
				m_fn = &fn;
				m_count = count;
				m_next = 0;
				m_busy = count > 1 ? m_threads.size() : 0;
				m_round += m_busy != 0 ? 1 : 0;
			}
			m_wake.notify_all();
			Work();
			std::unique_lock lock(m_mutex);
			m_done.wait(lock, [this] { return m_busy == 0; });
			if (m_failure)
			{
				std::rethrow_exception(std::exchange(m_failure, nullptr));
			}
		}

	private:
		void Start()
		{
			if (m_started)
			{
				return;
			}
			m_started = true;
			constexpr std::size_t kMaxThreads = 8; // with the caller's; the rest of the machine has a frame to make too
			const std::size_t threads = std::min(kMaxThreads, static_cast<std::size_t>(std::max(1u, std::thread::hardware_concurrency())));
			m_threads.reserve(threads);
			try
			{
				while (m_threads.size() + 1 < threads)
				{
					m_threads.emplace_back([this] { Loop(); });
				}
			}
			catch (const std::system_error&)
			{
				// Out of threads: the ones that started, and the caller's, do the work.
			}
		}

		void Loop()
		{
			std::uint64_t round = 0;
			std::unique_lock lock(m_mutex);
			while (true)
			{
				m_wake.wait(lock, [&] { return m_stop || m_round != round; });
				if (m_stop)
				{
					return;
				}
				round = m_round;
				lock.unlock();
				Work();
				lock.lock();
				if (--m_busy == 0)
				{
					m_done.notify_one();
				}
			}
		}

		void Work()
		{
			for (std::size_t i = m_next++; i < m_count; i = m_next++)
			{
				try
				{
					(*m_fn)(i);
				}
				catch (...)
				{
					m_next = m_count;
					const std::scoped_lock lock(m_mutex);
					m_failure = std::current_exception();
				}
			}
		}

		std::mutex m_mutex;
		std::condition_variable m_wake;
		std::condition_variable m_done;
		const std::function<void(std::size_t)>* m_fn = nullptr;
		std::size_t m_count = 0;
		std::atomic<std::size_t> m_next = 0;
		std::size_t m_busy = 0;
		std::uint64_t m_round = 0;
		std::exception_ptr m_failure;
		bool m_started = false;
		bool m_stop = false;
		std::vector<std::jthread> m_threads; // last: they use everything above
	};
} // namespace aether::utils
