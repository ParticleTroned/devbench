# In-tree build of cpp-mcp (https://github.com/hkr04/cpp-mcp), vendored as the
# lib/cpp-mcp submodule. The CMake twin of xmake/cpp-mcp.lua — same TU selection,
# same source edits, same defines — so the Fallout and Skyrim builds link the
# same MCP behaviour and a protocol change lands in one place.
#
# Only the SERVER-side TUs are compiled; the stdio/SSE *client* implementations are
# intentionally omitted (devbench is a server only).
#
# Edits are applied into a build-tree mirror so the submodule stays clean:
#   1. mcp_message.h: `#include "json.hpp"` -> `#include <nlohmann/json.hpp>`, so
#      cpp-mcp and devbench share ONE nlohmann_json ABI. The vendored 3.11.3 and our
#      3.12.0 wrap their API in different ABI-tagged inline namespaces; mixing them
#      is an LNK2001 at link time, not a compile error, so this is not optional.
#   2. mcp_server.h: add a public `http()` getter returning the underlying
#      httplib::Server*, so the REST facade can mount routes on the MCP port.
#
#   3. Use the bounded event queue and refresh the catalog on initialization.

set(CPP_MCP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/lib/cpp-mcp")
set(CPP_MCP_PATCHED_INC "${CMAKE_BINARY_DIR}/cpp-mcp-patched/include")

if(NOT EXISTS "${CPP_MCP_ROOT}/src/mcp_server.cpp")
	message(FATAL_ERROR
		"cpp-mcp submodule missing. Run: git submodule update --init --recursive lib/cpp-mcp")
endif()

# Fail at configure time if an upstream change makes an edit ambiguous.
function(mcp_replace_once anchor replacement)
	string(FIND "${_content}" "${anchor}" first)
	string(FIND "${_content}" "${anchor}" last REVERSE)
	if(first EQUAL -1 OR NOT first EQUAL last)
		message(FATAL_ERROR "cpp-mcp patch anchor changed: ${anchor}")
	endif()
	string(REPLACE "${anchor}" "${replacement}" updated "${_content}")
	set(_content "${updated}" PARENT_SCOPE)
endfunction()

file(MAKE_DIRECTORY "${CPP_MCP_PATCHED_INC}")
configure_file(src/McpEventDispatcher.h "${CPP_MCP_PATCHED_INC}/McpEventDispatcher.h" COPYONLY)
file(GLOB _cpp_mcp_headers "${CPP_MCP_ROOT}/include/*.h")
foreach(_hdr ${_cpp_mcp_headers})
	get_filename_component(_name "${_hdr}" NAME)
	file(READ "${_hdr}" _content)

	if(_name STREQUAL "mcp_message.h")
		mcp_replace_once("#include \"json.hpp\"" "#include <nlohmann/json.hpp>")

	elseif(_name STREQUAL "mcp_server.h")
		set(_anchor "\nprivate:\n    std::string host_;")
		set(_getter "\n    /**\n     * @brief Access the underlying httplib server to register custom routes.\n     */\n    httplib::Server* http() { return http_server_.get(); }\n${_anchor}")
		mcp_replace_once("${_anchor}" "${_getter}")
		mcp_replace_once("#include \"httplib.h\"" "#include \"httplib.h\"\n#include \"McpEventDispatcher.h\"")
		string(FIND "${_content}" "class event_dispatcher {" _start)
		if(_start EQUAL -1)
			message(FATAL_ERROR "cpp-mcp event_dispatcher declaration changed")
		endif()
		string(SUBSTRING "${_content}" ${_start} -1 _tail)
		string(FIND "${_tail}" "\n};" _end)
		if(_end EQUAL -1)
			message(FATAL_ERROR "cpp-mcp event_dispatcher terminator changed")
		endif()
		math(EXPR _length "${_end} + 3")
		string(SUBSTRING "${_tail}" 0 ${_length} _dispatcher)
		mcp_replace_once("${_dispatcher}" "using event_dispatcher = dvb::McpEventDispatcher;")
	endif()

	file(WRITE "${CPP_MCP_PATCHED_INC}/${_name}" "${_content}")
endforeach()

set(_server "${CPP_MCP_ROOT}/src/mcp_server.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_cpp_mcp_headers} "${_server}")
file(READ "${_server}" _content)
mcp_replace_once("            set_session_initialized(session_id, true);" [[            const bool firstInitialization = !is_session_initialized(session_id);
            set_session_initialized(session_id, true);
            if (firstInitialization && capabilities_.contains("tools") && capabilities_["tools"].value("listChanged", false)) {
                send_request(session_id, request::create_notification("tools/list_changed", json::object()));
            }]])
foreach(_log IN ITEMS
	[[        LOG_WARNING("Cannot send to closed session: ", session_id);]]
	[[        LOG_ERROR("Failed to send message to session: ", session_id);]])
	mcp_replace_once("${_log}" "${_log}\n        close_session(session_id);")
endforeach()
set(_patched_server "${CMAKE_BINARY_DIR}/cpp-mcp-patched/src/mcp_server.cpp")
file(WRITE "${_patched_server}" "${_content}")

add_library(cpp-mcp STATIC
	"${CPP_MCP_ROOT}/src/mcp_message.cpp"
	"${CPP_MCP_ROOT}/src/mcp_resource.cpp"
	"${_patched_server}"
	"${CPP_MCP_ROOT}/src/mcp_tool.cpp"
)

target_compile_features(cpp-mcp PRIVATE cxx_std_17)

# Patched mirror FIRST so its mcp_message.h / mcp_server.h win over the submodule's;
# common/ supplies httplib.h (no shared-ABI concern there).
target_include_directories(cpp-mcp PUBLIC
	"${CPP_MCP_PATCHED_INC}"
	"${CPP_MCP_ROOT}/common"
)

target_compile_definitions(cpp-mcp PUBLIC
	MCP_MAX_SESSIONS=10
	MCP_SESSION_TIMEOUT=30
	_WINSOCKAPI_
	_CRT_SECURE_NO_WARNINGS
)

target_link_libraries(cpp-mcp PUBLIC nlohmann_json::nlohmann_json ws2_32 crypt32)

if(MSVC)
	# Third-party: do not hold it to devbench's /W4 /WX.
	target_compile_options(cpp-mcp PRIVATE /utf-8 /bigobj /W0)
endif()
