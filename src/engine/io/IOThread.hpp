#pragma once

#include <condition_variable>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

#include "IOPriority.hpp"

namespace aether::io
{
	// Dedicated background I/O thread; jobs run highest priority first.
	class IoExecutor final
	{
	public:
		IoExecutor();
		~IoExecutor();

		IoExecutor(const IoExecutor&) = delete;
		IoExecutor& operator=(const IoExecutor&) = delete;

		void Submit(IOPriority priority, std::function<void()> job);

		void Flush();

	private:
		struct Job
		{
			IOPriority priority;
			std::function<void()> work;

			bool operator<(const Job& other) const noexcept
			{
				return static_cast<int>(priority) > static_cast<int>(other.priority);
			}
		};

		void WorkerLoop();

		std::thread m_thread;
		std::mutex m_mutex;
		std::condition_variable m_workCv;
		std::condition_variable m_idleCv;

		std::priority_queue<Job> m_queue;
		std::size_t m_pendingCount = 0;
		bool m_shutdown = false;
	};

} // namespace aether::io
