#include "test_framework.h"

#include "SkinPartitionLogic.h"
#include "ToolRegistry.h"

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
	frame.Record(4, e);
	frame.Record(5, e);
	e.submitted = true;
	frame.Record(5, e);
	frame.Record(5, e);
	e.index = 2;
	frame.Record(5, e);
	e.setup++;
	frame.Record(5, e);
	e.pass = dvb::DrawStatsLogic::Pass::kSun;
	e.cascade = 0;
	frame.Record(5, e);
	e.cascade = 1;
	frame.Record(5, e);
	e.geometry++;
	frame.Record(5, e);
	e.skin++;
	frame.Record(5, e);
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
	frame.Record(2, e);
	frame.Record(2, e);
	e.index = e.count;
	frame.Record(2, e);
	auto       request = Parse({ { "action", "read" }, { "id", 2 } });
	const auto result = Reading(frame, request);
	CHECK(result["invalid"] == 1);
	CHECK(result["incomplete"] == true);
	CHECK(result["unattributed"] == 2);
	CHECK(result["rows"][0]["repeated"].is_null());
	CHECK(result["repeated"] == 0);
	CHECK(result["nextOffset"].is_null());
	for (std::size_t i = 0; i < kMaxAttempts; ++i)
		frame.Record(2, Sleeve());
	CHECK(frame.dropped == 2);
	CHECK(frame.attempts.size() == kMaxAttempts);
	request.id = 1;
	bool stale = false;
	try {
		Reading(frame, request);
	} catch (const ToolError& error) {
		stale = error.code == 409;
	}
	CHECK(stale);
}
