project(libsimple)

set(libsimple_sources
	src/lock.c
)

if (NOT DEFINED libsimple_linux_added)
	set(libsimple_linux_added TRUE PARENT_SCOPE)

	add_library(libsimple_darlingserver STATIC "${libsimple_sources}")

	target_include_directories(libsimple_darlingserver PUBLIC
		include
	)

	target_compile_definitions(libsimple_darlingserver PRIVATE
		LIBSIMPLE_LINUX=1
	)
else()
	add_library(libsimple_darling STATIC ${libsimple_sources})

	set_target_properties(libsimple_darling PROPERTIES
		LINK_FLAGS " -nostdlib"
		COMPILER_FRONTEND_VARIANT ""
	)

	target_compile_definitions(libsimple_darling PRIVATE
		LIBSIMPLE_DARLING=1
	)

	target_include_directories(libsimple_darling PUBLIC
		include
	)

	if (BUILD_TARGET_64BIT)
		set_property(TARGET libsimple_darling APPEND_STRING PROPERTY COMPILE_FLAGS " -arch x86_64")
		set_property(TARGET libsimple_darling APPEND_STRING PROPERTY LINK_FLAGS " -arch x86_64")
	endif ()
endif()
