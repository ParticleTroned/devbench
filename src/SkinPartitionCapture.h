#pragma once

#ifndef DEVBENCH_PERFORMANCE_PROFILE
#	include "SkinPartitionLogic.h"
#	include <atomic>

namespace dvb::SkinPartitionCapture
{
	struct Scope
	{
		DrawStatsLogic::Pass pass{};
		int                  cascade = -1;
		int                  target = -1;

		bool operator==(const Scope&) const = default;
	};

	/// The calling thread's current shadow or main render target scope.
	Scope CurrentScope();
	/// Check that both the target and Present hooks still delimit a valid capture.
	bool ScopeHooksIntact();

	inline std::atomic<bool>          pending{};
	inline std::atomic<std::uint32_t> recording{};

	/// Start on the main thread after the native draws observer is available.
	json Start();
	/// Read an immutable completed frame or cancel a specific request.
	json Query(const SkinPartitionLogic::Request& a_request);
	/// Invalidate capture if a renderer takes over the draws tool.
	void StandDown();
	/// Begin or complete the requested frame at consecutive Present boundaries.
	void Present(std::uint64_t a_frame);
	/// Associate subsequent partition submissions with one native geometry setup.
	void SetupGeometry(std::uint32_t a_id, RE::BSShader* a_shader, RE::BSRenderPass* a_pass, std::uint8_t a_type);
}
#endif
