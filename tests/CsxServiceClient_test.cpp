#include "CsxServiceClient.h"
#include "CsxServiceSchemas.h"
#include "test_framework.h"

namespace
{
	using namespace CSX;
	using namespace dvb::CsxServiceClient;
	using dvb::json;

	struct PerformanceService
	{
		PerformanceAPI::Interface001     api;
		ServiceAPI::Registry001          registry;
		ServiceAPI::ServiceDescriptor001 descriptor;
		mutable json                     received;

		PerformanceService(std::uint32_t minor, std::uint32_t schema)
		{
			descriptor.name = PerformanceAPI::ServiceName;
			descriptor.major = api.major;
			descriptor.minor = api.minor = minor;
			descriptor.schemaRevision = api.schemaRevision = schema;
			descriptor.capabilities = ServiceAPI::kCapabilityInspection;
			api.context = registry.context = this;
			registry.QueryService = [](const void* ctx, const ServiceAPI::ServiceQuery001* query, const void** out, ServiceAPI::ServiceDescriptor001* descriptor) {
				const auto& service = *static_cast<const PerformanceService*>(ctx);
				if (query->name != std::string_view(PerformanceAPI::ServiceName) || query->major != 1 ||
					query->minimumMinor != 0 || query->maximumMinor != 1 || query->requiredCapabilities != ServiceAPI::kCapabilityInspection)
					return ServiceAPI::Status::kInvalidArgument;
				*out = &service.api;
				*descriptor = service.descriptor;
				return ServiceAPI::Status::kSuccess;
			};
			api.Dispatch = [](const void* ctx, const PerformanceAPI::Request001* request, PerformanceAPI::Response001* response) {
				static_cast<const PerformanceService*>(ctx)->received = json::parse(request->jsonUtf8, request->jsonUtf8 + request->jsonBytes);
				response->jsonUtf8 = "{}";
				response->jsonBytes = 2;
				return response->status = PerformanceAPI::Status::kSuccess;
			};
		}
	};
}

TEST_CASE("production CSX accepts 1.0 and 1.1 and forwards the DLSS sweep unchanged")
{
	const json sweep{ { "contractMajor", 1 }, { "clientId", "test" }, { "commandId", "sweep" },
		{ "action", "start_upscaling_sweep" }, { "matrix", "nvidia" }, { "dlssPreset", "K" } };
	dvb::PerformanceToolPolicy::Validate(dvb::PerformanceSchema(), sweep);
	for (const auto minor : { 0u, 1u }) {
		PerformanceService service(minor, minor + 1);
		const auto&        api = ProductionApi(service.registry);
		CHECK(IsPerformanceMutation(api, "start_upscaling_sweep"));
		Forward<PerformanceAPI::Request001, PerformanceAPI::Response001>(api, sweep, PerformanceAPI::MaximumRequestBytes);
		CHECK(service.received == sweep);
	}
}

TEST_CASE("hardware status is a fresh read on 1.1 and fails before dispatch on 1.0")
{
	const json status{ { "contractMajor", 1 }, { "clientId", "test" }, { "commandId", "read" }, { "action", "hardware_status" } };
	dvb::PerformanceToolPolicy::Validate(dvb::PerformanceSchema(), status);
	PerformanceService previous(0, 1);
	PerformanceService current(1, 2);
	CHECK_THROWS_AS(IsPerformanceMutation(ProductionApi(previous.registry), "hardware_status"), dvb::ToolError);
	CHECK(previous.received.is_null());
	for (const auto* action : { "status", "results_status", "hardware_status" })
		CHECK(!IsPerformanceMutation(ProductionApi(current.registry), action));
}

TEST_CASE("production CSX rejects untested revisions, inconsistent descriptors and diagnostic builds")
{
	auto reject = [](auto invalidate) {
		PerformanceService service(1, 2);
		invalidate(service);
		CHECK_THROWS_AS(ProductionApi(service.registry), dvb::ToolError);
		CHECK(service.received.is_null());
	};
	reject([](auto& s) { s.descriptor.minor = s.api.minor = 2; });
	reject([](auto& s) { s.descriptor.schemaRevision = s.api.schemaRevision = 1; });
	reject([](auto& s) { s.descriptor.major = s.api.major = 2; });
	reject([](auto& s) { s.api.minor = 0; });
	reject([](auto& s) { s.descriptor.schemaRevision = 1; });
	reject([](auto& s) { s.descriptor.capabilities = 0; });
	reject([](auto& s) { s.api.structSize--; });
	reject([](auto& s) { s.api.Dispatch = nullptr; });
	reject([](auto& s) { s.api.instrumentationFlags = PerformanceAPI::kDeveloperDiagnostics; });
	reject([](auto& s) { s.api.instrumentationFlags = PerformanceAPI::kTracy; });
}
