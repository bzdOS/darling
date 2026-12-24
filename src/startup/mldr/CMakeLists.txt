project(mldr)

cmake_minimum_required(VERSION 3.13)

include_directories(include)

set_source_files_properties(${CMAKE_BINARY_DIR}/src/external/darlingserver/src/rpc.c PROPERTIES
	GENERATED TRUE
)

add_library(mldr_dserver_rpc STATIC ${CMAKE_BINARY_DIR}/src/external/darlingserver/src/rpc.c)

add_dependencies(mldr_dserver_rpc generate_dserver_rpc_wrappers)

target_compile_options(mldr_dserver_rpc PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/resources/dserver-rpc-defs.h)
add_dependencies(mldr_dserver_rpc rtsig_h)
target_include_directories(mldr_dserver_rpc PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/..)

set(mldr_sources
	mldr.c
	commpage.c
	freebsd_syscall_trap.c
	guest_copy.c
	crash_dump.c
	elfcalls/elfcalls.c
	elfcalls/threads.c
)

add_executable(mldr ${mldr_sources})

if(FREEBSD_COMPAT)
    target_compile_options(mldr PRIVATE
        -I${CMAKE_SOURCE_DIR}/src/startup/compat-includes
        -I${CMAKE_SOURCE_DIR}/src/startup
        -include ${CMAKE_SOURCE_DIR}/src/startup/freebsd_compat.h
    )
endif()
# an undeclared function gets an int result and unchecked arguments: a pointer or a long is cut in half
target_compile_options(mldr PRIVATE -pthread -Werror=implicit-function-declaration)
target_link_options(mldr PRIVATE -pthread)

# const-schema: the translation tables are generated from ONE schema
# (build-freebsd/const-schema/const-schema.toml). This fails the build when the
# committed generated header differs from the schema render, or when a
# dst-side constant disagrees with the platform headers (/usr/include).
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
	add_custom_target(const_schema_check ALL
		COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/build-freebsd/const-schema/gen-from-schema.py --check
		COMMENT "Verifying mldr constant tables against const-schema.toml"
		VERBATIM)
	add_dependencies(mldr const_schema_check)
endif()

target_link_libraries(mldr PRIVATE -lrt -ldl mldr_dserver_rpc -lm)

install(TARGETS mldr DESTINATION libexec/darling/usr/libexec/darling)

configure_file(darling.conf.in darling.conf @ONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/darling.conf" DESTINATION lib/binfmt.d)

if (BUILD_TARGET_32BIT)
	add_library(mldr32_dserver_rpc STATIC ${CMAKE_BINARY_DIR}/src/external/darlingserver/src/rpc.c)
	add_dependencies(mldr32_dserver_rpc generate_dserver_rpc_wrappers)
	target_compile_options(mldr32_dserver_rpc PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/resources/dserver-rpc-defs.h)
	target_compile_options(mldr32_dserver_rpc PRIVATE -m32)
	target_link_options(mldr32_dserver_rpc PRIVATE -m32)
	add_dependencies(mldr32_dserver_rpc rtsig_h)
	target_include_directories(mldr32_dserver_rpc PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/..)

	add_executable(mldr32 ${mldr_sources})
	target_compile_options(mldr32 PRIVATE -m32)
	target_link_options(mldr32 PRIVATE -m32)
	target_compile_options(mldr32 PRIVATE -pthread)
	target_link_options(mldr32 PRIVATE -pthread)
	target_link_libraries(mldr32 PRIVATE -lrt -ldl mldr32_dserver_rpc)

	install(TARGETS mldr32 DESTINATION libexec/darling/usr/libexec/darling)
endif()
