#include "SkinPartitionCapture.h"

#ifndef DEVBENCH_PERFORMANCE_PROFILE
#	include "core/ToolRegistry.h"

#	include <algorithm>
#	include <atomic>
#	include <cstring>
#	include <memory>
#	include <mutex>

namespace dvb::SkinPartitionCapture
{
	namespace
	{
		using namespace SkinPartitionLogic;

		// CommonLib's pinned headers call this Unk_25. Only the two leading pointers are needed.
		struct DrawContext
		{
			RE::NiBoneMatrixSetterI* setter;
			RE::BSGeometry*          geometry;
		};
		using Draw = bool (*)(RE::NiSkinPartition*, DrawContext*, std::uint32_t);
		std::atomic<Draw> g_original{};
		void**            g_slot = nullptr;

		struct Setup
		{
			std::uint32_t  capture{};
			std::uint32_t  serial{};
			std::uintptr_t geometry{};
			std::uintptr_t setter{};
			std::uint32_t  technique{};
			std::uint8_t   shader{};
			Scope          scope{};
		};
		thread_local Setup         t_setup;
		std::atomic<std::uint32_t> g_nextSetup{};

		// A completed frame is immutable. No lock is held through a native draw or JSON conversion.
		std::mutex             g_mutex;
		std::uint32_t          g_nextId{};
		std::shared_ptr<Frame> g_frame;
		const char*            g_failure = nullptr;
		bool                   g_stoodDown = false;

		bool DrawPartition(RE::NiSkinPartition* a_skin, DrawContext* a_context, std::uint32_t a_index)
		{
			const auto id = recording.load(std::memory_order_acquire);
			const auto draw = g_original.load(std::memory_order_acquire);
			if (!id)
				return draw(a_skin, a_context, a_index);

			bool observe;
			{
				std::scoped_lock lock{ g_mutex };
				observe = recording.load(std::memory_order_relaxed) == id && g_frame->Begin(id);
			}
			if (!observe)
				return draw(a_skin, a_context, a_index);

			Attempt     event{};
			const auto* geometry = a_context ? a_context->geometry : nullptr;
			if (geometry && a_skin && a_index < a_skin->numPartitions && a_index < a_skin->partitions.size()) {
				const auto& part = a_skin->partitions[a_index];
				event.geometry = reinterpret_cast<std::uintptr_t>(geometry);
				event.skin = reinterpret_cast<std::uintptr_t>(a_skin);
				event.count = a_skin->numPartitions;
				event.index = a_index;
				event.triangles = part.triangles;
				event.bones = part.numBones;
				const auto name = std::string_view(geometry->name);
				event.nameTruncated = name.size() > kMaxName;
				if (!name.empty())
					std::memcpy(event.name.data(), name.data(), std::min(name.size(), kMaxName));
				const auto scope = CurrentScope();
				event.pass = scope.pass;
				event.cascade = scope.cascade;
				event.target = scope.target;
				if (t_setup.capture == id && t_setup.geometry == event.geometry &&
					t_setup.setter == reinterpret_cast<std::uintptr_t>(a_context->setter) && t_setup.scope == scope) {
					event.setup = t_setup.serial;
					event.technique = t_setup.technique;
					event.shader = t_setup.shader;
				}
			}

			event.submitted = draw(a_skin, a_context, a_index);
			std::scoped_lock lock{ g_mutex };
			if (recording.load(std::memory_order_relaxed) == id)
				g_frame->Record(id, event);
			return event.submitted;
		}

		// Never remove another plugin's replacement, even if it chained to our thunk.
		bool Exchange(void* a_expected, void* a_next)
		{
			DWORD old{};
			if (!VirtualProtect(g_slot, sizeof(void*), PAGE_READWRITE, &old))
				return false;
			const auto was = InterlockedCompareExchangePointer(g_slot, a_next, a_expected);
			DWORD      ignored{};
			if (!VirtualProtect(g_slot, sizeof(void*), old, &ignored)) {
				// Roll back failed installation only. A successful removal must stay removed.
				if (was == a_expected && a_next == reinterpret_cast<void*>(&DrawPartition))
					InterlockedCompareExchangePointer(g_slot, a_expected, a_next);
				logs::error("devbench: failed to restore skin partition vtable protection");
				return false;
			}
			return was == a_expected;
		}

		bool Owned()
		{
			return g_slot && *g_slot == reinterpret_cast<void*>(&DrawPartition);
		}

