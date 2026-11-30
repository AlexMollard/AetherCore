#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace aether::gpu
{
	enum class FrameSubmissionOutcome : std::uint32_t
	{
		Inactive,
		NotReady,
		Backpressure,
		Rejected,
		Accepted,
		Count
	};

	struct FrameTimingSample
	{
		double rafTimeMs = 0, entryTimeMs = 0, totalMs = 0;
		double simulationMs = 0, extractMs = 0, drawMs = 0, acceptedTimeMs = 0;
		std::uint64_t frameIndex = 0;
		std::uint32_t tickCount = 0, inFlightAtGate = 0, generation = 0;
		bool renderReadyAtGate = false, canDrawAtGate = false;
		FrameSubmissionOutcome outcome = FrameSubmissionOutcome::Inactive;
	};

	// Owner-thread numeric history; reads preserve samples and cumulative counters.
	template<std::size_t Capacity = 8192>
	class FrameTimingHistory
	{
		static_assert(Capacity > 0);

	public:
		static constexpr std::size_t kCapacity = Capacity;
		void Record(const FrameTimingSample& sample)
		{
			m_samples[m_total % Capacity] = sample;
			++m_total;
			++m_counts[static_cast<std::size_t>(sample.outcome)];
		}

		[[nodiscard]] std::size_t Size() const { return m_total < Capacity ? static_cast<std::size_t>(m_total) : Capacity; }
		[[nodiscard]] std::uint64_t Total() const { return m_total; }
		[[nodiscard]] std::uint64_t Overwritten() const { return m_total - Size(); }
		[[nodiscard]] std::uint64_t Count(FrameSubmissionOutcome outcome) const { return m_counts[static_cast<std::size_t>(outcome)]; }
		[[nodiscard]] const FrameTimingSample& At(std::size_t index) const { return m_samples[(m_total - Size() + index) % Capacity]; }

	private:
		std::array<FrameTimingSample, Capacity> m_samples{};
		std::array<std::uint64_t, static_cast<std::size_t>(FrameSubmissionOutcome::Count)> m_counts{};
		std::uint64_t m_total = 0;
	};
} // namespace aether::gpu
