#include "core/VRHookChain.h"
#include "test_framework.h"
#include <array>
#include <memory>
#include <new>
#include <stdexcept>

namespace
{
	using namespace dvb::VRHookChain;

	struct FreePage
	{
		void operator()(void* page) const { VirtualFree(page, 0, MEM_RELEASE); }
	};

	// A private data page models the runtime table without touching OpenVR.
	struct Table
	{
		std::unique_ptr<void, FreePage> page{ VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) };
		void**                          entries = static_cast<void**>(page.get());
		int                             previous = 1;
		int                             ours = 2;
		int                             other = 3;

		Table()
		{
			if (!entries)
				throw std::bad_alloc();
			entries[2] = entries[3] = entries[5] = &previous;
			DWORD old = 0;
			if (!VirtualProtect(entries, 4096, PAGE_READONLY, &old))
				throw std::runtime_error("Cannot protect test table");
		}

		void CheckReadOnly() const
		{
			MEMORY_BASIC_INFORMATION info{};
			CHECK(VirtualQuery(entries, &info, sizeof(info)) == sizeof(info));
			CHECK(info.Protect == PAGE_READONLY);
		}
	};
}

TEST_CASE("OpenVR pose hooks keep the previous owner and leave Submit and page protection intact")
{
	Table            table;
	int*             wait = nullptr;
	int*             last = nullptr;
	const std::array slots{
		PrepareSlot(&table.entries, WaitGetPoses, "WaitGetPoses", &table.ours, wait),
		PrepareSlot(&table.entries, GetLastPoses, "GetLastPoses", &table.ours, last)
	};
	CHECK(Install(slots));
	CHECK(wait == &table.previous);
	CHECK(last == &table.previous);
	CHECK(table.entries[2] == &table.ours);
	CHECK(table.entries[3] == &table.ours);
	CHECK(table.entries[5] == &table.previous);
	table.CheckReadOnly();
}

TEST_CASE("OpenVR installation rolls back earlier slots when another owner wins")
{
	Table            table;
	const std::array slots{
		Slot{ "WaitGetPoses", &table.entries[2], &table.previous, &table.ours },
		Slot{ "GetLastPoses", &table.entries[3], &table.other, &table.ours }
	};
	CHECK(!Install(slots));
	CHECK(table.entries[2] == &table.previous);
	CHECK(table.entries[3] == &table.previous);
	CHECK(!Exchange(slots[1], false));
	CHECK(table.entries[3] == &table.previous);
	table.CheckReadOnly();
}

TEST_CASE("OpenVR installation rejects null and recursive entries before publishing")
{
	Table      table;
	std::array slots{
		Slot{ "WaitGetPoses", &table.entries[2], &table.previous, &table.ours },
		Slot{ "GetLastPoses", &table.entries[3], nullptr, &table.ours }
	};
	CHECK(!Install(slots));
	slots[1].previous = &table.ours;
	CHECK(!Install(slots));
	CHECK(table.entries[2] == &table.previous);
	CHECK(table.entries[3] == &table.previous);
	table.CheckReadOnly();
}