		void Install()
		{
			// Slot 0x25 resolves SE ID 69758 through the runtime's own NiSkinPartition vtable.
			REL::Relocation<std::uintptr_t> vt{ RE::VTABLE_NiSkinPartition[0] };
			g_slot = reinterpret_cast<void**>(vt.address()) + 0x25;
			const auto  target = reinterpret_cast<std::uintptr_t>(*g_slot);
			const auto& module = REL::Module::get();
			const auto  code = module.segment(REL::Segment::textx);
			if (target - code.address() >= code.size() ||
				(REL::Module::IsVR() && target != module.base() + 0xCC32C0))
				throw ToolError(409, "DrawPartition is redirected or unsupported");
			const auto previous = g_original.load(std::memory_order_relaxed);
			if (previous && previous != reinterpret_cast<Draw>(target))
				throw ToolError(409, "DrawPartition changed since the previous capture");
			g_original.store(reinterpret_cast<Draw>(target), std::memory_order_release);
			if (!Exchange(reinterpret_cast<void*>(target), reinterpret_cast<void*>(&DrawPartition)))
				throw ToolError(409, "Could not acquire the DrawPartition slot");
		}

		void Finish(const char* a_failure)
		{
			recording.store(0, std::memory_order_release);
			pending.store(false, std::memory_order_release);
			g_failure = a_failure;
			if (!Owned() || !Exchange(reinterpret_cast<void*>(&DrawPartition), reinterpret_cast<void*>(g_original.load())))
				g_failure = "DrawPartition was replaced or could not be restored";
		}

		// A replaced Present may never call us again. Readers also check for loss of ownership.
		bool Active()
		{
			if (!pending.load())
				return false;
			if (Owned() && ScopeHooksIntact())
				return true;
			Finish("A draw hook was replaced during capture");
			return false;
		}
	}

	void SetupGeometry(std::uint32_t a_id, RE::BSShader* a_shader, RE::BSRenderPass* a_pass, std::uint8_t a_type)
	{
		t_setup = {};
		if (!a_pass || !a_pass->geometry || !a_shader)
			return;
		t_setup = { a_id, g_nextSetup.fetch_add(1, std::memory_order_relaxed) + 1,
			reinterpret_cast<std::uintptr_t>(a_pass->geometry),
			reinterpret_cast<std::uintptr_t>(static_cast<RE::NiBoneMatrixSetterI*>(a_shader)), a_pass->passEnum, a_type, CurrentScope() };
	}

	json Start()
	{
		std::scoped_lock lock{ g_mutex };
		if (g_stoodDown)
			throw ToolError(409, "A renderer provides draws");
		if (Active())
			throw ToolError(409, "Skin partition capture already active", { { "id", g_frame->id } });
		if (g_nextId == UINT32_MAX)
			throw ToolError(409, "Skin partition capture ids exhausted");
		auto frame = std::make_shared<Frame>(++g_nextId);
		json response{ { "state", "armed" }, { "id", frame->id } };
		Install();
		g_failure = nullptr;
		g_frame = std::move(frame);
		pending.store(true, std::memory_order_release);
		return response;
	}

	void Present(std::uint64_t a_frame)
	{
		std::scoped_lock lock{ g_mutex };
		if (!Active())
			return;
		if (recording.load()) {
			Finish(nullptr);
			return;
		}
		g_frame->number = a_frame;
		g_nextSetup.store(0, std::memory_order_relaxed);
		recording.store(g_frame->id, std::memory_order_release);
	}

	void StandDown()
	{
		std::scoped_lock lock{ g_mutex };
		g_stoodDown = true;
		if (pending.load())
			Finish("A renderer took over draws during capture");
	}

	json Query(const Request& a_request)
	{
		std::shared_ptr<const Frame> frame;
		{
			std::scoped_lock lock{ g_mutex };
			if (!g_frame || g_frame->id != a_request.id)
				throw ToolError(409, "Unknown or stale skin partition capture id");
			if (Active()) {
				if (a_request.action == Action::kRead)
					return { { "id", a_request.id }, { "state", recording.load() ? "capturing" : "armed" } };
				Finish(nullptr);
			}
			if (g_failure)
				throw ToolError(409, g_failure);
			if (a_request.action == Action::kCancel) {
				g_frame.reset();
				return { { "id", a_request.id }, { "state", "cancelled" } };
			}
			frame = g_frame;
		}
		return Reading(*frame, a_request);
	}
}
#endif
