#pragma once

#include "core/Log.h"
#include <Windows.h>
#include <atomic>
#include <cstddef>
#include <span>

namespace dvb::VRHookChain
{
	// IVRCompositor_022. Submit belongs to the renderer.
	inline constexpr std::size_t WaitGetPoses = 2;
	inline constexpr std::size_t GetLastPoses = 3;

	struct Slot
	{
		const char* name;
		void**      address;
		void*       previous;
		void*       replacement;
	};

	// All pass-through targets must be ready before the first slot becomes visible.
	template <class Fn>
	Slot PrepareSlot(void* object, std::size_t index, const char* name, Fn hook, Fn& original)
	{
		auto** table = *static_cast<void***>(object);
		auto** address = table ? &table[index] : nullptr;
		void*  previous = address ? std::atomic_ref<void*>(*address).load(std::memory_order_acquire) : nullptr;
		original = reinterpret_cast<Fn>(previous);
		return { name, address, previous, reinterpret_cast<void*>(hook) };
	}

	/** Never displace a newer owner, including during rollback. */
	inline bool Exchange(const Slot& slot, bool install)
	{
		void* expected = install ? slot.previous : slot.replacement;
		void* desired = install ? slot.replacement : slot.previous;
		DWORD protection = 0;
		if (!VirtualProtect(slot.address, sizeof(void*), PAGE_READWRITE, &protection)) {
			dlog::error("devbench: cannot write OpenVR {} slot (error {})", slot.name, GetLastError());
			return false;
		}
		const auto previous = InterlockedCompareExchangePointer(slot.address, desired, expected);
		DWORD      ignored = 0;
		if (!VirtualProtect(slot.address, sizeof(void*), protection, &ignored)) {
			const auto error = GetLastError();
			if (install && previous == expected)
				InterlockedCompareExchangePointer(slot.address, expected, desired);
			const bool restored = VirtualProtect(slot.address, sizeof(void*), protection, &ignored) != FALSE;
			dlog::error("devbench: failed to restore OpenVR {} protection (error {}, retry restored={})", slot.name, error, restored);
			return false;
		}
		if (previous != expected) {
			dlog::warn("devbench: OpenVR {} changed during {}, retaining its new owner", slot.name, install ? "installation" : "rollback");
			return false;
		}
		return true;
	}

	/** Publish the set once. A failed installation may still be in another plugin's call chain. */
	inline bool Install(std::span<const Slot> slots)
	{
		for (const auto& slot : slots) {
			if (!slot.address || !slot.previous || !slot.replacement || slot.previous == slot.replacement) {
				dlog::error("devbench: invalid or recursive OpenVR {} hook", slot.name);
				return false;
			}
		}
		for (std::size_t i = 0; i < slots.size(); ++i) {
			if (!Exchange(slots[i], true)) {
				while (i > 0)
					Exchange(slots[--i], false);
				return false;
			}
		}
		return true;
	}
}
