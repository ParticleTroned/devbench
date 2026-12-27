#pragma once

#include "core/DrawStatsLogic.h"

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace dvb::SkinPartitionLogic
{
	inline constexpr std::size_t kMaxAttempts = 8192;
	inline constexpr std::size_t kMaxName = 128;
	inline constexpr std::size_t kPageSize = 100;
	inline constexpr std::size_t kMaxPage = 256;

	enum class Action
	{
		kStart,
		kRead,
		kCancel
	};

	struct Request
	{
		Action        action{};
		std::uint32_t id{};
		std::size_t   offset{};
		std::size_t   limit = kPageSize;
		std::string   filter;
	};

	/// Validate inspect's nested skinPartitions arguments before any hooks are touched.
	Request Parse(const json& a_args);

	/// Numeric identities are compared within one frame only. No engine object survives a callback.
	struct Attempt
	{
		std::uintptr_t                 geometry{};
		std::uintptr_t                 skin{};
		std::uint32_t                  setup{};
		std::uint32_t                  technique{};
		std::uint32_t                  index{};
		std::uint32_t                  count{};
		std::uint16_t                  triangles{};
		std::uint16_t                  bones{};
		std::uint8_t                   shader{};
		DrawStatsLogic::Pass           pass{};
		int                            cascade = -1;
		int                            target = -1;
		bool                           submitted{};
		bool                           nameTruncated{};
		std::array<char, kMaxName + 1> name{};
	};

	/// Stores a single Present interval. Reserve all event storage before arming.
	struct Frame
	{
		explicit Frame(std::uint32_t a_id) : id(a_id) { attempts.reserve(kMaxAttempts); }
		std::uint32_t        id;
		std::uint64_t        number{};
		std::uint64_t        dropped{};
		std::uint64_t        invalid{};
		std::size_t          inFlight{};
		std::vector<Attempt> attempts;

		/// Reserve capacity before collecting any draw metadata. Caller serializes writers.
		bool Begin(std::uint32_t a_id) noexcept;
		/// Discard callbacks from previous captures, even after rapid cancellation and rearming.
		void Record(std::uint32_t a_id, const Attempt& a_event) noexcept;

		struct Result
		{
			std::size_t mesh;
			std::string name;
			bool        repeated;
		};

		/// Build the index once on the first reader, after the frame is sealed.
		const std::vector<Result>& Results() const;

	private:
		mutable std::once_flag      indexed;
		mutable std::vector<Result> results;
	};

	/// Fold submissions before paging so a repeat remains visible across page boundaries.
	json Reading(const Frame& a_frame, const Request& a_request);
}
