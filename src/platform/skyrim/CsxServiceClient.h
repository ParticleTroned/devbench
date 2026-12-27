#pragma once

#include "CSX/CSperformanceapi.h"
#include "CSX/CSserviceapi.h"
#include "core/ToolRegistry.h"
#include <cstdint>
#include <string>
#include <string_view>

namespace dvb::CsxServiceClient
{
	/** Query only the tested ABI interval and check the returned descriptor before accessing the interface. */
	template <class Interface>
	const Interface& Query(const CSX::ServiceAPI::Registry001& registry, const char* name, std::uint32_t minimumMinor,
		std::uint32_t maximumMinor, CSX::ServiceAPI::ServiceDescriptor001& descriptor)
	{
		using namespace CSX::ServiceAPI;
		ServiceQuery001 query;
		query.name = name;
		query.major = 1;
		query.minimumMinor = minimumMinor;
		query.maximumMinor = maximumMinor;
		query.requiredCapabilities = kCapabilityInspection;
		const void* service = nullptr;
		if (!registry.QueryService || registry.QueryService(registry.context, &query, &service, &descriptor) != Status::kSuccess || !service ||
			descriptor.structSize < sizeof(descriptor) || !descriptor.name || std::string_view(descriptor.name) != name ||
			descriptor.major != query.major || descriptor.minor < minimumMinor || descriptor.minor > maximumMinor ||
			(descriptor.capabilities & query.requiredCapabilities) != query.requiredCapabilities ||
			*static_cast<const std::uint32_t*>(service) < sizeof(Interface))
			throw ToolError(503, std::string("Compatible CSX service is unavailable: ") + name);
		return *static_cast<const Interface*>(service);
	}

	/** Other services require an exact minor revision. */
	template <class Interface>
	const Interface& Query(const CSX::ServiceAPI::Registry001& registry, const char* name, std::uint32_t minor)
	{
		CSX::ServiceAPI::ServiceDescriptor001 descriptor;
		return Query<Interface>(registry, name, minor, minor, descriptor);
	}

	/** Both supported performance revisions share the transport layout. Only 1.1 adds hardware inspection. */
	inline const CSX::PerformanceAPI::Interface001& ProductionApi(const CSX::ServiceAPI::Registry001& registry)
	{
		using namespace CSX::PerformanceAPI;
		CSX::ServiceAPI::ServiceDescriptor001 descriptor;
		const auto&                           api = Query<Interface001>(registry, ServiceName, 0, ServiceMinor, descriptor);
		const bool                            supported = (api.minor == 0 && api.schemaRevision == 1) ||
		                                                  (api.minor == ServiceMinor && api.schemaRevision == SchemaRevision);
		if (!supported || api.major != descriptor.major || api.minor != descriptor.minor ||
			api.schemaRevision != descriptor.schemaRevision || !api.Dispatch)
			throw ToolError(503, "Incompatible CSX performance API");
		if (api.instrumentationFlags != 0)
			throw ToolError(409, "Performance profile requires production CSX with DevBench diagnostics and Tracy compiled out");
		return api;
	}

	/** Read-only commands must bypass mutation receipts to return fresh observations. */
	inline bool IsPerformanceMutation(const CSX::PerformanceAPI::Interface001& api, std::string_view action)
	{
		if (action == "hardware_status" && api.minor == 0)
			throw ToolError(409, "hardware_status requires CSX performance API 1.1");
		return action != "status" && action != "results_status" && action != "hardware_status";
	}

	/** Copy the service-owned response before another dispatch can invalidate it. */
	template <class Request, class Response, class Interface>
	json Forward(const Interface& api, const json& args, std::uint32_t maximumBytes)
	{
		const auto bytes = args.dump();
		if (bytes.size() > maximumBytes)
			throw ToolError(413, "CSX API request exceeds its byte limit");
		Request request;
		request.jsonUtf8 = bytes.data();
		request.jsonBytes = static_cast<std::uint32_t>(bytes.size());
		Response response;
		if (api.Dispatch(api.context, &request, &response) != decltype(response.status)::kSuccess || response.structSize < sizeof(response) ||
			response.status != decltype(response.status)::kSuccess || !response.jsonUtf8 || response.jsonBytes == 0 || response.jsonBytes > 64u * 1024u * 1024u)
			throw ToolError(502, "CSX API transport failed");
		return json::parse(response.jsonUtf8, response.jsonUtf8 + response.jsonBytes);
	}
}
