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

	# Contract: libsystem_kernel links as FAT (-arch i386 -arch x86_64) and
	# pulls libsimple_darling in both slices; a single-arch static lib left
	# the i386 kernel link with undefined _libsimple_*. make_fat is the
	# canonical dual-arch helper: -arch ${APPLE_ARCH_32BIT} -arch ${APPLE_ARCH_64BIT}
	# plus the -B lipo search dir the dual-arch compile needs.
	make_fat(libsimple_darling)
endif()
