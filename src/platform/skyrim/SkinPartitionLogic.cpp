#include "SkinPartitionLogic.h"

#include "core/GameText.h"
#include "core/InspectLogic.h"
#include "core/ToolRegistry.h"

#include <format>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace dvb::SkinPartitionLogic
{
	Request Parse(const json& a_args)
	{
		if (!a_args.is_object() || !a_args.contains("action") || !a_args.at("action").is_string())
			throw ToolError(400, "skinPartitions requires an action");
		Request     result;
		const auto& action = a_args.at("action");
		if (action == "start")
			result.action = Action::kStart;
		else if (action == "read")
			result.action = Action::kRead;
		else if (action == "cancel")
			result.action = Action::kCancel;
		else
			throw ToolError(400, "skinPartitions.action must be start, read or cancel");

		for (const auto& [key, value] : a_args.items()) {
			if (key == "action")
				continue;
			if (key == "id" && result.action != Action::kStart) {
				if (!value.is_number_integer() || value < 1 || value > std::numeric_limits<std::uint32_t>::max())
					throw ToolError(400, "skinPartitions.id must be a positive 32-bit integer");
				result.id = value.get<std::uint32_t>();
			} else if (key == "filter" && result.action == Action::kRead) {
				if (!value.is_string() || value.get_ref<const std::string&>().size() > kMaxName)
					throw ToolError(400, "skinPartitions.filter must be a string of at most 128 bytes");
				result.filter = value.get<std::string>();
			} else if (key == "offset" && result.action == Action::kRead) {
				if (!value.is_number_integer() || value < 0 || value > kMaxAttempts)
					throw ToolError(400, "skinPartitions.offset must be an integer from 0 to 8192");
				result.offset = value.get<std::size_t>();
			} else if (key == "limit" && result.action == Action::kRead) {
				if (!value.is_number_integer() || value < 1 || value > kMaxPage)
					throw ToolError(400, "skinPartitions.limit must be an integer from 1 to 256");
				result.limit = value.get<std::size_t>();
			} else
				throw ToolError(400, std::format("Unexpected skinPartitions argument '{}'", key));
		}
		if (result.action != Action::kStart && !result.id)
			throw ToolError(400, "skinPartitions.read and cancel require the id returned by start");
		return result;
	}

	bool Frame::Begin(std::uint32_t a_id) noexcept
	{
		if (a_id != id)
			return false;
		if (attempts.size() + inFlight + invalid >= kMaxAttempts) {
			++dropped;
			return false;
		}
		++inFlight;
		return true;
	}

	void Frame::Record(std::uint32_t a_id, const Attempt& a_event) noexcept
	{
		if (a_id != id || !inFlight)
			return;
		--inFlight;
		if (!a_event.geometry || !a_event.skin || a_event.index >= a_event.count) {
			++invalid;
			return;
		}
		attempts.push_back(a_event);
	}

	const std::vector<Frame::Result>& Frame::Results() const
	{
		std::call_once(indexed, [this] {
			using Key = std::tuple<std::uint32_t, std::size_t, std::uint32_t, DrawStatsLogic::Pass, int, int>;
			std::set<Key>                                                    submitted;
			std::map<std::pair<std::uintptr_t, std::uintptr_t>, std::size_t> meshes;
			std::vector<Result>                                              rows;
			rows.reserve(attempts.size());
			for (const auto& e : attempts) {
				const auto mesh = meshes.try_emplace(std::pair{ e.geometry, e.skin }, meshes.size() + 1).first->second;
				const bool repeat = e.submitted && e.setup && !submitted.emplace(e.setup, mesh, e.index, e.pass, e.cascade, e.target).second;
				rows.push_back({ mesh, FromGame(e.name.data()), repeat });
			}
			results = std::move(rows);
		});
		return results;
	}

	json Reading(const Frame& a_frame, const Request& a_request)
	{
		if (a_request.id != a_frame.id)
			throw ToolError(409, "Skin partition capture id changed");

		const auto& results = a_frame.Results();
		std::size_t matches = 0, successes = 0, repeats = 0, unattributed = 0;
		json        rows = json::array();
		for (std::size_t i = 0; i < results.size(); ++i) {
			const auto& [mesh, name, repeat] = results[i];
			if (!InspectLogic::NameMatches(name, a_request.filter))
				continue;
			const auto& e = a_frame.attempts[i];
			successes += e.submitted;
			repeats += repeat;
			unattributed += !e.setup;
			if (matches++ < a_request.offset || rows.size() >= a_request.limit)
				continue;
			rows.push_back({ { "mesh", mesh }, { "shape", name }, { "nameTruncated", e.nameTruncated },
				{ "pass", DrawStatsLogic::PassName(e.pass) }, { "cascade", e.cascade }, { "target", e.target },
				{ "setup", e.setup ? json(e.setup) : json(nullptr) },
				{ "shader", e.setup && e.shader < DrawStatsLogic::kShaderCount ? json(DrawStatsLogic::kShaderNames[e.shader]) : json(nullptr) },
				{ "technique", e.setup ? json(e.technique) : json(nullptr) },
				{ "partition", e.index }, { "runtimePartitions", e.count },
				{ "triangles", e.triangles }, { "bones", e.bones },
				{ "submitted", e.submitted }, { "repeated", e.setup ? json(repeat) : json(nullptr) } });
		}
		// Native calls still in flight at Present cannot safely contribute results.
		const auto dropped = a_frame.dropped + a_frame.inFlight;
		const auto next = a_request.offset + rows.size();
		return {
			{ "id", a_frame.id }, { "state", "complete" }, { "frame", a_frame.number },
			{ "attempted", matches }, { "submitted", successes }, { "skipped", matches - successes },
			{ "repeated", repeats }, { "unattributed", unattributed },
			{ "dropped", dropped }, { "invalid", a_frame.invalid },
			{ "incomplete", dropped != 0 || a_frame.invalid != 0 || unattributed != 0 },
			{ "filter", a_request.filter }, { "offset", a_request.offset },
			{ "nextOffset", next < matches ? json(next) : json(nullptr) }, { "rows", std::move(rows) }
		};
	}
}
