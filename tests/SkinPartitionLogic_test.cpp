#include "test_framework.h"

#include "SkinPartitionLogic.h"
#include "core/ToolRegistry.h"

#include <algorithm>
#include <limits>

using namespace dvb::SkinPartitionLogic;
using dvb::json;
using dvb::ToolError;

namespace
{
	bool Rejected(const json& a_args)
	{
		try {
			Parse(a_args);
		} catch (const ToolError& error) {
			return error.code == 400;
		}
		return false;
	}

	void Submit(Frame& a_frame, std::uint32_t a_id, const Attempt& a_attempt)
	{
		if (a_frame.Begin(a_id))
			a_frame.Record(a_id, a_attempt);
	}

	Attempt Sleeve()
	{
		Attempt e{};
		e.geometry = 100;
		e.skin = 200;
		e.index = 1;
		e.count = 3;
		e.triangles = 901;
		e.bones = 35;
		e.setup = 7;
		e.technique = 42;
		std::ranges::copy(std::string_view("ArmorSleeves"), e.name.begin());
		return e;
	}
}

TEST_CASE("skin partitions: reject ambiguous or unsafe inputs before installing an observer")
{
	CHECK(Parse({ { "action", "start" } }).action == Action::kStart);
	CHECK(Parse({ { "action", "cancel" }, { "id", 1 } }).action == Action::kCancel);
	CHECK(Rejected(nullptr));
	CHECK(Rejected({ { "action", "reset" } }));
	CHECK(Rejected({ { "action", "start" }, { "id", 1 } }));
	CHECK(Rejected({ { "action", "cancel" } }));
	CHECK(Rejected({ { "action", "read" }, { "id", 0 } }));
	CHECK(Rejected({ { "action", "read" }, { "id", -1 } }));
	CHECK(Rejected({ { "action", "read" }, { "id", std::numeric_limits<std::uint64_t>::max() } }));
	CHECK(Rejected({ { "action", "read" }, { "id", 2 }, { "filter", std::string(129, 'a') } }));
	CHECK(Rejected({ { "action", "read" }, { "id", 2 }, { "limit", 1.5 } }));
	CHECK(Rejected({ { "action", "read" }, { "id", 2 }, { "limit", 257 } }));
	CHECK(Rejected({ { "action", "read" }, { "id", 2 }, { "offset", -1 } }));
	CHECK(Rejected({ { "action", "read" }, { "id", 2 }, { "other", true } }));
}

TEST_CASE("skin partitions: only successful submissions in the same setup and scope can repeat")
{
	Frame frame(5);
	frame.number = 91;
	auto e = Sleeve();
	Submit(frame, 4, e);
	Submit(frame, 5, e);
	e.submitted = true;
	Submit(frame, 5, e);
	Submit(frame, 5, e);
	e.index = 2;
	Submit(frame, 5, e);
	e.setup++;
	Submit(frame, 5, e);
	e.pass = dvb::DrawStatsLogic::Pass::kSun;
	e.cascade = 0;
	Submit(frame, 5, e);
	e.cascade = 1;
	Submit(frame, 5, e);
	e.geometry++;
	Submit(frame, 5, e);
	e.skin++;
	Submit(frame, 5, e);
	auto       request = Parse({ { "action", "read" }, { "id", 5 }, { "filter", "sLEEve" }, { "limit", 2 } });
	const auto first = Reading(frame, request);
	CHECK(first["attempted"] == 9);
	CHECK(first["submitted"] == 8);
	CHECK(first["skipped"] == 1);
	CHECK(first["repeated"] == 1);
	CHECK(first["frame"] == 91);
	CHECK(first["incomplete"] == false);
	CHECK(first["rows"].size() == 2);
	CHECK(first["rows"][1]["repeated"] == false);
	CHECK(first["rows"][1]["runtimePartitions"] == 3);
	CHECK(first["rows"][1]["partition"] == 1);
	CHECK(first["rows"][1]["technique"] == 42);
	CHECK(first["nextOffset"] == 2);
	request.offset = 2;
	const auto next = Reading(frame, request);
	CHECK(next["rows"][0]["repeated"] == true);
	CHECK(next["rows"][0]["mesh"] == first["rows"][0]["mesh"]);
	CHECK(next["rows"][1]["repeated"] == false);
	request.offset = 7;
	const auto last = Reading(frame, request);
	CHECK(last["rows"][0]["mesh"] != last["rows"][1]["mesh"]);
	request.offset = 0;
	request.filter = "absent";
	CHECK(Reading(frame, request)["rows"].empty());
}

TEST_CASE("skin partitions: stale, invalid, unscoped and overflowed data cannot prove duplicates")
{
	Frame frame(2);
	auto  e = Sleeve();
	e.submitted = true;
	e.setup = 0;
	Submit(frame, 2, e);
	Submit(frame, 2, e);
	e.index = e.count;
	Submit(frame, 2, e);
	auto request = Parse({ { "action", "read" }, { "id", 2 } });
	for (std::size_t i = 0; i < kMaxAttempts; ++i)
		Submit(frame, 2, Sleeve());
	const auto result = Reading(frame, request);
	CHECK(result["invalid"] == 1);
	CHECK(result["incomplete"] == true);
	CHECK(result["unattributed"] == 2);
	CHECK(result["rows"][0]["repeated"].is_null());
	CHECK(result["repeated"] == 0);
	CHECK(result["nextOffset"] == kPageSize);
	CHECK(frame.dropped == 3);
	CHECK(frame.attempts.size() == kMaxAttempts - 1);
	request.id = 1;
	bool stale = false;
	try {
		Reading(frame, request);
	} catch (const ToolError& error) {
		stale = error.code == 409;
	}
	CHECK(stale);
}

TEST_CASE("skin partitions: Present cannot publish a draw still inside the native call")
{
	Frame frame(7);
	CHECK(!frame.Begin(6));
	CHECK(frame.Begin(7));
	frame.Record(6, Sleeve());
	const auto reading = Reading(frame, Parse({ { "action", "read" }, { "id", 7 } }));
	CHECK(reading["incomplete"] == true);
	CHECK(reading["dropped"] == 1);
	CHECK(reading["rows"].empty());

	Frame next(8);
	CHECK(next.Begin(8));
	next.Record(7, Sleeve());
	CHECK(next.inFlight == 1);
	next.Record(8, Sleeve());
	CHECK(next.attempts.size() == 1);
	CHECK(next.inFlight == 0);
}

TEST_CASE("skin partitions: pagination and filters share one index without merging render targets")
{
	Frame frame(3);
	auto  event = Sleeve();
	event.submitted = true;
	Submit(frame, 3, event);
	++event.target;
	Submit(frame, 3, event);
	Submit(frame, 3, event);
	const auto* index = frame.Results().data();
	const auto  result = Reading(frame, Parse({ { "action", "read" }, { "id", 3 }, { "offset", 1 }, { "filter", "sleeve" } }));
	CHECK(result["repeated"] == 1);
	CHECK(result["rows"][0]["repeated"] == false);
	CHECK(result["rows"][1]["repeated"] == true);
	CHECK(frame.Results().data() == index);
}
