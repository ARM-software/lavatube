# Running with sanitizers:
# Create a _new_ build directory and run cmake with the -DSANITIZE=<option> command line option. The various options that should work are: address, thread, undefined
# You may need to run "export ASAN_OPTIONS=detect_leaks=0" before running any of the tests with the address sanitizer. For address sanitizer, you also need to set
# "protect_shadow_gap=0" before running raytracing content on the Nvidia driver.

# This needs to go before the project() call below, since it can be set by toolchain files
set(NO_XCB FALSE CACHE BOOL "Do not compile support for XCB and Xlib")
set(GPU_MODEL CACHE STRING "environment variables for your GPU model here") # if you have multiple, separate them with semi-colon
set(GFXRECON_VULKAN_API_READER_LIBRARY CACHE FILEPATH "Path to the GFXReconstruct Vulkan API reader library")
set(NSIGHT_AFTERMATH_SDK_ROOT CACHE PATH "Path to an NVIDIA Nsight Aftermath SDK")

find_program(CCACHE_PROGRAM ccache)
if(NOT CCACHE_PROGRAM)
    message(STATUS "No ccache found")
endif()
if(CCACHE_PROGRAM AND DEFINED ENV{CCACHE_DIR})
    set_property(GLOBAL PROPERTY RULE_LAUNCH_COMPILE "${CCACHE_PROGRAM}")
    message(STATUS "We will build using ccache -- very good!")
endif()

cmake_minimum_required(VERSION 3.22)
project(lavatube VERSION 0.0.2 DESCRIPTION "Vulkan tracer designed for multi-threaded replay with minimum overhead" HOMEPAGE_URL "https://github.com/ARM-software/lavatube" LANGUAGES C CXX)

set(lavatube_version_header "${PROJECT_SOURCE_DIR}/src/lavatube.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${lavatube_version_header}")
foreach(component IN ITEMS MAJOR MINOR PATCH)
    set(version_define "LAVATUBE_VERSION_${component}")
    file(STRINGS "${lavatube_version_header}" version_line REGEX "^#[ \t]*define[ \t]+${version_define}[ \t]+")
    if(NOT version_line MATCHES "^#[ \t]*define[ \t]+${version_define}[ \t]+([0-9]+)[ \t]*$")
        message(FATAL_ERROR "Expected one numeric definition of ${version_define} in src/lavatube.h")
    endif()
    set(lavatube_header_version_${component} "${CMAKE_MATCH_1}")
endforeach()
set(lavatube_header_version "${lavatube_header_version_MAJOR}.${lavatube_header_version_MINOR}.${lavatube_header_version_PATCH}")
if(NOT PROJECT_VERSION STREQUAL lavatube_header_version)
    message(FATAL_ERROR "Lavatube version mismatch: CMakeLists.txt has ${PROJECT_VERSION}, src/lavatube.h has ${lavatube_header_version}")
endif()

enable_testing()

if(CMAKE_SYSTEM_NAME STREQUAL "Android")
    set(CMAKE_CROSSCOMPILING_EMULATOR "${CMAKE_SOURCE_DIR}/scripts/adb-run.sh" CACHE STRING "Android test wrapper")

    if(ANDROID_ABI MATCHES "^x86")
        add_test(NAME emulator_setup COMMAND "${CMAKE_SOURCE_DIR}/tests/emulator_setup.sh")
        set_tests_properties(emulator_setup PROPERTIES FIXTURES_SETUP EmulatorFixture)

        add_test(NAME emulator_cleanup COMMAND "${CMAKE_SOURCE_DIR}/tests/emulator_cleanup.sh")
        set_tests_properties(emulator_cleanup PROPERTIES FIXTURES_CLEANUP EmulatorFixture)
    endif()

    # Automatically add EmulatorFixture requirement to all tests added so far and in the future
    define_property(DIRECTORY PROPERTY ANDROID_TESTS_LIST BRIEF_DOCS "List of tests" FULL_DOCS "List of tests")
    set_property(DIRECTORY APPEND PROPERTY ANDROID_TESTS_LIST "")
endif()

function(add_lavatube_test name)
    add_test(NAME ${name} ${ARGN})
    if(CMAKE_SYSTEM_NAME STREQUAL "Android" AND ANDROID_ABI MATCHES "^x86")
        set_property(TEST ${name} APPEND PROPERTY FIXTURES_REQUIRED EmulatorFixture)
    endif()
endfunction()
IF(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
  SET(CMAKE_INSTALL_PREFIX "/opt/lavatube" CACHE PATH "install prefix" FORCE)
ENDIF(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)

if (NOT DEFINED CMAKE_CXX_STANDARD)
    set(CMAKE_CXX_STANDARD 20)
endif()
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_CTEST_ARGUMENTS "--output-on-failure")

set(SRC_ROOT ${PROJECT_SOURCE_DIR})
set(THIRD_PARTY_DIR ${SRC_ROOT}/external)
set(PYTHON_EXECUTABLE python3)
set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} "${PROJECT_SOURCE_DIR}/cmake")
set(LAYER_NAME VkLayer_lavatube)

foreach(vulkan_headers_file IN ITEMS include/vulkan/vulkan.h registry/vk.xml)
    set(required_file "external/tracetooltests/external/Vulkan-Headers/${vulkan_headers_file}")
    if(NOT EXISTS "${PROJECT_SOURCE_DIR}/${required_file}")
        message(FATAL_ERROR
            "Missing required Vulkan-Headers file: ${required_file}. "
            "Run git submodule update --init --recursive in a Git checkout, or use a complete source tarball.")
    endif()
endforeach()

find_package(PkgConfig REQUIRED)

if(NOT ${NO_XCB})
    find_package(XCB REQUIRED)
    find_package(X11 REQUIRED)
    find_package(WAYLAND REQUIRED)
    set(XCB_LIBRARIES ${XCB_LIBRARIES} ${X11_LIBRARIES} ${WAYLAND_LIBRARY})
    message(STATUS "Wayland, XCB and X11 enabled, using ${XCB_LIBRARIES} ${X11_LIBRARIES} ${WAYLAND_LIBRARY}")
    set(XCB_ENABLE -DVK_USE_PLATFORM_XCB_KHR -DVK_USE_PLATFORM_XLIB_KHR -DVK_USE_PLATFORM_WAYLAND_KHR)
elseif(ANDROID)
    set(XCB_ENABLE -DVK_USE_PLATFORM_ANDROID_KHR)
    set(ANDROID_LIBRARIES android log)
    message(STATUS "Android build enabled")
else()
    set(XCB_ENABLE "")
    message(STATUS "XCB, X11 and Wayland support not added")
endif()

if(SANITIZE)
    set(SANITIZER_COMPILE_OPTIONS -fsanitize=${SANITIZE} -fstack-protector-all -fsanitize-undefined-trap-on-error)
    set(SANITIZER_LINK_OPTIONS -fsanitize=${SANITIZE})
    if (NOT "${CMAKE_CXX_COMPILER_ID}" STREQUAL "Clang")
        list(APPEND SANITIZER_LINK_OPTIONS -fuse-ld=gold)
    endif()
    add_compile_options(${SANITIZER_COMPILE_OPTIONS})
    add_link_options(${SANITIZER_LINK_OPTIONS})
endif()

set(RUN_IF_EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_if_exists.sh)
set(REMOVE_THEN_RUN ${CMAKE_CURRENT_SOURCE_DIR}/cmake/remove_then_run.sh)
set(RUN_MODEL_TEST ${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_model_test.sh)

# --- spirv-simulator ---

set(SPIRV_SIM "" CACHE PATH "Path to a local SPIR-V simulator checkout")
if(SPIRV_SIM STREQUAL "")
    set(SPIRV_SIM "$ENV{SPIRV_SIM}")
endif()
if(SPIRV_SIM STREQUAL "")
    set(SPIRV_SIM "${THIRD_PARTY_DIR}/spirv-simulator")
endif()
get_filename_component(SPIRV_SIM "${SPIRV_SIM}" ABSOLUTE BASE_DIR "${PROJECT_SOURCE_DIR}")

# Let the new checkout select its bundled SPIRV-Tools when switching sources.
if(DEFINED spirv_simulator_SOURCE_DIR AND NOT SPIRV_SIM STREQUAL spirv_simulator_SOURCE_DIR
   AND SPIRV_TOOLS_DIR STREQUAL "${spirv_simulator_SOURCE_DIR}/external/SPIRV-Tools")
    if(SPIRV-Headers_SOURCE_DIR STREQUAL "${SPIRV_TOOLS_DIR}/external/spirv-headers")
        unset(SPIRV-Headers_SOURCE_DIR CACHE)
    endif()
    unset(SPIRV_TOOLS_DIR CACHE)
endif()
message(STATUS "Configuring spirv-simulator from ${SPIRV_SIM}")
add_subdirectory("${SPIRV_SIM}" "${CMAKE_BINARY_DIR}/spirv-simulator")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(spirv_simulator_lib PRIVATE $<$<CONFIG:Debug>:-Og>)
    if(TARGET SPIRV-Tools-static)
        target_compile_options(SPIRV-Tools-static PRIVATE $<$<CONFIG:Debug>:-Og>)
    elseif(TARGET SPIRV-Tools)
        target_compile_options(SPIRV-Tools PRIVATE $<$<CONFIG:Debug>:-Og>)
    endif()
endif()

# --- zipcontainer ---

message(STATUS "Configuring zipcontainer")
add_subdirectory(external/zipcontainer ${CMAKE_BINARY_DIR}/zipcontainer)

# --- ftxui ---

if(NOT ANDROID)
    message(STATUS "Configuring ftxui")
    add_subdirectory(external/ftxui ${CMAKE_BINARY_DIR}/ftxui)
    find_package(CURL REQUIRED)
endif()

# --- tracetooltests ---

message(STATUS "Configuring tracetooltests")
set(NO_GLES 1)
set(NO_CL 1)
set(ENV{TOOLSTEST_SANITY} 1)
if(IS_DIRECTORY "${LITERT_LM_LIBRARY}")
    message(FATAL_ERROR "LITERT_LM_LIBRARY must name the library file, not a directory. Use -DLITERT_LM_LIBRARY=${LITERT_LM_LIBRARY}/liblitert-lm.so")
endif()
add_subdirectory(external/tracetooltests ${CMAKE_BINARY_DIR}/tracetooltests)

# --- compression ---

message(STATUS "Configuring density")
add_subdirectory(external/density ${CMAKE_BINARY_DIR}/density)
message(STATUS "Configuring lz4")
find_package(LZ4)
if (NOT LZ4_FOUND)
    message(STATUS "LZ4 not found, using FetchContent to build it from source")
    include(FetchContent)
    FetchContent_Declare(
        lz4
        GIT_REPOSITORY https://github.com/lz4/lz4.git
        GIT_TAG v1.10.0
        SOURCE_SUBDIR build/cmake
    )
    set(LZ4_BUILD_CLI OFF CACHE BOOL "Build lz4 CLI" FORCE)
    set(LZ4_BUILD_SHARED OFF CACHE BOOL "Build lz4 shared library" FORCE)
    FetchContent_MakeAvailable(lz4)
    if (NOT TARGET LZ4::LZ4)
        if (TARGET lz4_static)
            add_library(LZ4::LZ4 ALIAS lz4_static)
        elseif (TARGET lz4_shared)
            add_library(LZ4::LZ4 ALIAS lz4_shared)
        endif()
    endif()
endif()

# --- common ---

# Debug Release RelWithDebInfo MinSizeRel
set(COMMON_FLAGS -Werror -Wall -fvisibility=hidden ${XCB_ENABLE} -Wshadow -DCL_TARGET_OPENCL_VERSION=310)
if(CMAKE_BUILD_TYPE STREQUAL "Debug" OR NOT CMAKE_BUILD_TYPE)
	set(COMMON_FLAGS ${COMMON_FLAGS} -ggdb -O0 -fno-omit-frame-pointer -DDEBUG -DRELTYPE="debug")
	message(STATUS "Debug build")
elseif(CMAKE_BUILD_TYPE STREQUAL "Release")
	set(COMMON_FLAGS ${COMMON_FLAGS} -ggdb -O3 -fno-strict-aliasing -DNDEBUG -DRELTYPE="release")
	message(STATUS "Release build")
else()
	set(COMMON_FLAGS ${COMMON_FLAGS} -DRELTYPE="custom")
	message(STATUS "Custom build -- set your own flags!")
endif()
if ("${CMAKE_CXX_COMPILER_ID}" STREQUAL "Clang")
	set(COMMON_FLAGS ${COMMON_FLAGS} -Wthread-safety -Wno-error=thread-safety-analysis -Wno-error=unused-but-set-variable)
endif()
if(ANDROID)
    set(MOST_COMMON_LIBRARIES dl ${ANDROID_LIBRARIES} unordered_dense::unordered_dense)
else()
    set(MOST_COMMON_LIBRARIES stdc++ dl pthread ${ANDROID_LIBRARIES} unordered_dense::unordered_dense)
endif()
set(COMMON_LIBRARIES ${MOST_COMMON_LIBRARIES} atomic density LZ4::LZ4 ${XCB_LIBRARIES} spirv_simulator_lib zipcontainer)

set(COMMON_INCLUDE
    PUBLIC ${SRC_ROOT}
    PUBLIC ${SRC_ROOT}/src
    PUBLIC ${SRC_ROOT}/include
    PUBLIC ${CMAKE_BINARY_DIR}
    PUBLIC ${SRC_ROOT}/generated
    PUBLIC ${SRC_ROOT}/external
    PUBLIC ${SRC_ROOT}/external/tracetooltests/include
    PUBLIC ${SRC_ROOT}/external/tracetooltests/external/Vulkan-Headers/include
    PUBLIC ${SRC_ROOT}/external/tracetooltests/external/OpenCL-Headers
    PUBLIC ${SRC_ROOT}/external/tracetooltests/external/SPIRV-Headers/include
    PRIVATE ${SRC_ROOT}/external/jsoncpp
    PRIVATE ${SRC_ROOT}/external/zipcontainer
)

set(VULKAN_TESTS_SRC
   ${PROJECT_SOURCE_DIR}/tests/tests.h
   ${PROJECT_SOURCE_DIR}/tests/common.cpp
   ${PROJECT_SOURCE_DIR}/tests/common.h
)

set(COMMON_SRC
    ${PROJECT_SOURCE_DIR}/src/litert_lm_model.cpp
    ${PROJECT_SOURCE_DIR}/src/litert_lm_model.h
    ${PROJECT_SOURCE_DIR}/external/jsoncpp/src/lib_json/json_writer.cpp
    ${PROJECT_SOURCE_DIR}/external/jsoncpp/src/lib_json/json_reader.cpp
    ${PROJECT_SOURCE_DIR}/external/jsoncpp/src/lib_json/json_value.cpp
    ${PROJECT_SOURCE_DIR}/external/tracetooltests/src/usagetracker/vulkan_feature_detect.cpp
    ${PROJECT_SOURCE_DIR}/external/tracetooltests/src/usagetracker/vulkan_feature_detect.h
    ${PROJECT_SOURCE_DIR}/src/vk_wrapper.cpp
    ${PROJECT_SOURCE_DIR}/src/util.cpp
    ${PROJECT_SOURCE_DIR}/src/format_utils.cpp
    ${PROJECT_SOURCE_DIR}/src/util.h
    ${PROJECT_SOURCE_DIR}/src/vkjson.cpp
    ${PROJECT_SOURCE_DIR}/src/vkjson.h
    ${PROJECT_SOURCE_DIR}/src/android_utils.cpp
    ${PROJECT_SOURCE_DIR}/src/packfile.cpp
    ${PROJECT_SOURCE_DIR}/src/packfile.h
    ${PROJECT_SOURCE_DIR}/src/lavamutex.h
    ${PROJECT_SOURCE_DIR}/src/containers.h
    ${PROJECT_SOURCE_DIR}/src/sandbox.cpp
    ${PROJECT_SOURCE_DIR}/src/sandbox.h
    ${PROJECT_SOURCE_DIR}/src/json_helpers.cpp
    ${PROJECT_SOURCE_DIR}/src/json_helpers.h
    ${PROJECT_SOURCE_DIR}/src/markings.cpp
    ${PROJECT_SOURCE_DIR}/src/markings.h

    ${PROJECT_SOURCE_DIR}/src/filewriter.cpp
    ${PROJECT_SOURCE_DIR}/src/filewriter.h
    ${PROJECT_SOURCE_DIR}/src/write.cpp
    ${PROJECT_SOURCE_DIR}/src/write.h
    ${PROJECT_SOURCE_DIR}/src/rangetracking.h
    ${PROJECT_SOURCE_DIR}/src/helpers_write.cpp
    ${PROJECT_SOURCE_DIR}/src/helpers_write.h

    ${PROJECT_SOURCE_DIR}/generated/vk_wrapper_auto.cpp
    ${PROJECT_SOURCE_DIR}/generated/vk_wrapper_auto.h
    ${PROJECT_SOURCE_DIR}/generated/util_auto.cpp
    ${PROJECT_SOURCE_DIR}/generated/util_auto.h
    ${PROJECT_SOURCE_DIR}/generated/opencl_auto.cpp
    ${PROJECT_SOURCE_DIR}/generated/opencl_auto.h
    ${PROJECT_SOURCE_DIR}/generated/litert_lm_auto.cpp
    ${PROJECT_SOURCE_DIR}/generated/litert_lm_auto.h
    ${PROJECT_SOURCE_DIR}/generated/write_auto.cpp
    ${PROJECT_SOURCE_DIR}/generated/write_auto.h
    ${PROJECT_SOURCE_DIR}/generated/write_resource_auto.cpp
    ${PROJECT_SOURCE_DIR}/generated/write_resource_auto.h
    ${CMAKE_BINARY_DIR}/tracetooltests/tostring.cpp
    ${CMAKE_BINARY_DIR}/tracetooltests/tostring.h
    ${PROJECT_SOURCE_DIR}/generated/struct_write_auto.cpp
    ${PROJECT_SOURCE_DIR}/generated/struct_write_auto.h
)

set(LAVATUBE_SRC
    ${PROJECT_SOURCE_DIR}/src/window.cpp
    ${PROJECT_SOURCE_DIR}/src/window.h
    ${PROJECT_SOURCE_DIR}/src/filereader.cpp
    ${PROJECT_SOURCE_DIR}/src/filereader.h
    ${PROJECT_SOURCE_DIR}/src/random_access_file_reader.cpp
    ${PROJECT_SOURCE_DIR}/src/random_access_file_reader.h
    ${PROJECT_SOURCE_DIR}/src/file_format.h
    ${PROJECT_SOURCE_DIR}/src/read.cpp
    ${PROJECT_SOURCE_DIR}/src/read.h
    ${PROJECT_SOURCE_DIR}/src/opencl_replay.cpp
    ${PROJECT_SOURCE_DIR}/src/replay_screenshot.cpp
    ${PROJECT_SOURCE_DIR}/src/replay_screenshot.h
    ${PROJECT_SOURCE_DIR}/src/allocators.cpp
    ${PROJECT_SOURCE_DIR}/src/allocators.h
    ${PROJECT_SOURCE_DIR}/src/suballocator.cpp
    ${PROJECT_SOURCE_DIR}/src/suballocator.h
    ${PROJECT_SOURCE_DIR}/src/memory.cpp
    ${PROJECT_SOURCE_DIR}/src/memory.h
    ${PROJECT_SOURCE_DIR}/src/pipeline_executable_stats.cpp
    ${PROJECT_SOURCE_DIR}/src/pipeline_executable_stats.h
    ${PROJECT_SOURCE_DIR}/src/replay_instrumentation.cpp
    ${PROJECT_SOURCE_DIR}/src/replay_instrumentation.h
    ${PROJECT_SOURCE_DIR}/src/swapchain_format_compatibility.cpp
    ${PROJECT_SOURCE_DIR}/src/swapchain_format_compatibility.h

    ${PROJECT_SOURCE_DIR}/src/postprocess.cpp
    ${PROJECT_SOURCE_DIR}/src/postprocess.h
    ${PROJECT_SOURCE_DIR}/src/execute_commands.cpp
    ${PROJECT_SOURCE_DIR}/src/execute_commands.h
    ${PROJECT_SOURCE_DIR}/src/helpers_read.cpp
    ${PROJECT_SOURCE_DIR}/src/helpers_read.h
    ${PROJECT_SOURCE_DIR}/src/litert_lm_replay.cpp
    ${PROJECT_SOURCE_DIR}/src/litert_lm_replay.h

    ${PROJECT_SOURCE_DIR}/generated/read_auto.cpp
    ${PROJECT_SOURCE_DIR}/generated/read_auto.h
    ${PROJECT_SOURCE_DIR}/generated/struct_read_auto.cpp
    ${PROJECT_SOURCE_DIR}/generated/struct_read_auto.h
    ${PROJECT_SOURCE_DIR}/generated/struct_print_auto.cpp
    ${PROJECT_SOURCE_DIR}/generated/struct_print_auto.h
)

add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/.autogenerated
    BYPRODUCTS ${SRC_ROOT}/generated/struct_read_auto.cpp ${SRC_ROOT}/generated/struct_write_auto.cpp ${SRC_ROOT}/generated/struct_print_auto.cpp ${SRC_ROOT}/generated/struct_read_auto.h
	${SRC_ROOT}/generated/struct_write_auto.h ${SRC_ROOT}/generated/struct_print_auto.h ${SRC_ROOT}/generated/read_auto.cpp ${SRC_ROOT}/generated/write_auto.cpp
	${SRC_ROOT}/generated/read_auto.h ${SRC_ROOT}/generated/write_auto.h ${SRC_ROOT}/generated/util_auto.cpp ${SRC_ROOT}/generated/util_auto.h ${SRC_ROOT}/generated/vk_wrapper_auto.h
	${SRC_ROOT}/generated/vk_wrapper_auto.cpp ${SRC_ROOT}/generated/write_resource_auto.cpp ${SRC_ROOT}/generated/write_resource_auto.h
	${SRC_ROOT}/generated/opencl_auto.cpp ${SRC_ROOT}/generated/opencl_auto.h
	${SRC_ROOT}/generated/opencl_layer_auto.inc ${SRC_ROOT}/generated/opencl_read_auto.inc
	${SRC_ROOT}/generated/opencl_replay_auto.inc
	${SRC_ROOT}/generated/litert_lm_auto.cpp ${SRC_ROOT}/generated/litert_lm_auto.h
	${SRC_ROOT}/generated/litert_lm_passthrough_auto.cpp
	${SRC_ROOT}/generated/litert_lm_conversation_write.inc ${SRC_ROOT}/generated/litert_lm_conversation_read.inc
	${SRC_ROOT}/generated/litert_lm_conversation_replay.inc ${SRC_ROOT}/generated/litert_lm_conversation_print.inc
    COMMAND rm -f scripts/vulkan_spec.pyc # fix checkouts broken when this file's source moved
    COMMAND mkdir -p generated
    COMMAND ${PYTHON_EXECUTABLE} ${SRC_ROOT}/scripts/struct.py
    COMMAND ${PYTHON_EXECUTABLE} ${SRC_ROOT}/scripts/lava.py
    COMMAND ${PYTHON_EXECUTABLE} ${SRC_ROOT}/scripts/vk_wrapper.py
    COMMAND ${PYTHON_EXECUTABLE} ${SRC_ROOT}/scripts/opencl.py
    COMMAND ${CMAKE_COMMAND} -E env "LITERT_LM_INCLUDE_DIR=${LITERT_LM_INCLUDE_DIR}"
        ${PYTHON_EXECUTABLE} ${SRC_ROOT}/scripts/litert_lm.py
    COMMAND ${CMAKE_COMMAND} -E touch ${CMAKE_BINARY_DIR}/.autogenerated
    WORKING_DIRECTORY ${SRC_ROOT}
    DEPENDS ${SRC_ROOT}/scripts/lava.py ${SRC_ROOT}/scripts/util.py ${SRC_ROOT}/scripts/vkconfig.py ${SRC_ROOT}/external/tracetooltests/external/Vulkan-Headers/registry/vk.xml
	${SRC_ROOT}/external/tracetooltests/scripts/vulkan_spec.py ${SRC_ROOT}/scripts/struct.py ${SRC_ROOT}/src/hardcode_read.cpp ${SRC_ROOT}/src/hardcode_write.cpp
	${SRC_ROOT}/scripts/util.py ${SRC_ROOT}/scripts/vk_wrapper.py ${SRC_ROOT}/scripts/vkconfig.py
	${SRC_ROOT}/scripts/opencl.py ${SRC_ROOT}/external/tracetooltests/scripts/opencl_spec.py
	${SRC_ROOT}/external/tracetooltests/external/OpenCL-Docs/xml/cl.xml
	${SRC_ROOT}/external/tracetooltests/external/OpenCL-Headers/CL/cl_icd.h
	${SRC_ROOT}/scripts/litert_lm.py ${SRC_ROOT}/scripts/litert_lm_conversation.py
)

# The below is necessary to inform cmake that we should not run the above once per target
add_custom_target(sync_generated DEPENDS ${CMAKE_BINARY_DIR}/.autogenerated)
add_dependencies(sync_generated tracetooltests_tostring_codegen)

add_library(lavatube STATIC ${COMMON_SRC} ${LAVATUBE_SRC})
target_include_directories(lavatube ${COMMON_INCLUDE})
target_link_libraries(lavatube ${COMMON_LIBRARIES})
target_compile_options(lavatube PRIVATE ${COMMON_FLAGS} -fPIC)
add_dependencies(lavatube sync_generated)

# --- tracer layer ---

add_library(VkLayer_lavatube SHARED
	${PROJECT_SOURCE_DIR}/src/vulkan_layer.cpp
	${PROJECT_SOURCE_DIR}/src/opencl_layer.cpp
	${COMMON_SRC}
)
target_include_directories(VkLayer_lavatube ${COMMON_INCLUDE})
target_link_libraries(VkLayer_lavatube ${COMMON_LIBRARIES})
target_compile_options(VkLayer_lavatube PRIVATE ${COMMON_FLAGS})
target_compile_definitions(VkLayer_lavatube PUBLIC COMPILE_LAYER)
add_custom_command(TARGET VkLayer_lavatube POST_BUILD COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/implicit_layer.d)
add_custom_command(TARGET VkLayer_lavatube POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:VkLayer_lavatube> ${CMAKE_BINARY_DIR}/implicit_layer.d/libVkLayer_lavatube.so)
add_custom_command(TARGET VkLayer_lavatube POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different ${SRC_ROOT}/VkLayer_lavatube.json ${CMAKE_BINARY_DIR}/implicit_layer.d/VkLayer_lavatube.json)
add_dependencies(VkLayer_lavatube sync_generated)
install(FILES ${CMAKE_BINARY_DIR}/implicit_layer.d/VkLayer_lavatube.json ${CMAKE_BINARY_DIR}/implicit_layer.d/libVkLayer_lavatube.so DESTINATION implicit_layer.d)
install(PROGRAMS scripts/lava-capture.py TYPE BIN)

find_path(LITERT_LM_INCLUDE_DIR NAMES c/engine.h litert-lm/engine.h engine.h
	HINTS /opt/litert-lm/include $ENV{LITERT_LM_ROOT}/include
)

if (LITERT_LM_INCLUDE_DIR)
	add_library(litert-lm SHARED
		${PROJECT_SOURCE_DIR}/src/litert_lm_layer.cpp
		${PROJECT_SOURCE_DIR}/src/litert_lm_model.cpp
		${PROJECT_SOURCE_DIR}/external/jsoncpp/src/lib_json/json_writer.cpp
		${PROJECT_SOURCE_DIR}/external/jsoncpp/src/lib_json/json_value.cpp
		${PROJECT_SOURCE_DIR}/generated/litert_lm_auto.cpp
		${PROJECT_SOURCE_DIR}/generated/litert_lm_passthrough_auto.cpp
	)
	target_include_directories(litert-lm PRIVATE ${COMMON_INCLUDE} ${LITERT_LM_INCLUDE_DIR})
	target_link_libraries(litert-lm PRIVATE VkLayer_lavatube ${CMAKE_DL_LIBS})
	target_compile_options(litert-lm PRIVATE ${COMMON_FLAGS})
	target_link_options(litert-lm PRIVATE "-Wl,--version-script=${PROJECT_SOURCE_DIR}/src/litert_lm_layer.map" "-Wl,--no-undefined")
	set_target_properties(litert-lm PROPERTIES LINK_DEPENDS ${PROJECT_SOURCE_DIR}/src/litert_lm_layer.map)
	target_compile_definitions(litert-lm PUBLIC COMPILE_LAYER)
	add_dependencies(litert-lm sync_generated)
	add_custom_command(TARGET litert-lm POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:litert-lm> ${CMAKE_BINARY_DIR}/implicit_layer.d/liblitert-lm.so)
	install(FILES ${CMAKE_BINARY_DIR}/implicit_layer.d/liblitert-lm.so DESTINATION implicit_layer.d)

	if (TARGET vulkan_llm_pingpong)
		add_lavatube_test(layer_test_llm_pingpong
			COMMAND sh ${PROJECT_SOURCE_DIR}/tests/litert_capture.sh
				${CMAKE_CURRENT_BINARY_DIR}/vulkan_llm_pingpong.api ""
				${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/lava-capture.py
				--capture-layer ${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d
				-o ${CMAKE_CURRENT_BINARY_DIR}/vulkan_llm_pingpong
				$<TARGET_FILE:vulkan_llm_pingpong> -f 60 -s 42
		)
		set_tests_properties(layer_test_llm_pingpong PROPERTIES
			FIXTURES_SETUP llm_pingpong
			ENVIRONMENT "LAVATUBE_LITERT_LM_LIB=${LITERT_LM_LIBRARY};${LITERT_TEST_ARGUMENTS}"
			SKIP_RETURN_CODE 77
		)
		add_lavatube_test(layer_test_llm_pingpong_replay
			COMMAND ${RUN_IF_EXISTS} ${CMAKE_CURRENT_BINARY_DIR}/vulkan_llm_pingpong.api
				${CMAKE_COMMAND} -DREPLAY=$<TARGET_FILE:lava-replay>
				-DTRACE=${CMAKE_CURRENT_BINARY_DIR}/vulkan_llm_pingpong.api
				-P ${PROJECT_SOURCE_DIR}/tests/litert_pingpong_replay.cmake
		)
		set_tests_properties(layer_test_llm_pingpong_replay PROPERTIES
			FIXTURES_REQUIRED llm_pingpong
			ENVIRONMENT "LAVATUBE_LITERT_LM_LIB=${LITERT_LM_LIBRARY};${LITERT_TEST_ARGUMENTS}"
			SKIP_RETURN_CODE 77
		)
		add_lavatube_test(layer_test_llm_pingpong_replay_cpu
			COMMAND ${RUN_IF_EXISTS} ${CMAKE_CURRENT_BINARY_DIR}/vulkan_llm_pingpong.api
				${CMAKE_COMMAND} -DREPLAY=$<TARGET_FILE:lava-replay> -DBACKEND=cpu
				-DTRACE=${CMAKE_CURRENT_BINARY_DIR}/vulkan_llm_pingpong.api
				-P ${PROJECT_SOURCE_DIR}/tests/litert_pingpong_replay.cmake
		)
		set_tests_properties(layer_test_llm_pingpong_replay_cpu PROPERTIES
			FIXTURES_REQUIRED llm_pingpong
			ENVIRONMENT "LAVATUBE_LITERT_LM_LIB=${LITERT_LM_LIBRARY};${LITERT_TEST_ARGUMENTS}"
			SKIP_RETURN_CODE 77
		)
	endif()
endif()

# --- unit tests ---

add_executable(opencl_layer_test tests/opencl_layer_test.cpp)
target_include_directories(opencl_layer_test ${COMMON_INCLUDE})
target_link_libraries(opencl_layer_test ${MOST_COMMON_LIBRARIES})
target_compile_options(opencl_layer_test PRIVATE ${COMMON_FLAGS})
add_dependencies(opencl_layer_test VkLayer_lavatube)
add_lavatube_test(opencl_layer_test COMMAND opencl_layer_test
	$<TARGET_FILE:VkLayer_lavatube> ${CMAKE_CURRENT_BINARY_DIR}/opencl_layer_test.api)

add_executable(mprotect tests/mprotect.cpp src/util.cpp src/format_utils.cpp src/util.h src/android_utils.cpp)
target_include_directories(mprotect ${COMMON_INCLUDE})
target_link_libraries(mprotect ${MOST_COMMON_LIBRARIES})
target_compile_options(mprotect PRIVATE ${COMMON_FLAGS})
add_dependencies(mprotect sync_generated)
add_lavatube_test(mprotect_test COMMAND mprotect)

#add_executable(userfaultfd tests/userfaultfd.cpp src/util.cpp src/util.h)
#target_include_directories(userfaultfd ${COMMON_INCLUDE})
#target_link_libraries(userfaultfd ${MOST_COMMON_LIBRARIES} pthread)
#target_compile_options(userfaultfd PRIVATE ${COMMON_FLAGS})

add_executable(containers tests/container_test.cpp)
target_include_directories(containers ${COMMON_INCLUDE})
target_link_libraries(containers ${MOST_COMMON_LIBRARIES} unordered_dense::unordered_dense)
target_compile_options(containers PRIVATE ${COMMON_FLAGS})
add_lavatube_test(container_test COMMAND containers)
add_dependencies(containers sync_generated)

add_executable(containers2 tests/container_test2.cpp)
target_include_directories(containers2 ${COMMON_INCLUDE})
target_link_libraries(containers2 ${MOST_COMMON_LIBRARIES} unordered_dense::unordered_dense)
target_compile_options(containers2 PRIVATE ${COMMON_FLAGS})
add_lavatube_test(container_test2 COMMAND containers2)
add_dependencies(containers sync_generated)

add_executable(host_write_regions_test tests/host_write_regions.cpp)
target_include_directories(host_write_regions_test ${COMMON_INCLUDE})
target_link_libraries(host_write_regions_test ${MOST_COMMON_LIBRARIES} unordered_dense::unordered_dense)
target_compile_options(host_write_regions_test PRIVATE ${COMMON_FLAGS})
add_lavatube_test(host_write_regions_test COMMAND host_write_regions_test)
add_dependencies(host_write_regions_test sync_generated)

add_executable(command_execution_test tests/command_execution_test.cpp)
target_include_directories(command_execution_test ${COMMON_INCLUDE})
target_link_libraries(command_execution_test ${COMMON_LIBRARIES} lavatube)
target_compile_options(command_execution_test PRIVATE ${COMMON_FLAGS})
add_lavatube_test(command_execution_test COMMAND command_execution_test)
add_dependencies(command_execution_test sync_generated)

add_executable(suballocator_test tests/suballocator_test.cpp)
target_include_directories(suballocator_test ${COMMON_INCLUDE})
target_link_libraries(suballocator_test ${COMMON_LIBRARIES} lavatube)
target_compile_options(suballocator_test PRIVATE ${COMMON_FLAGS})
add_lavatube_test(suballocator_test COMMAND suballocator_test)
add_dependencies(suballocator_test sync_generated)

add_executable(rangetrack tests/rangetrack.cpp)
target_include_directories(rangetrack ${COMMON_INCLUDE})
target_link_libraries(rangetrack ${MOST_COMMON_LIBRARIES})
target_compile_options(rangetrack PRIVATE ${COMMON_FLAGS})
add_lavatube_test(rangetrack_test COMMAND rangetrack)
add_dependencies(rangetrack sync_generated)

add_executable(rangetrack_perf tests/rangetrack_perf.cpp)
target_include_directories(rangetrack_perf ${COMMON_INCLUDE})
target_link_libraries(rangetrack_perf ${MOST_COMMON_LIBRARIES})
target_compile_options(rangetrack_perf PRIVATE ${COMMON_FLAGS})
add_dependencies(rangetrack_perf sync_generated)

add_executable(patchscan_perf tests/patchscan_perf.cpp)
target_include_directories(patchscan_perf ${COMMON_INCLUDE})
target_link_libraries(patchscan_perf ${COMMON_LIBRARIES} lavatube)
target_compile_options(patchscan_perf PRIVATE ${COMMON_FLAGS})
add_dependencies(patchscan_perf sync_generated)

add_executable(patchwrite_perf tests/patchwrite_perf.cpp)
target_include_directories(patchwrite_perf ${COMMON_INCLUDE})
target_link_libraries(patchwrite_perf ${MOST_COMMON_LIBRARIES})
target_compile_options(patchwrite_perf PRIVATE ${COMMON_FLAGS})
add_dependencies(patchwrite_perf sync_generated)

add_executable(replay_screenshot_test tests/replay_screenshot.cpp)
target_include_directories(replay_screenshot_test ${COMMON_INCLUDE})
target_link_libraries(replay_screenshot_test ${COMMON_LIBRARIES} lavatube)
target_compile_options(replay_screenshot_test PRIVATE ${COMMON_FLAGS})
add_lavatube_test(replay_screenshot_test COMMAND replay_screenshot_test)
add_dependencies(replay_screenshot_test sync_generated)

add_executable(swapchain_format_compatibility_test tests/swapchain_format_compatibility.cpp src/swapchain_format_compatibility.cpp)
target_include_directories(swapchain_format_compatibility_test ${COMMON_INCLUDE})
target_link_libraries(swapchain_format_compatibility_test ${MOST_COMMON_LIBRARIES})
target_compile_options(swapchain_format_compatibility_test PRIVATE ${COMMON_FLAGS})
add_lavatube_test(swapchain_format_compatibility_test COMMAND swapchain_format_compatibility_test)
add_dependencies(swapchain_format_compatibility_test sync_generated)

add_executable(check_png tests/check_png.cpp)
target_include_directories(check_png ${COMMON_INCLUDE})
target_link_libraries(check_png ${MOST_COMMON_LIBRARIES})
target_compile_options(check_png PRIVATE ${COMMON_FLAGS})
add_dependencies(check_png sync_generated)

function(internal_test test_name test_output)
	add_executable(${ARGV0} tests/${ARGV0}.cpp ${VULKAN_TESTS_SRC})
	target_include_directories(${ARGV0} ${COMMON_INCLUDE})
	target_link_libraries(${ARGV0} ${COMMON_LIBRARIES} lavatube)
	target_compile_options(${ARGV0} PRIVATE ${COMMON_FLAGS})
	add_dependencies(${ARGV0} sync_generated lava-replay lava-tool)
	add_lavatube_test(trace_test_${ARGV0} COMMAND ${ARGV0})
	set_tests_properties(trace_test_${ARGV0} PROPERTIES ENVIRONMENT "LAVATUBE_DELETE_EMPTY_TRACE=1")
	set_property(TEST trace_test_${ARGV0} APPEND PROPERTY FIXTURES_SETUP ${ARGV0})
	set_tests_properties(trace_test_${ARGV0} PROPERTIES SKIP_RETURN_CODE 77)
	add_lavatube_test(trace_test_${ARGV0}_replay COMMAND lava-replay --skip-missing-input -V ${ARGV1})
	set_property(TEST trace_test_${ARGV0}_replay APPEND PROPERTY FIXTURES_REQUIRED ${ARGV0})
	set_tests_properties(trace_test_${ARGV0}_replay PROPERTIES SKIP_RETURN_CODE 77)
endfunction()

if(NOT ANDROID)
add_executable(tracing_cli_save_buffer_perf tests/tracing_cli_save_buffer_perf.cpp ${VULKAN_TESTS_SRC})
target_include_directories(tracing_cli_save_buffer_perf ${COMMON_INCLUDE})
target_link_libraries(tracing_cli_save_buffer_perf ${COMMON_LIBRARIES} lavatube)
target_compile_options(tracing_cli_save_buffer_perf PRIVATE ${COMMON_FLAGS})
add_dependencies(tracing_cli_save_buffer_perf sync_generated lava-replay)

internal_test(tracing1 tracing_1_2_0.api)
internal_test(tracing_injected_queue_sync tracing_injected_queue_sync.api)
internal_test(tracing_cli_save_buffer tracing_cli_save_buffer.api)
internal_test(tracing_device_loss tracing_device_loss.api)
add_lavatube_test(trace_test_tracing_injected_queue_sync_validation
	COMMAND ${CMAKE_COMMAND}
		-DREPLAY=$<TARGET_FILE:lava-replay>
		-DTRACE=${CMAKE_CURRENT_BINARY_DIR}/tracing_injected_queue_sync.api
		-P ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_no_threading_validation_errors.cmake)
set_property(TEST trace_test_tracing_injected_queue_sync_validation APPEND PROPERTY FIXTURES_REQUIRED tracing_injected_queue_sync)
set_tests_properties(trace_test_tracing_injected_queue_sync_validation PROPERTIES TIMEOUT 30)
if(EXISTS "/usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json")
	set_tests_properties(trace_test_tracing_injected_queue_sync_validation PROPERTIES ENVIRONMENT "VK_LAYER_PATH=/usr/share/vulkan/explicit_layer.d")
endif()
add_lavatube_test(trace_test_1_2 COMMAND tracing1 1)
add_lavatube_test(trace_test_1_0_replay_2 COMMAND $<TARGET_FILE:lava-replay> -V -B tracing_1_2_0.api)
add_lavatube_test(trace_test_1_0_replay_3 COMMAND $<TARGET_FILE:lava-replay> -V --no-multithreaded-io tracing_1_2_0.api)
add_lavatube_test(trace_test_1_0_replay_4 COMMAND $<TARGET_FILE:lava-replay> -C -V tracing_1_2_0.api)
add_lavatube_test(trace_test_1_1_replay_1 COMMAND $<TARGET_FILE:lava-replay> -V --no-dedicated tracing_1_2_1.api)
add_lavatube_test(trace_test_1_1_replay_2 COMMAND $<TARGET_FILE:lava-replay> -V --heap 0 tracing_1_2_1.api)
add_lavatube_test(trace_test_1_1_replay_3 COMMAND $<TARGET_FILE:lava-replay> -C -V tracing_1_2_1.api)
endif()

internal_test(tracing_headless tracing_headless.api)
internal_test(tracing_headless2 tracing_headless2.api)

internal_test(tracing2 tracing_2.api)
add_lavatube_test(trace_test_tracing2_tool COMMAND $<TARGET_FILE:lava-tool> -S tracing_2.api tracing_2_tool.api)
set_tests_properties(trace_test_tracing2_tool PROPERTIES FIXTURES_REQUIRED tracing2 FIXTURES_SETUP tracing2_tool)
add_lavatube_test(trace_test_tracing2_tool_replay COMMAND $<TARGET_FILE:lava-replay> -V tracing_2_tool.api)
set_tests_properties(trace_test_tracing2_tool_replay PROPERTIES FIXTURES_REQUIRED tracing2_tool)
internal_test(tracing_null_memory tracing_null_memory.api)
add_lavatube_test(trace_test_tracing_null_memory_tool COMMAND $<TARGET_FILE:lava-tool> -S tracing_null_memory.api tracing_null_memory_tool.api)
set_tests_properties(trace_test_tracing_null_memory_tool PROPERTIES FIXTURES_REQUIRED tracing_null_memory)
add_lavatube_test(trace_test_2_replay COMMAND $<TARGET_FILE:lava-replay> --heap 0 tracing_2.api)
add_lavatube_test(trace_test_2_dedicbuf1 COMMAND tracing2)
set_tests_properties(trace_test_2_dedicbuf1 PROPERTIES ENVIRONMENT "LAVATUBE_DEDICATED_BUFFER=1")
add_lavatube_test(trace_test_2_chunksize COMMAND tracing2)
set_tests_properties(trace_test_2_chunksize PROPERTIES ENVIRONMENT "LAVATUBE_CHUNK_SIZE=32767")
add_lavatube_test(trace_test_2_virtqueue COMMAND tracing2)
set_tests_properties(trace_test_2_virtqueue PROPERTIES ENVIRONMENT "LAVATUBE_VIRTUAL_QUEUES=1")
add_lavatube_test(trace_test_2_nompwrite COMMAND tracing2)
set_tests_properties(trace_test_2_nompwrite PROPERTIES ENVIRONMENT "LAVATUBE_DISABLE_MULTITHREADED_WRITEOUT=1")
add_lavatube_test(trace_test_2_nompcompress COMMAND tracing2)
set_tests_properties(trace_test_2_nompcompress PROPERTIES ENVIRONMENT "LAVATUBE_DISABLE_MULTITHREADED_COMPRESS=1")
add_lavatube_test(trace_test_2_debug_log COMMAND tracing2)
set_tests_properties(trace_test_2_debug_log PROPERTIES ENVIRONMENT "LAVATUBE_DEBUG=2")

internal_test(tracing3 tracing_3.api)
add_lavatube_test(trace_test_3_replay_mp_cpu COMMAND $<TARGET_FILE:lava-replay> -C -V tracing_3.api)

internal_test(tracing4 tracing_4_q0_m0_F0.api)
add_lavatube_test(trace_test_4_0_0 COMMAND tracing4 -q 0 -m 0)
add_lavatube_test(trace_test_4_1_0 COMMAND tracing4 -q 1 -m 0 -c 5)
add_lavatube_test(trace_test_4_2_0 COMMAND tracing4 -q 2 -m 0)
add_lavatube_test(trace_test_4_3_0 COMMAND tracing4 -q 3 -m 0)
add_lavatube_test(trace_test_4_4_0 COMMAND tracing4 -q 4 -m 0)
add_lavatube_test(trace_test_4_0_1 COMMAND tracing4 -q 0 -m 1 -c 7)
add_lavatube_test(trace_test_4_0_2 COMMAND tracing4 -q 0 -m 0 -f 1)
add_lavatube_test(trace_test_4_0_3 COMMAND tracing4 -q 0 -m 2 -H 0)
add_lavatube_test(trace_test_4_1_1 COMMAND tracing4 -q 1 -m 1)
add_lavatube_test(trace_test_4_2_1 COMMAND tracing4 -q 2 -m 1)
add_lavatube_test(trace_test_4_3_1 COMMAND tracing4 -q 3 -m 1)
add_lavatube_test(trace_test_4_4_1 COMMAND tracing4 -q 4 -m 1)
add_lavatube_test(trace_test_4_1_2 COMMAND tracing4 -q 1 -m 2)
add_lavatube_test(trace_test_4_2_2 COMMAND tracing4 -q 2 -m 2)
add_lavatube_test(trace_test_4_3_2 COMMAND tracing4 -q 3 -m 2)
add_lavatube_test(trace_test_4_4_2 COMMAND tracing4 -q 4 -m 2 -b 1000)
add_lavatube_test(trace_test_4_replay_1 COMMAND $<TARGET_FILE:lava-replay> tracing_4_q1_m1_F0.api)
add_lavatube_test(trace_test_4_replay_2 COMMAND $<TARGET_FILE:lava-replay> tracing_4_q2_m2_F0.api)
add_lavatube_test(trace_test_4_replay_3 COMMAND $<TARGET_FILE:lava-replay> tracing_4_q3_m0_F0.api)
add_lavatube_test(trace_test_4_replay_4 COMMAND $<TARGET_FILE:lava-replay> --no-anisotropy tracing_4_q4_m1_F0.api)
add_lavatube_test(trace_test_4_replay_5 COMMAND $<TARGET_FILE:lava-replay> -B tracing_4_q4_m1_F0.api)
add_lavatube_test(trace_test_4_replay_6 COMMAND $<TARGET_FILE:lava-replay> -w none -B tracing_4_q4_m1_F0.api)
add_lavatube_test(trace_test_4_virtqueue COMMAND tracing4)
set_tests_properties(trace_test_4_virtqueue PROPERTIES ENVIRONMENT "LAVATUBE_DESTINATION=tracing_4_virtqueue;LAVATUBE_VIRTUAL_QUEUES=1")
add_lavatube_test(trace_test_4_virtqueue_replay COMMAND $<TARGET_FILE:lava-replay> tracing_4_virtqueue.api)

internal_test(tracing5 tracing_5.api)
add_lavatube_test(trace_test_5_replay_cpu COMMAND $<TARGET_FILE:lava-replay> -C -V tracing_5.api)

internal_test(tracing6 tracing_6.api)
add_lavatube_test(trace_test_6_replay_cpu COMMAND $<TARGET_FILE:lava-replay> -C -V tracing_6.api)

internal_test(tracing7 tracing_7.api)
add_lavatube_test(trace_test_7_replay_cpu COMMAND $<TARGET_FILE:lava-replay> -C -V tracing_7.api)

internal_test(tracing_dynamic_descriptors tracing_dynamic_descriptors.api)
add_lavatube_test(trace_test_dynamic_descriptors_replay_cpu COMMAND $<TARGET_FILE:lava-replay> -C -V tracing_dynamic_descriptors.api)

internal_test(tracing_remap tracing_remap.api)
add_lavatube_test(trace_test_remap_replay_cpu COMMAND $<TARGET_FILE:lava-replay> -C -V tracing_remap.api)
add_lavatube_test(trace_test_remap_validate COMMAND $<TARGET_FILE:lava-tool> tracing_remap.api)

internal_test(tracing_remap_noncoherent tracing_remap_noncoherent.api)
add_lavatube_test(trace_test_remap_noncoherent_replay_cpu COMMAND $<TARGET_FILE:lava-replay> -C -V tracing_remap_noncoherent.api)
add_lavatube_test(trace_test_remap_noncoherent_validate COMMAND $<TARGET_FILE:lava-tool> tracing_remap_noncoherent.api)

internal_test(tracing_buffers tracing_buffers.api)
add_lavatube_test(trace_test_buffers_replay_cpu COMMAND $<TARGET_FILE:lava-replay> -C -V tracing_buffers.api)
set_tests_properties(trace_test_buffers_replay_cpu PROPERTIES FIXTURES_REQUIRED tracing_buffers)

internal_test(tracing_indexed_draw tracing_indexed_draw.api)

internal_test(tracing_memory tracing_memory.api)
add_test(NAME trace_test_memory_replay_cpu COMMAND ${CMAKE_CURRENT_BINARY_DIR}/lava-replay -C -V tracing_memory.api)
set_tests_properties(trace_test_memory_replay_cpu PROPERTIES FIXTURES_REQUIRED tracing_memory)

internal_test(tracing_alignment tracing_alignment.api)
add_lavatube_test(trace_test_alignment_replay_cpu COMMAND $<TARGET_FILE:lava-replay> -C -V tracing_alignment.api)
set_tests_properties(trace_test_alignment_replay_cpu PROPERTIES FIXTURES_REQUIRED tracing_alignment)

internal_test(tracing_unused tracing_unused.api)

add_executable(tracing_blacklist tests/tracing_blacklist.cpp tests/common.cpp)
target_include_directories(tracing_blacklist ${COMMON_INCLUDE})
target_link_libraries(tracing_blacklist ${COMMON_LIBRARIES} lavatube)
target_compile_options(tracing_blacklist PRIVATE ${COMMON_FLAGS})
add_dependencies(tracing_blacklist sync_generated)
add_lavatube_test(trace_test_tracing_blacklist COMMAND tracing_blacklist)
set_tests_properties(trace_test_tracing_blacklist PROPERTIES ENVIRONMENT "LAVATUBE_BLACKLIST_EXTENSIONS=VK_EXT_debug_utils,VK_ARM_trace_helpers")
set_property(TEST trace_test_tracing_blacklist APPEND PROPERTY FIXTURES_SETUP tracing_blacklist)
add_lavatube_test(trace_test_tracing_blacklist_replay COMMAND lava-replay --skip-missing-input -V tracing_blacklist.api)
set_property(TEST trace_test_tracing_blacklist_replay APPEND PROPERTY FIXTURES_REQUIRED tracing_blacklist)

add_lavatube_test(lava_capture_blacklist_test COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/lava_capture_blacklist.py)

add_executable(write1 tests/write1.cpp)
target_include_directories(write1 ${COMMON_INCLUDE})
target_link_libraries(write1 ${COMMON_LIBRARIES} lavatube)
target_compile_options(write1 PRIVATE ${COMMON_FLAGS})
add_dependencies(write1 sync_generated)
add_lavatube_test(write_test_1 COMMAND write1)

add_executable(write2 tests/write2.cpp)
target_include_directories(write2 ${COMMON_INCLUDE})
target_link_libraries(write2 ${COMMON_LIBRARIES} lavatube)
target_compile_options(write2 PRIVATE ${COMMON_FLAGS})
add_dependencies(write2 sync_generated)
add_lavatube_test(write_test_2 COMMAND write2)

add_executable(write3 tests/write3.cpp)
target_include_directories(write3 ${COMMON_INCLUDE})
target_link_libraries(write3 ${COMMON_LIBRARIES} lavatube)
target_compile_options(write3 PRIVATE ${COMMON_FLAGS})
add_dependencies(write3 sync_generated)
add_lavatube_test(write_test_3 COMMAND write3)

add_executable(read3 tests/read3.cpp)
target_include_directories(read3 ${COMMON_INCLUDE})
target_link_libraries(read3 ${COMMON_LIBRARIES} lavatube)
target_compile_options(read3 PRIVATE ${COMMON_FLAGS})
add_dependencies(read3 sync_generated)
add_lavatube_test(read_test_3 COMMAND read3)
set_property(TEST read_test_3 APPEND PROPERTY DEPENDS write_test_3)

add_executable(write3-2 tests/write3-2.cpp)
target_include_directories(write3-2 ${COMMON_INCLUDE})
target_link_libraries(write3-2 ${COMMON_LIBRARIES} lavatube)
target_compile_options(write3-2 PRIVATE ${COMMON_FLAGS})
add_dependencies(write3-2 sync_generated)
add_lavatube_test(write_test_3-2 COMMAND write3-2)

add_executable(write4 tests/write4.cpp src/filewriter.cpp src/util.cpp src/format_utils.cpp src/android_utils.cpp)
target_include_directories(write4 ${COMMON_INCLUDE})
target_link_libraries(write4 ${MOST_COMMON_LIBRARIES} density LZ4::LZ4)

target_compile_options(write4 PRIVATE ${COMMON_FLAGS})
add_dependencies(write4 sync_generated)
add_lavatube_test(write_test_4 COMMAND write4)

add_executable(read4 tests/read4.cpp src/filereader.cpp src/util.cpp src/format_utils.cpp src/android_utils.cpp)
target_include_directories(read4 ${COMMON_INCLUDE})
target_link_libraries(read4 ${MOST_COMMON_LIBRARIES} density LZ4::LZ4 zipcontainer)

target_compile_options(read4 PRIVATE ${COMMON_FLAGS})
add_dependencies(read4 sync_generated)
add_lavatube_test(read_test_4 COMMAND read4)
set_property(TEST read_test_4 APPEND PROPERTY DEPENDS write_test_4)

add_executable(read_preload tests/read_preload.cpp src/filewriter.cpp src/filereader.cpp src/util.cpp src/format_utils.cpp src/android_utils.cpp)
target_include_directories(read_preload ${COMMON_INCLUDE})
target_link_libraries(read_preload ${MOST_COMMON_LIBRARIES} density LZ4::LZ4 zipcontainer)
target_compile_options(read_preload PRIVATE ${COMMON_FLAGS})
add_dependencies(read_preload sync_generated)
add_lavatube_test(read_test_preload COMMAND read_preload)
set_tests_properties(read_test_preload PROPERTIES TIMEOUT 10)

add_executable(random_access_file_reader_test tests/random_access_file_reader.cpp)
target_include_directories(random_access_file_reader_test ${COMMON_INCLUDE})
target_link_libraries(random_access_file_reader_test ${COMMON_LIBRARIES} lavatube)
target_compile_options(random_access_file_reader_test PRIVATE ${COMMON_FLAGS})
add_dependencies(random_access_file_reader_test sync_generated)
add_lavatube_test(read_test_random_access COMMAND random_access_file_reader_test)
set_tests_properties(read_test_random_access PROPERTIES TIMEOUT 10)

add_executable(large_trace_test tests/large_trace.cpp)
target_include_directories(large_trace_test ${COMMON_INCLUDE})
target_link_libraries(large_trace_test ${COMMON_LIBRARIES} lavatube)
target_compile_options(large_trace_test PRIVATE ${COMMON_FLAGS})
add_dependencies(large_trace_test sync_generated)
add_lavatube_test(large_trace_test COMMAND large_trace_test)
set_tests_properties(large_trace_test PROPERTIES TIMEOUT 10 FIXTURES_SETUP large_trace)

add_executable(write5 tests/write5.cpp src/filewriter.cpp src/filereader.cpp src/util.cpp src/format_utils.cpp src/android_utils.cpp)
target_include_directories(write5 ${COMMON_INCLUDE})
target_link_libraries(write5 ${MOST_COMMON_LIBRARIES} density LZ4::LZ4 zipcontainer)

target_compile_options(write5 PRIVATE ${COMMON_FLAGS})
add_dependencies(write5 sync_generated)
add_lavatube_test(write_test_5 COMMAND write5)

# --- lava-replay ---

set(LAVA_REPLAY_SOURCES
	src/replay.cpp
	src/replay_entry.h
	src/replay_diagnostics.cpp
	src/replay_diagnostics.h
	src/trace_metadata.cpp
	src/trace_metadata.h
	src/system_log.cpp
	src/system_log.h
	src/aftermath.cpp
	src/aftermath.h
)

add_executable(lava-replay src/replay_main.cpp ${LAVA_REPLAY_SOURCES})
target_include_directories(lava-replay ${COMMON_INCLUDE})
target_link_libraries(lava-replay ${COMMON_LIBRARIES} lavatube)
target_compile_options(lava-replay PRIVATE ${COMMON_FLAGS})
if(NSIGHT_AFTERMATH_SDK_ROOT)
	set(NSIGHT_AFTERMATH_INCLUDE_DIR "${NSIGHT_AFTERMATH_SDK_ROOT}/include")
	if(CMAKE_SIZEOF_VOID_P EQUAL 8)
		set(NSIGHT_AFTERMATH_LIBRARY "${NSIGHT_AFTERMATH_SDK_ROOT}/lib/x64/libGFSDK_Aftermath_Lib.x64.so")
	else()
		set(NSIGHT_AFTERMATH_LIBRARY "${NSIGHT_AFTERMATH_SDK_ROOT}/lib/x86/libGFSDK_Aftermath_Lib.x86.so")
	endif()
	if(NOT EXISTS "${NSIGHT_AFTERMATH_INCLUDE_DIR}/GFSDK_Aftermath_GpuCrashDump.h")
		message(FATAL_ERROR "NSIGHT_AFTERMATH_SDK_ROOT does not contain the Nsight Aftermath headers: ${NSIGHT_AFTERMATH_SDK_ROOT}")
	endif()
	if(NOT EXISTS "${NSIGHT_AFTERMATH_LIBRARY}")
		message(FATAL_ERROR "NSIGHT_AFTERMATH_SDK_ROOT does not contain the Nsight Aftermath library: ${NSIGHT_AFTERMATH_LIBRARY}")
	endif()
	target_compile_definitions(lava-replay PRIVATE LAVATUBE_USE_NSIGHT_AFTERMATH=1)
	target_include_directories(lava-replay PRIVATE "${NSIGHT_AFTERMATH_INCLUDE_DIR}")
	target_link_libraries(lava-replay "${NSIGHT_AFTERMATH_LIBRARY}")
	get_filename_component(NSIGHT_AFTERMATH_LIBRARY_DIR "${NSIGHT_AFTERMATH_LIBRARY}" DIRECTORY)
	set_property(TARGET lava-replay APPEND PROPERTY BUILD_RPATH "${NSIGHT_AFTERMATH_LIBRARY_DIR}")
	set_property(TARGET lava-replay APPEND PROPERTY INSTALL_RPATH "${NSIGHT_AFTERMATH_LIBRARY_DIR}")
	message(STATUS "Nsight Aftermath enabled for lava-replay: ${NSIGHT_AFTERMATH_SDK_ROOT}")
else()
	message(STATUS "Nsight Aftermath disabled; set NSIGHT_AFTERMATH_SDK_ROOT to enable it")
endif()
add_dependencies(lava-replay sync_generated)

add_executable(android_replay_args_test tests/android_replay_args.cpp src/android_replay_args.cpp src/android_replay_args.h)
target_include_directories(android_replay_args_test PRIVATE ${SRC_ROOT}/src)
target_compile_options(android_replay_args_test PRIVATE ${COMMON_FLAGS})
add_lavatube_test(android_replay_args_test COMMAND android_replay_args_test)
add_test(NAME android_replay_launcher_test COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/lava_replay_android.py)

add_executable(usbconnection tests/usbconnection.cpp)
target_include_directories(usbconnection PRIVATE ${SRC_ROOT}/src)
target_compile_options(usbconnection PRIVATE ${COMMON_FLAGS})

if(ANDROID)
	set(ANDROID_NATIVE_APP_GLUE_DIR "${ANDROID_NDK}/sources/android/native_app_glue")
	add_library(lavatube_native_app_glue STATIC "${ANDROID_NATIVE_APP_GLUE_DIR}/android_native_app_glue.c")
	target_include_directories(lavatube_native_app_glue PUBLIC "${ANDROID_NATIVE_APP_GLUE_DIR}")
	set_target_properties(lavatube_native_app_glue PROPERTIES POSITION_INDEPENDENT_CODE ON)

	add_library(lava-replay-android SHARED
		src/replay_android.cpp
		src/android_replay_args.cpp
		src/android_replay_args.h
		${LAVA_REPLAY_SOURCES}
	)
	target_include_directories(lava-replay-android ${COMMON_INCLUDE} PRIVATE "${ANDROID_NATIVE_APP_GLUE_DIR}")
	target_link_libraries(lava-replay-android ${COMMON_LIBRARIES} lavatube lavatube_native_app_glue)
	target_compile_options(lava-replay-android PRIVATE ${COMMON_FLAGS})
	target_link_options(lava-replay-android PRIVATE "-uANativeActivity_onCreate" "-Wl,-z,max-page-size=16384")
	set_target_properties(lava-replay-android PROPERTIES OUTPUT_NAME lava-replay)
	add_dependencies(lava-replay-android sync_generated)
endif()
add_lavatube_test(replayer_info COMMAND lava-replay -i tracing_2.api)
set_tests_properties(replayer_info PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(replayer_vulkan_demo COMMAND lava-replay -B -w none ${PROJECT_SOURCE_DIR}/traces/demo_computeraytracing.api)
add_lavatube_test(replayer_vulkan_demo2 COMMAND lava-replay -B -w none -f 10 20 ${PROJECT_SOURCE_DIR}/traces/demo_computeraytracing.api)
add_lavatube_test(replayer_samples COMMAND lava-replay -B -w none -f 4 6 ${PROJECT_SOURCE_DIR}/traces/sample_descriptor_indexing.api)
add_lavatube_test(replayer_vkcube COMMAND lava-replay -B -w none -f 5 9 ${PROJECT_SOURCE_DIR}/traces/lunarg_vkcube_xcb.api)
add_lavatube_test(replayer_vulkan_demo_cpu COMMAND lava-replay -C -B -w none ${PROJECT_SOURCE_DIR}/traces/demo_computeraytracing.api)
add_lavatube_test(replayer_samples_cpu COMMAND lava-replay -C -B -w none ${PROJECT_SOURCE_DIR}/traces/sample_descriptor_indexing.api)
add_lavatube_test(replayer_vkcube_cpu COMMAND lava-replay -C -B -w none ${PROJECT_SOURCE_DIR}/traces/lunarg_vkcube_xlib.api)
# -p/--preload, --frames, and --allow-stalls coverage
add_lavatube_test(replayer_samples_preload0 COMMAND lava-replay -B -w none -p 0 ${PROJECT_SOURCE_DIR}/traces/sample_descriptor_indexing.api)
add_lavatube_test(replayer_vkcube_preload0 COMMAND lava-replay -B -w none -p 0 ${PROJECT_SOURCE_DIR}/traces/lunarg_vkcube_wayland.api)
add_lavatube_test(replayer_samples_frames_preload0 COMMAND lava-replay -B -w none -f 4 6 -p 0 ${PROJECT_SOURCE_DIR}/traces/sample_descriptor_indexing.api)
add_lavatube_test(replayer_vkcube_frames_preload0 COMMAND lava-replay -B -w none -f 5 9 -p 0 ${PROJECT_SOURCE_DIR}/traces/lunarg_vkcube_xcb.api)
add_lavatube_test(replayer_demo_frames_preload0 COMMAND lava-replay -B -w none -f 10 20 -p 0 ${PROJECT_SOURCE_DIR}/traces/demo_computeraytracing.api)
add_lavatube_test(replayer_demo_frames_preload1 COMMAND lava-replay -B -w none -f 10 20 -p 1 ${PROJECT_SOURCE_DIR}/traces/demo_computeraytracing.api)
add_lavatube_test(replayer_samples_frames_nostalls COMMAND lava-replay -B -w none -f 4 6 -p 1 ${PROJECT_SOURCE_DIR}/traces/sample_descriptor_indexing.api)
set_tests_properties(replayer_samples_frames_nostalls PROPERTIES ENVIRONMENT "LAVATUBE_ALLOW_STALLS=0")
if(NOT ANDROID)
add_lavatube_test(trace_test_1_0_replay_preload0 COMMAND lava-replay --skip-missing-input -p 0 tracing_1_2_0.api)
set_tests_properties(trace_test_1_0_replay_preload0 PROPERTIES FIXTURES_REQUIRED tracing1 SKIP_RETURN_CODE 77)
endif()
add_lavatube_test(replayer_samples_screenshot0 COMMAND lava-replay -C -w none --screenshots 0 ${PROJECT_SOURCE_DIR}/traces/sample_descriptor_indexing.api)
set_tests_properties(replayer_samples_screenshot0 PROPERTIES FIXTURES_SETUP ReplayScreenshot0 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
add_lavatube_test(replayer_samples_screenshot0_validate COMMAND check_png screenshot_frame_0.png)
set_tests_properties(replayer_samples_screenshot0_validate PROPERTIES FIXTURES_REQUIRED ReplayScreenshot0 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
add_lavatube_test(replayer_samples_screenshot7 COMMAND lava-replay -C -w none -f 4 6 --screenshots 5 ${PROJECT_SOURCE_DIR}/traces/sample_descriptor_indexing.api)
set_tests_properties(replayer_samples_screenshot7 PROPERTIES FIXTURES_SETUP ReplayScreenshot7 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
add_lavatube_test(replayer_samples_screenshot7_validate COMMAND check_png screenshot_frame_5.png)
set_tests_properties(replayer_samples_screenshot7_validate PROPERTIES FIXTURES_REQUIRED ReplayScreenshot7 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
add_lavatube_test(replayer_samples_screenshot_prefix COMMAND lava-replay -C -w none --screenshots 0 --screenshot-prefix capture_ ${PROJECT_SOURCE_DIR}/traces/sample_descriptor_indexing.api)
set_tests_properties(replayer_samples_screenshot_prefix PROPERTIES FIXTURES_SETUP ReplayScreenshotPrefix WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
add_lavatube_test(replayer_samples_screenshot_prefix_validate COMMAND check_png capture_0.png)
set_tests_properties(replayer_samples_screenshot_prefix_validate PROPERTIES FIXTURES_REQUIRED ReplayScreenshotPrefix WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
if(NOT ANDROID)
	add_lavatube_test(replayer_samples_screenshot_metadata
		COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/check_screenshot_metadata.py
			capture_0.png 0 vkQueuePresentKHR swapchain)
	set_tests_properties(replayer_samples_screenshot_metadata PROPERTIES
		FIXTURES_REQUIRED ReplayScreenshotPrefix WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
	add_lavatube_test(replayer_samples_screenshot_metadata_frame_range
		COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/check_screenshot_metadata.py
			screenshot_frame_5.png 5 vkQueuePresentKHR swapchain)
	set_tests_properties(replayer_samples_screenshot_metadata_frame_range PROPERTIES
		FIXTURES_REQUIRED ReplayScreenshot7 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
endif()
add_lavatube_test(replayer_screenshot_invalid_spec COMMAND lava-replay --screenshots 4-2)
set_tests_properties(replayer_screenshot_invalid_spec PROPERTIES WILL_FAIL TRUE)
add_lavatube_test(replayer_screenshot_blackhole_rejected COMMAND lava-replay -C -B -w none --screenshots 0 ${PROJECT_SOURCE_DIR}/traces/sample_descriptor_indexing.api)
set_tests_properties(replayer_screenshot_blackhole_rejected PROPERTIES WILL_FAIL TRUE)
add_lavatube_test(replayer_screenshot_prefix_requires_screenshots COMMAND lava-replay --screenshot-prefix capture_)
set_tests_properties(replayer_screenshot_prefix_requires_screenshots PROPERTIES WILL_FAIL TRUE)
install(TARGETS lava-replay RUNTIME)

# --- lava-tool ---

file(REMOVE "log.txt")
add_executable(lava-tool src/tool.cpp)
target_include_directories(lava-tool ${COMMON_INCLUDE})
target_link_libraries(lava-tool ${COMMON_LIBRARIES} lavatube)
target_compile_options(lava-tool PRIVATE ${COMMON_FLAGS})
add_dependencies(lava-tool sync_generated)
add_lavatube_test(trace_test_tracing1_tool_rewrite
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_TOOL=$<TARGET_FILE:lava-tool>
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tracing_1_1.api
		-DOUTPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tracing_1_1_tool_rewrite.api
		-P ${PROJECT_SOURCE_DIR}/tests/lava_tool_rewrite.cmake)
add_lavatube_test(lava_tool_space_usage
	COMMAND $<TARGET_FILE:lava-tool> --space-usage ${PROJECT_SOURCE_DIR}/traces/sample_texture_mipmap_generation.api)
add_lavatube_test(lava_tool_space_usage_tsv
	COMMAND $<TARGET_FILE:lava-tool> --space-usage --tsv ${PROJECT_SOURCE_DIR}/traces/sample_texture_mipmap_generation.api)
add_lavatube_test(lava_tool_image_usage
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_TOOL=$<TARGET_FILE:lava-tool>
		-DINPUT_TRACE=${PROJECT_SOURCE_DIR}/traces/sample_texture_mipmap_generation.api
		-DIMAGE_USAGE_OPTION=--image-usage
		-P ${PROJECT_SOURCE_DIR}/tests/lava_tool_image_usage.cmake)
add_lavatube_test(lava_tool_image_usage_short_tsv
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_TOOL=$<TARGET_FILE:lava-tool>
		-DINPUT_TRACE=${PROJECT_SOURCE_DIR}/traces/sample_texture_mipmap_generation.api
		-DIMAGE_USAGE_OPTION=-iu
		-DOUTPUT_TSV=ON
		-P ${PROJECT_SOURCE_DIR}/tests/lava_tool_image_usage.cmake)
install(TARGETS lava-tool RUNTIME)

# --- lava-gfxr-import ---

if(NOT ANDROID)
	if(GFXRECON_VULKAN_API_READER_LIBRARY)
		get_filename_component(GFXRECON_VULKAN_API_READER_LIBRARY
			"${GFXRECON_VULKAN_API_READER_LIBRARY}" ABSOLUTE BASE_DIR "${CMAKE_BINARY_DIR}")
		if(NOT EXISTS "${GFXRECON_VULKAN_API_READER_LIBRARY}")
			message(FATAL_ERROR "GFXReconstruct Vulkan API reader library does not exist: ${GFXRECON_VULKAN_API_READER_LIBRARY}")
		endif()

		get_filename_component(GFXRECON_VULKAN_API_READER_LIBRARY_DIR
			"${GFXRECON_VULKAN_API_READER_LIBRARY}" DIRECTORY)
		find_path(GFXRECON_VULKAN_API_READER_INCLUDE_DIR
			NAMES decode/vulkan_api_call_reader.h
			HINTS
				"${GFXRECON_VULKAN_API_READER_LIBRARY_DIR}/.."
				"${GFXRECON_VULKAN_API_READER_LIBRARY_DIR}/../../.."
			PATH_SUFFIXES include framework)
		if(NOT GFXRECON_VULKAN_API_READER_INCLUDE_DIR)
			message(FATAL_ERROR "Could not find decode/vulkan_api_call_reader.h for GFXReconstruct Vulkan API reader library: ${GFXRECON_VULKAN_API_READER_LIBRARY}")
		endif()

		add_library(GFXReconstruct::vulkan_api_reader SHARED IMPORTED)
		set_target_properties(GFXReconstruct::vulkan_api_reader PROPERTIES
			IMPORTED_LOCATION "${GFXRECON_VULKAN_API_READER_LIBRARY}"
			INTERFACE_COMPILE_DEFINITIONS GFXRECON_VULKAN_API_READER_SHARED
			INTERFACE_INCLUDE_DIRECTORIES "${GFXRECON_VULKAN_API_READER_INCLUDE_DIR}")
		message(STATUS "Using GFXReconstruct Vulkan API reader: ${GFXRECON_VULKAN_API_READER_LIBRARY}")
	else()
		find_package(GFXReconstructVulkanApiReader CONFIG QUIET)
	endif()
	if(TARGET GFXReconstruct::vulkan_api_reader)
		add_executable(lava-gfxr-import src/gfxreconstruct_import.cpp)
		target_include_directories(lava-gfxr-import ${COMMON_INCLUDE})
		target_link_libraries(lava-gfxr-import ${COMMON_LIBRARIES} lavatube GFXReconstruct::vulkan_api_reader)
		target_compile_options(lava-gfxr-import PRIVATE ${COMMON_FLAGS})
		add_dependencies(lava-gfxr-import sync_generated)

		function(gfxr_import_replay_test name screenshot_frame)
			set(test_prefix "gfxr_import_${name}")
			set(imported_trace "${CMAKE_CURRENT_BINARY_DIR}/${test_prefix}.api")
			set(reference_prefix "${CMAKE_CURRENT_BINARY_DIR}/${test_prefix}_reference_")
			set(imported_prefix "${CMAKE_CURRENT_BINARY_DIR}/${test_prefix}_imported_")

			add_lavatube_test(${test_prefix}_cleanup COMMAND ${CMAKE_COMMAND} -E rm -f
				${imported_trace} ${reference_prefix}${screenshot_frame}.png ${imported_prefix}${screenshot_frame}.png)
			set_tests_properties(${test_prefix}_cleanup PROPERTIES FIXTURES_SETUP ${test_prefix}_clean)

			add_lavatube_test(${test_prefix}_convert
				COMMAND $<TARGET_FILE:lava-gfxr-import>
					${PROJECT_SOURCE_DIR}/traces/${name}.gfxr ${imported_trace})
			set_tests_properties(${test_prefix}_convert PROPERTIES
				FIXTURES_REQUIRED ${test_prefix}_clean
				FIXTURES_SETUP ${test_prefix}_trace)

			add_lavatube_test(${test_prefix}_reference_replay
				COMMAND $<TARGET_FILE:lava-replay> -G -w none --screenshots ${screenshot_frame}
					--screenshot-prefix ${reference_prefix} ${PROJECT_SOURCE_DIR}/traces/${name}.api)
			set_tests_properties(${test_prefix}_reference_replay PROPERTIES
				FIXTURES_REQUIRED ${test_prefix}_clean
				FIXTURES_SETUP ${test_prefix}_reference
				RESOURCE_LOCK gfxr_import_replay_gpu)

			add_lavatube_test(${test_prefix}_imported_replay
				COMMAND $<TARGET_FILE:lava-replay> -G -w none --screenshots ${screenshot_frame}
					--screenshot-prefix ${imported_prefix} ${imported_trace})
			set_tests_properties(${test_prefix}_imported_replay PROPERTIES
				FIXTURES_REQUIRED ${test_prefix}_trace
				FIXTURES_SETUP ${test_prefix}_imported
				RESOURCE_LOCK gfxr_import_replay_gpu)

			add_lavatube_test(${test_prefix}_compare COMMAND $<TARGET_FILE:check_png>
				${reference_prefix}${screenshot_frame}.png --compare ${imported_prefix}${screenshot_frame}.png)
			set_tests_properties(${test_prefix}_compare PROPERTIES
				FIXTURES_REQUIRED "${test_prefix}_reference;${test_prefix}_imported")
		endfunction()

		gfxr_import_replay_test(demo_triangle 3)
		gfxr_import_replay_test(demo_bloom 3)
		set(GFXR_PUSH_DESCRIPTOR_TRACE ${CMAKE_CURRENT_BINARY_DIR}/gfxr_import_demo_pushdescriptors.api)
		add_lavatube_test(gfxr_import_demo_pushdescriptors_cleanup
			COMMAND ${CMAKE_COMMAND} -E rm -f ${GFXR_PUSH_DESCRIPTOR_TRACE})
		set_tests_properties(gfxr_import_demo_pushdescriptors_cleanup PROPERTIES
			FIXTURES_SETUP gfxr_import_demo_pushdescriptors_clean)
		add_lavatube_test(gfxr_import_demo_pushdescriptors_convert
			COMMAND $<TARGET_FILE:lava-gfxr-import>
				${PROJECT_SOURCE_DIR}/traces/demo_pushdescriptors.gfxr ${GFXR_PUSH_DESCRIPTOR_TRACE})
		set_tests_properties(gfxr_import_demo_pushdescriptors_convert PROPERTIES
			FIXTURES_REQUIRED gfxr_import_demo_pushdescriptors_clean
			FIXTURES_SETUP gfxr_import_demo_pushdescriptors_trace)
		add_lavatube_test(gfxr_import_demo_pushdescriptors_replay
			COMMAND $<TARGET_FILE:lava-replay> -V -w none ${GFXR_PUSH_DESCRIPTOR_TRACE})
		set_tests_properties(gfxr_import_demo_pushdescriptors_replay PROPERTIES
			FIXTURES_REQUIRED gfxr_import_demo_pushdescriptors_trace)
		install(TARGETS lava-gfxr-import RUNTIME)
	else()
		message(STATUS "GFXReconstruct Vulkan API reader not found; lava-gfxr-import will not be built")
	endif()
endif()

# --- lava-print ---

add_executable(lava-print src/print.cpp)
target_include_directories(lava-print ${COMMON_INCLUDE})
target_link_libraries(lava-print ${COMMON_LIBRARIES} lavatube)
target_compile_options(lava-print PRIVATE ${COMMON_FLAGS})
add_dependencies(lava-print sync_generated)
add_lavatube_test(opencl_capture_print_test
	COMMAND ${CMAKE_COMMAND}
		-DOPENCL_LAYER_TEST=$<TARGET_FILE:opencl_layer_test>
		-DOPENCL_LAYER=$<TARGET_FILE:VkLayer_lavatube>
		-DLAVA_PRINT=$<TARGET_FILE:lava-print>
		-DTRACE=${CMAKE_CURRENT_BINARY_DIR}/opencl_capture_print_test.api
		-P ${PROJECT_SOURCE_DIR}/tests/opencl_capture_print_test.cmake)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
	add_lavatube_test(opencl_buffer_replay_test
		COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/opencl_buffer_replay.py
			${PROJECT_SOURCE_DIR}/scripts/lava-capture.py $<TARGET_FILE_DIR:VkLayer_lavatube>
			$<TARGET_FILE:lava-print> $<TARGET_FILE:lava-replay>)
	set_tests_properties(opencl_buffer_replay_test PROPERTIES SKIP_RETURN_CODE 77)
	add_lavatube_test(opencl_kernel_replay_test
		COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/opencl_buffer_replay.py --kernel
			${PROJECT_SOURCE_DIR}/scripts/lava-capture.py $<TARGET_FILE_DIR:VkLayer_lavatube>
			$<TARGET_FILE:lava-print> $<TARGET_FILE:lava-replay>)
	set_tests_properties(opencl_kernel_replay_test PROPERTIES SKIP_RETURN_CODE 77)
endif()
add_executable(lava-print-fast src/print_fast.cpp)
target_include_directories(lava-print-fast ${COMMON_INCLUDE})
target_link_libraries(lava-print-fast ${COMMON_LIBRARIES} lavatube)
target_compile_options(lava-print-fast PRIVATE ${COMMON_FLAGS})
add_dependencies(lava-print-fast sync_generated)
add_lavatube_test(lava_print_large_trace_isolated_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/large_trace.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_large_trace_isolated.ndjson
		-DSELECT=500
		-DEXPECT_FRAME=0
		-DEXPECT_INDEX=500
		-DEXPECT_NAME=thread_barrier
		-DEXPECT_THREAD=0
		-DEXPECT_COUNT=1
		-DISOLATED=ON
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
set_tests_properties(lava_print_large_trace_isolated_ndjson PROPERTIES FIXTURES_REQUIRED large_trace)
add_lavatube_test(lava_print_fast_large_trace_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print-fast>
		-DREFERENCE_LAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/large_trace.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_fast_large_trace.ndjson
		-DTHREAD=0
		-DSELECT=500
		-DEXPECT_FRAME=0
		-DEXPECT_INDEX=500
		-DEXPECT_NAME=thread_barrier
		-DEXPECT_THREAD=0
		-DEXPECT_COUNT=1
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
set_tests_properties(lava_print_fast_large_trace_ndjson PROPERTIES FIXTURES_REQUIRED large_trace)
add_lavatube_test(lava_print_fast_large_trace_full_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print-fast>
		-DREFERENCE_LAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/large_trace.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_fast_large_trace_full.ndjson
		-DTHREAD=0
		-DEXPECT_FRAME=0
		-DEXPECT_NAME=thread_barrier
		-DEXPECT_THREAD=0
		-DEXPECT_COUNT=512
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
set_tests_properties(lava_print_fast_large_trace_full_ndjson PROPERTIES FIXTURES_REQUIRED large_trace)
add_lavatube_test(lava_print_tracing2_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_tracing2.ndjson
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
set_tests_properties(lava_print_tracing2_ndjson PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(lava_print_tracing2_select0_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_tracing2_select0.ndjson
		-DSELECT=0
		-DEXPECT_INDEX=0
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
set_tests_properties(lava_print_tracing2_select0_ndjson PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(lava_print_tracing2_isolated_barrier_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_tracing2_isolated_barrier.ndjson
		-DSELECT=0
		-DEXPECT_INDEX=0
		-DEXPECT_THREAD_BARRIER_PARAMS=1
		-DISOLATED=ON
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
set_tests_properties(lava_print_tracing2_isolated_barrier_ndjson PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(lava_print_tracing2_isolated_buffer_update_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_tracing2_isolated_buffer_update.ndjson
		-DSELECT=69
		-DEXPECT_INDEX=69
		-DEXPECT_NAME=legacy_buffer_update
		-DISOLATED=ON
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
set_tests_properties(lava_print_tracing2_isolated_buffer_update_ndjson PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(lava_print_tracing2_isolated_api_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_tracing2_isolated_api.ndjson
		-DSELECT=4
		-DEXPECT_INDEX=4
		-DEXPECT_NAME=vkEnumeratePhysicalDevices
		-DISOLATED=ON
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
set_tests_properties(lava_print_tracing2_isolated_api_ndjson PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(lava_print_fast_tracing2_api_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print-fast>
		-DREFERENCE_LAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_fast_tracing2_api.ndjson
		-DTHREAD=0
		-DSELECT=4
		-DEXPECT_INDEX=4
		-DEXPECT_NAME=vkEnumeratePhysicalDevices
		-DISOLATED_REFERENCE=ON
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
set_tests_properties(lava_print_fast_tracing2_api_ndjson PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(lava_print_fast_tracing2_buffer_update_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print-fast>
		-DREFERENCE_LAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_fast_tracing2_buffer_update.ndjson
		-DTHREAD=0
		-DSELECT=69
		-DEXPECT_INDEX=69
		-DEXPECT_NAME=legacy_buffer_update
		-DISOLATED_REFERENCE=ON
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
set_tests_properties(lava_print_fast_tracing2_buffer_update_ndjson PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(lava_print_vkcube_isolated_lifecycle_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${PROJECT_SOURCE_DIR}/traces/lunarg_vkcube_xcb.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_vkcube_isolated_lifecycle.ndjson
		-DSELECT=2,49,61
		-DEXPECT_PAIRS=2:0,49:0,61:0
		-DISOLATED=ON
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
add_lavatube_test(lava_print_vkcube_isolated_frame_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${PROJECT_SOURCE_DIR}/traces/lunarg_vkcube_xcb.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_vkcube_isolated_frame.ndjson
		-DSELECT=137
		-DFRAME_START=1
		-DFRAME_END=1
		-DEXPECT_INDEX=137
		-DEXPECT_NAME=vkWaitForFences
		-DEXPECT_FRAME=1
		-DISOLATED=ON
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
add_lavatube_test(lava_print_fast_vkcube_legacy_frame_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print-fast>
		-DREFERENCE_LAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${PROJECT_SOURCE_DIR}/traces/lunarg_vkcube_xcb.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_fast_vkcube_legacy_frame.ndjson
		-DTHREAD=0
		-DSELECT=137
		-DFRAME_START=1
		-DFRAME_END=1
		-DEXPECT_INDEX=137
		-DEXPECT_NAME=vkWaitForFences
		-DEXPECT_FRAME=1
		-DISOLATED_REFERENCE=ON
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
add_lavatube_test(lava_print_tracing2_select_list_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_tracing2_select_list.ndjson
		-DSELECT=0,1
		-DEXPECT_PAIRS=0:0,1:0
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
set_tests_properties(lava_print_tracing2_select_list_ndjson PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(lava_print_tracing2_thread_select_list_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_tracing2_thread_select_list.ndjson
		-DTHREAD=0
		-DSELECT=0,1
		-DEXPECT_PAIRS=0:0,1:0
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
set_tests_properties(lava_print_tracing2_thread_select_list_ndjson PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(lava_print_tracing2_thread0_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_tracing2_thread0.ndjson
		-DTHREAD=0
		-DEXPECT_THREAD=0
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
set_tests_properties(lava_print_tracing2_thread0_ndjson PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(lava_print_tracing2_max1_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_tracing2_max1.ndjson
		-DMAX=1
		-DEXPECT_COUNT=1
		-DEXPECT_THREAD_BARRIER_PARAMS=1
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
set_tests_properties(lava_print_tracing2_max1_ndjson PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(lava_print_vkcube_frame2_ndjson
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_PRINT=$<TARGET_FILE:lava-print>
		-DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE}
		-DINPUT_TRACE=${PROJECT_SOURCE_DIR}/traces/lunarg_vkcube_xcb.api
		-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/lava_print_vkcube_frame2.ndjson
		-DFRAME_START=2
		-DFRAME_END=2
		-DEXPECT_FRAME=2
		-P ${PROJECT_SOURCE_DIR}/tests/lava_print_ndjson.cmake)
add_lavatube_test(lava_print_skip_missing COMMAND lava-print --skip-missing-input does_not_exist.api)
set_tests_properties(lava_print_skip_missing PROPERTIES SKIP_RETURN_CODE 77)
install(TARGETS lava-print lava-print-fast RUNTIME)

# --- lava-cli ---

if(NOT ANDROID)
add_executable(lava-cli src/cli.cpp)
target_include_directories(lava-cli ${COMMON_INCLUDE})
target_link_libraries(lava-cli ${COMMON_LIBRARIES} lavatube re2)
target_compile_options(lava-cli PRIVATE ${COMMON_FLAGS})
add_dependencies(lava-cli sync_generated)
install(TARGETS lava-cli RUNTIME)

add_lavatube_test(lava_cli_info_trace
	COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/lava_cli_info_trace.py
		$<TARGET_FILE:lava-replay>
		$<TARGET_FILE:lava-cli>
		${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api)
set_tests_properties(lava_cli_info_trace PROPERTIES FIXTURES_REQUIRED tracing_2 TIMEOUT 40)
add_lavatube_test(lava_cli_self_test
	COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/lava_cli_self_test.py
		$<TARGET_FILE:lava-replay>
		$<TARGET_FILE:lava-cli>
		${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api)
set_tests_properties(lava_cli_self_test PROPERTIES FIXTURES_REQUIRED tracing2 TIMEOUT 40)
add_lavatube_test(lava_cli_startup_test
	COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/lava_cli_startup_test.py
		$<TARGET_FILE:lava-replay>
		$<TARGET_FILE:lava-cli>
		${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api)
set_tests_properties(lava_cli_startup_test PROPERTIES FIXTURES_REQUIRED tracing2 TIMEOUT 60)
add_lavatube_test(lava_cli_error_pause_test
	COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/lava_cli_error_pause_test.py
		$<TARGET_FILE:lava-replay>
		$<TARGET_FILE:lava-cli>
		${CMAKE_CURRENT_BINARY_DIR}/tracing_injected_queue_sync.api)
set_tests_properties(lava_cli_error_pause_test PROPERTIES FIXTURES_REQUIRED tracing_injected_queue_sync TIMEOUT 120)
add_lavatube_test(lava_cli_save_buffer_test
	COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/lava_cli_save_buffer_test.py
		$<TARGET_FILE:lava-replay>
		$<TARGET_FILE:lava-cli>
		${CMAKE_CURRENT_BINARY_DIR}/tracing_cli_save_buffer.api)
set_tests_properties(lava_cli_save_buffer_test PROPERTIES FIXTURES_REQUIRED tracing_cli_save_buffer TIMEOUT 120)
	set(LAVATUBE_CHAMELEON_DEVICE_FAULT_GPU_PATH "${PROJECT_SOURCE_DIR}/external/tracetooltests/share/chameleon/devices/Mali-G1-Ultra")
	add_lavatube_test(lava_cli_chameleon_device_loss_test
		COMMAND ${PROJECT_SOURCE_DIR}/cmake/run_if_exists.sh
			${CMAKE_CURRENT_BINARY_DIR}/tracetooltests/chameleon_icd.json
			${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/lava_cli_error_pause_test.py
			$<TARGET_FILE:lava-replay>
			$<TARGET_FILE:lava-cli>
			${CMAKE_CURRENT_BINARY_DIR}/tracing_device_loss.api
			--chameleon-device-loss)
	set_tests_properties(lava_cli_chameleon_device_loss_test PROPERTIES
		FIXTURES_REQUIRED tracing_device_loss
		ENVIRONMENT "VK_DRIVER_FILES=${CMAKE_CURRENT_BINARY_DIR}/tracetooltests/chameleon_icd.json;CHAMELEON_GPU=${LAVATUBE_CHAMELEON_DEVICE_FAULT_GPU_PATH};CHAMELEON_DEVICE_LOST_AT_SUBMIT=1"
		SKIP_RETURN_CODE 77
		TIMEOUT 60
		LABELS "chameleon;icd;lavatube")
add_lavatube_test(lava_cli_log_test
	COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/lava_cli_log_test.py
		$<TARGET_FILE:lava-replay>
		$<TARGET_FILE:lava-cli>
		${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api)
set_tests_properties(lava_cli_log_test PROPERTIES FIXTURES_REQUIRED tracing_2 TIMEOUT 60)
add_lavatube_test(lava_cli_syslog_test
	COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/lava_cli_syslog_test.py
		$<TARGET_FILE:lava-replay>
		$<TARGET_FILE:lava-cli>
		${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api)
set_tests_properties(lava_cli_syslog_test PROPERTIES FIXTURES_REQUIRED tracing_2 TIMEOUT 60)
endif()

# --- lava-agent and lava-tui ---

if(NOT ANDROID)
add_executable(lava-agent
	src/agent.cpp
	src/agent_runtime.cpp
	src/agent_runtime.h
	src/agent_tools.cpp
	src/agent_tools.h
	src/llm_usage.cpp
	src/llm_usage.h
	src/trace_metadata.cpp
	src/trace_metadata.h
)
target_include_directories(lava-agent ${COMMON_INCLUDE})
target_link_libraries(lava-agent ${COMMON_LIBRARIES} lavatube CURL::libcurl)
target_compile_options(lava-agent PRIVATE ${COMMON_FLAGS})
add_dependencies(lava-agent sync_generated)
install(TARGETS lava-agent RUNTIME)
add_lavatube_test(lava_agent_test
	COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/lava_agent_test.py
		$<TARGET_FILE:lava-agent>
		$<TARGET_FILE:lava-replay>
		$<TARGET_FILE:lava-cli>
		${CMAKE_CURRENT_BINARY_DIR}/tracing_2.api)
set_tests_properties(lava_agent_test PROPERTIES FIXTURES_REQUIRED tracing_2 TIMEOUT 60)

add_executable(lava-tui
	src/tui.cpp
	src/tui_app.cpp
	src/tui_app.h
	src/tui_llm_client.cpp
	src/tui_llm_client.h
	src/tui_llm_router.cpp
	src/tui_llm_router.h
	src/tui_trace_tools.cpp
	src/tui_trace_tools.h
	src/llm_usage.cpp
	src/llm_usage.h
	src/trace_metadata.cpp
	src/trace_metadata.h
)
target_include_directories(lava-tui ${COMMON_INCLUDE})
target_link_libraries(lava-tui ${COMMON_LIBRARIES} lavatube ftxui::component CURL::libcurl)
target_compile_options(lava-tui PRIVATE ${COMMON_FLAGS})
add_dependencies(lava-tui sync_generated)
install(TARGETS lava-tui RUNTIME)

add_executable(tui_trace_tools_test tests/tui_trace_tools.cpp src/tui_trace_tools.cpp src/tui_trace_tools.h src/trace_metadata.cpp src/trace_metadata.h)
target_include_directories(tui_trace_tools_test ${COMMON_INCLUDE})
target_link_libraries(tui_trace_tools_test ${COMMON_LIBRARIES} lavatube)
target_compile_options(tui_trace_tools_test PRIVATE ${COMMON_FLAGS})
add_dependencies(tui_trace_tools_test sync_generated)
add_lavatube_test(tui_trace_tools_test COMMAND tui_trace_tools_test)

add_executable(tui_llm_router_test
	tests/tui_llm_router.cpp
	src/tui_llm_client.cpp
	src/tui_llm_client.h
	src/tui_llm_router.cpp
	src/tui_llm_router.h
	src/tui_trace_tools.cpp
	src/tui_trace_tools.h
	src/llm_usage.cpp
	src/llm_usage.h
	src/trace_metadata.cpp
	src/trace_metadata.h
)
target_include_directories(tui_llm_router_test ${COMMON_INCLUDE})
target_link_libraries(tui_llm_router_test ${COMMON_LIBRARIES} lavatube CURL::libcurl)
target_compile_options(tui_llm_router_test PRIVATE ${COMMON_FLAGS})
add_dependencies(tui_llm_router_test sync_generated)
add_lavatube_test(tui_llm_router_test COMMAND tui_llm_router_test)
endif()

# --- traces ---

function(trace_test test_name trace_file)
	add_lavatube_test(trace_file_test_${ARGV0}_replay COMMAND $<TARGET_FILE:lava-replay> -w none --gpu ${PROJECT_SOURCE_DIR}/${ARGV1})
	set_tests_properties(trace_file_test_${ARGV0}_replay PROPERTIES SKIP_RETURN_CODE 77)
	add_lavatube_test(trace_file_test_${ARGV0}_replay_cpu COMMAND $<TARGET_FILE:lava-replay> -w none -B --cpu ${PROJECT_SOURCE_DIR}/${ARGV1})
	set_tests_properties(trace_file_test_${ARGV0}_replay_cpu PROPERTIES SKIP_RETURN_CODE 77)
	add_lavatube_test(trace_file_test_${ARGV0}_validate COMMAND $<TARGET_FILE:lava-tool> ${PROJECT_SOURCE_DIR}/${ARGV1})
	add_lavatube_test(trace_file_test_${ARGV0}_write_out COMMAND $<TARGET_FILE:lava-tool> ${PROJECT_SOURCE_DIR}/${ARGV1} ${CMAKE_CURRENT_BINARY_DIR}/tmp_${ARGV0}.api)
	set_tests_properties(trace_file_test_${ARGV0}_write_out PROPERTIES SKIP_RETURN_CODE 77 FIXTURES_SETUP "tmp_${ARGV0}" FIXTURES_REQUIRED "cleanup_tmp")
	add_lavatube_test(trace_file_test_${ARGV0}_write_out_replay COMMAND $<TARGET_FILE:lava-replay> -w none --gpu ${CMAKE_CURRENT_BINARY_DIR}/tmp_${ARGV0}.api)
	set_tests_properties(trace_file_test_${ARGV0}_write_out_replay PROPERTIES SKIP_RETURN_CODE 77 FIXTURES_REQUIRED "tmp_${ARGV0};cleanup_tmp")
endfunction()

function(trace_test_with_simulator test_name trace_file)
	add_lavatube_test(trace_file_test_with_simulator_${ARGV0}_tool COMMAND $<TARGET_FILE:lava-tool> -S ${PROJECT_SOURCE_DIR}/${ARGV1} ${CMAKE_CURRENT_BINARY_DIR}/tmp_${ARGV0}.api)
	set_tests_properties(trace_file_test_with_simulator_${ARGV0}_tool PROPERTIES SKIP_RETURN_CODE 77 FIXTURES_SETUP "tmp_${ARGV0}" FIXTURES_REQUIRED "cleanup_tmp")
	add_lavatube_test(trace_file_test_with_simulator_${ARGV0}_replay COMMAND $<TARGET_FILE:lava-replay> -w none --gpu ${CMAKE_CURRENT_BINARY_DIR}/tmp_${ARGV0}.api)
	set_tests_properties(trace_file_test_with_simulator_${ARGV0}_replay PROPERTIES SKIP_RETURN_CODE 77 FIXTURES_REQUIRED "tmp_${ARGV0};cleanup_tmp")
	add_lavatube_test(trace_file_test_with_simulator_${ARGV0}_replay_cpu COMMAND $<TARGET_FILE:lava-replay> -w none --cpu ${CMAKE_CURRENT_BINARY_DIR}/tmp_${ARGV0}.api)
	set_tests_properties(trace_file_test_with_simulator_${ARGV0}_replay_cpu PROPERTIES SKIP_RETURN_CODE 77 FIXTURES_REQUIRED "tmp_${ARGV0};cleanup_tmp")
endfunction()

trace_test(raytracingbasic traces/demo_raytracingbasic.api)
trace_test(raytracingsbtdata traces/demo_raytracingsbtdata.api)
trace_test(descriptorindexing traces/demo_descriptorindexing.api)
trace_test(pushconstants traces/demo_pushconstants.api)
trace_test(inlineuniformblocks traces/demo_inlineuniformblocks.api)
trace_test(raytracingintersection traces/demo_raytracingintersection.api)
trace_test(raytracingpositionfetch traces/demo_raytracingpositionfetch.api)
trace_test(geometryshader traces/demo_geometryshader.api)
trace_test(inputattachments traces/demo_inputattachments.api)
trace_test(multithreading traces/demo_multithreading.api)
trace_test(anki_simple traces/anki_simple.api)
#trace_test_with_simulator(anki_simple_raw_sim traces/anki_simple_raw.api)
trace_test(anki_simple_raw traces/anki_simple_raw.api) # this is meant to fail as it cannot be hot-fixed during replay and requires postprocessing
set_tests_properties(trace_file_test_anki_simple_raw_replay trace_file_test_anki_simple_raw_write_out_replay PROPERTIES WILL_FAIL TRUE)
trace_test(wicked_imgui traces/wicked_imgui.api)
trace_test(conservative_rasterization traces/sample_conservative_rasterization.api)
trace_test_with_simulator(ray_tracing_reflection traces/sample_ray_tracing_reflection.api)
trace_test_with_simulator(buffer_device_address traces/sample_buffer_device_address.api)
add_lavatube_test(trace_file_test_with_simulator_ray_tracing_reflection_markings COMMAND $<TARGET_FILE:lava-print> --select 501 ${CMAKE_CURRENT_BINARY_DIR}/tmp_ray_tracing_reflection.api)
set_tests_properties(trace_file_test_with_simulator_ray_tracing_reflection_markings PROPERTIES PASS_REGULAR_EXPRESSION "\"count\":12.*\"type\":\"device_address\"" FIXTURES_REQUIRED "tmp_ray_tracing_reflection;cleanup_tmp")
trace_test(texture_mipmap_generation traces/sample_texture_mipmap_generation.api)
trace_test(vkcube_xcb traces/lunarg_vkcube_xcb.api)
trace_test(vkcube_xlib traces/lunarg_vkcube_xlib.api)
trace_test(vkcube_wayland traces/lunarg_vkcube_wayland.api)
trace_test(calendar traces/calendar.api)
trace_test(dynamic_uniform_buffers traces/sample_dynamic_uniform_buffers.api)
trace_test(gshader_to_mshader traces/sample_gshader_to_mshader.api)
trace_test(mesh_shader_culling traces/sample_mesh_shader_culling.api)
trace_test(synchronization_2 traces/sample_synchronization_2.api)
trace_test(timeline_semaphore traces/sample_timeline_semaphore.api)

# --- packtool ---

add_executable(packtool src/packtool.cpp)
target_include_directories(packtool ${COMMON_INCLUDE})
target_link_libraries(packtool ${COMMON_LIBRARIES} lavatube)
target_compile_options(packtool PRIVATE ${COMMON_FLAGS} -fPIC)
add_dependencies(packtool sync_generated)
if(NOT CMAKE_CROSSCOMPILING)
    add_lavatube_test(pack_unpack_security COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/packtool_unpack.py $<TARGET_FILE:packtool>)
endif()
add_lavatube_test(pack_test_1 COMMAND packtool) # usage
set_tests_properties(pack_test_1 PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(pack_test_2 COMMAND packtool extract tracking.json tracing_2.api)
set_tests_properties(pack_test_2 PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(pack_test_3_1 COMMAND packtool print tracking.json tracing_2.api)
set_tests_properties(pack_test_3_1 PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(pack_test_3_2 COMMAND packtool extract thread_0.bin tracing_2.api)
set_tests_properties(pack_test_3_2 PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(pack_test_4 COMMAND packtool unpack tmp_2 tracing_2.api)
set_tests_properties(pack_test_4 PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(pack_test_4_1 COMMAND cmp ${CMAKE_CURRENT_BINARY_DIR}/tmp_2/tracking.json ${CMAKE_CURRENT_BINARY_DIR}/tracking.json)
set_tests_properties(pack_test_4_1 PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(pack_test_4_2 COMMAND cmp ${CMAKE_CURRENT_BINARY_DIR}/tmp_2/thread_0.bin ${CMAKE_CURRENT_BINARY_DIR}/thread_0.bin)
set_tests_properties(pack_test_4_2 PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(pack_test_5 COMMAND packtool list tracing_2.api)
set_tests_properties(pack_test_5 PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(pack_test_6 COMMAND packtool check tracing_2.api)
set_tests_properties(pack_test_6 PROPERTIES FIXTURES_REQUIRED tracing_2)
add_lavatube_test(pack_test_7_markings
	COMMAND ${CMAKE_COMMAND}
		-DLAVA_TOOL=$<TARGET_FILE:lava-tool>
		-DPACKTOOL=$<TARGET_FILE:packtool>
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/vulkan_raytracing_indirect_noop.api
		-DOUTPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tmp_markings.api
		-P ${PROJECT_SOURCE_DIR}/tests/packtool_markings_diff.cmake)
set_tests_properties(pack_test_7_markings PROPERTIES FIXTURES_REQUIRED raytracing_indirect_noop)
add_lavatube_test(pack_test_7_markings_simulate
	COMMAND ${CMAKE_COMMAND}
		-DSIMULATE=ON
		-DLAVA_TOOL=$<TARGET_FILE:lava-tool>
		-DPACKTOOL=$<TARGET_FILE:packtool>
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/vulkan_raytracing_indirect_noop.api
		-DOUTPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tmp_markings_simulate.api
		-P ${PROJECT_SOURCE_DIR}/tests/packtool_markings_diff.cmake)
set_tests_properties(pack_test_7_markings_simulate PROPERTIES FIXTURES_REQUIRED raytracing_indirect_noop)
add_lavatube_test(pack_test_7_markings_simulate_explicit
	COMMAND ${CMAKE_COMMAND}
		-DSIMULATE=ON
		-DLAVA_TOOL=$<TARGET_FILE:lava-tool>
		-DPACKTOOL=$<TARGET_FILE:packtool>
		-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/vulkan_raytracing_indirect_noop_explicit.api
		-DCOMPARE_TRACE=${CMAKE_CURRENT_BINARY_DIR}/vulkan_raytracing_indirect_noop.api
		-DOUTPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/tmp_markings_simulate_explicit.api
		-P ${PROJECT_SOURCE_DIR}/tests/packtool_markings_diff.cmake)
set_tests_properties(pack_test_7_markings_simulate_explicit PROPERTIES FIXTURES_REQUIRED raytracing_indirect_noop)
install(TARGETS packtool RUNTIME)

# --- VulkanML tests using the emulation layers ---

function(vulkanml_test test_name test_exe)
	add_lavatube_test(vulkanml_test_${ARGV0} COMMAND vulkan_${ARGV1} --gpu ${ARGV2} ${ARGV3} ${ARGV4} ${ARGV5} ${ARGV6} ${ARGV7})
	set_tests_properties(vulkanml_test_${ARGV0} PROPERTIES
		FIXTURES_SETUP ${ARGV0}
		ENVIRONMENT_MODIFICATION
			"VK_INSTANCE_LAYERS=path_list_append:VK_LAYER_ML_Graph_Emulation;VK_INSTANCE_LAYERS=path_list_append:VK_LAYER_ML_Tensor_Emulation;VK_ADD_LAYER_PATH=path_list_prepend:${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;LAVATUBE_VIRTUAL_QUEUES=set:1;LAVATUBE_DELETE_EMPTY_TRACE=set:1;LAVATUBE_DESTINATION=set:vulkan_${ARGV0};VK_INSTANCE_LAYERS=path_list_prepend:VK_LAYER_ARM_lavatube;LD_LIBRARY_PATH=path_list_prepend:${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d"
		SKIP_RETURN_CODE 77
	)

	set(TRACE_FILE ${CMAKE_CURRENT_BINARY_DIR}/vulkan_${ARGV0}.api)
	add_lavatube_test(vulkanml_test_${ARGV0}_replay COMMAND ${RUN_IF_EXISTS} ${TRACE_FILE} $<TARGET_FILE:lava-replay> -V vulkan_${ARGV0}.api)
	set_tests_properties(vulkanml_test_${ARGV0}_replay PROPERTIES
		FIXTURES_REQUIRED ${ARGV0}
		ENVIRONMENT_MODIFICATION
			"VK_INSTANCE_LAYERS=path_list_append:VK_LAYER_ML_Graph_Emulation;VK_INSTANCE_LAYERS=path_list_append:VK_LAYER_ML_Tensor_Emulation"
		SKIP_RETURN_CODE 77
	)
endfunction()

vulkanml_test(tensors_1 tensors_1)
vulkanml_test(tensors_2 tensors_2)
vulkanml_test(tensors_3 tensors_3)
vulkanml_test(tensors_4 tensors_4)
vulkanml_test(tensors_5 tensors_5)
vulkanml_test(data_graph_optical_flow data_graph_optical_flow)

# --- LiteRT-LM tests ---

add_executable(litert_lm_model_test tests/litert_lm_model.cpp src/litert_lm_model.cpp)
target_include_directories(litert_lm_model_test PRIVATE ${SRC_ROOT}/src)
target_compile_options(litert_lm_model_test PRIVATE ${COMMON_FLAGS})
add_lavatube_test(litert_lm_model_test COMMAND litert_lm_model_test)

add_executable(litert_lm_verification_test tests/litert_lm_verification.cpp)
target_include_directories(litert_lm_verification_test ${COMMON_INCLUDE})
target_link_libraries(litert_lm_verification_test ${COMMON_LIBRARIES} lavatube)
target_compile_options(litert_lm_verification_test PRIVATE ${COMMON_FLAGS})
add_dependencies(litert_lm_verification_test sync_generated)
add_lavatube_test(litert_lm_verification_test COMMAND litert_lm_verification_test)

function(litert_layer_test test_name test_exe backend)
	set(TRACE_FILE ${CMAKE_CURRENT_BINARY_DIR}/litert_${test_name}.api)
	add_lavatube_test(litert_layer_test_${test_name} COMMAND
		sh ${PROJECT_SOURCE_DIR}/tests/litert_capture.sh
		${TRACE_FILE} $<TARGET_FILE:litert-lm> $<TARGET_FILE:${test_exe}>
		--backend ${backend})
	set_tests_properties(litert_layer_test_${test_name} PROPERTIES
		FIXTURES_SETUP litert_${test_name}
		ENVIRONMENT "LAVATUBE_DESTINATION=${TRACE_FILE};LAVATUBE_DELETE_EMPTY_TRACE=1;LAVATUBE_LITERT_LM_LIB=${LITERT_LM_LIBRARY};${LITERT_TEST_ARGUMENTS}"
		SKIP_RETURN_CODE 77
		LABELS litert
	)
	set(LITERT_REPLAY_COMMAND $<TARGET_FILE:lava-replay> ${TRACE_FILE})
	if(test_exe STREQUAL "litert_rag")
		set(LITERT_REPLAY_COMMAND ${PYTHON_EXECUTABLE}
			${PROJECT_SOURCE_DIR}/tests/litert_rag_replay.py
			$<TARGET_FILE:lava-replay> ${TRACE_FILE})
	elseif(test_exe STREQUAL "litert_minimal")
		set(LITERT_REPLAY_COMMAND ${CMAKE_COMMAND}
			-DREPLAY=$<TARGET_FILE:lava-replay> -DTRACE=${TRACE_FILE}
			-P ${PROJECT_SOURCE_DIR}/tests/litert_replay_statistics.cmake)
	endif()
	add_lavatube_test(litert_layer_test_${test_name}_replay COMMAND
		${RUN_IF_EXISTS} ${TRACE_FILE} ${LITERT_REPLAY_COMMAND})
	set_tests_properties(litert_layer_test_${test_name}_replay PROPERTIES
		FIXTURES_REQUIRED litert_${test_name}
		ENVIRONMENT "LAVATUBE_LITERT_LM_LIB=${LITERT_LM_LIBRARY};${LITERT_TEST_ARGUMENTS}"
		SKIP_RETURN_CODE 77
		LABELS litert
	)
endfunction()

if(TARGET litert-lm)
	get_property(TRACETOOLTESTS_TARGETS DIRECTORY external/tracetooltests PROPERTY BUILDSYSTEM_TARGETS)
	foreach(TEST_TARGET IN LISTS TRACETOOLTESTS_TARGETS)
		get_target_property(TEST_TARGET_TYPE ${TEST_TARGET} TYPE)
		if(TEST_TARGET MATCHES "^litert_(.+)$" AND TEST_TARGET_TYPE STREQUAL "EXECUTABLE")
			set(LITERT_TEST_NAME ${CMAKE_MATCH_1})
			litert_layer_test(${LITERT_TEST_NAME}_cpu ${TEST_TARGET} cpu)
			litert_layer_test(${LITERT_TEST_NAME}_gpu ${TEST_TARGET} gpu)
		endif()
	endforeach()
endif()

# --- layer tests ---

function(opencl_layer_test test_name test_exe cl_version)
	cmake_parse_arguments(OPENCL_TEST "" "READBACK_BYTES" "ARGS" ${ARGN})

	set(target opencl_${test_exe}_v${cl_version})
	if(NOT TARGET ${target})
		set(tt_dir ${PROJECT_SOURCE_DIR}/external/tracetooltests)
		add_executable(${target}
			${tt_dir}/src/opencl_${test_exe}.cpp
			${tt_dir}/src/opencl_common.cpp
			${tt_dir}/src/util.cpp)
		target_include_directories(${target} PRIVATE ${tt_dir} ${tt_dir}/include
			${tt_dir}/external/OpenCL-Headers)
		target_compile_definitions(${target} PRIVATE CL_TARGET_OPENCL_VERSION=${cl_version})
		target_compile_options(${target} PRIVATE -UNDEBUG)
		target_link_libraries(${target} PRIVATE ${LAVATUBE_OPENCL_TEST_LIBRARY} Threads::Threads)
	endif()

	set(test_id opencl_layer_test_${test_name})
	set(work_dir ${CMAKE_CURRENT_BINARY_DIR}/${test_id})
	set(trace_file ${work_dir}/${test_name}.api)
	set(driver ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/opencl_workload.py)
	file(MAKE_DIRECTORY "${work_dir}")

	add_lavatube_test(${test_id} COMMAND ${driver} capture "${trace_file}"
		$<TARGET_FILE:${target}> ${OPENCL_TEST_ARGS})
	add_lavatube_test(${test_id}_replay COMMAND ${driver} replay "${trace_file}"
		$<TARGET_FILE:lava-replay> "${OPENCL_TEST_READBACK_BYTES}")
	set_tests_properties(${test_id} ${test_id}_replay PROPERTIES
		WORKING_DIRECTORY "${work_dir}"
		ENVIRONMENT "POCL_CACHE_DIR=${work_dir}/pocl-cache"
		LABELS opencl
		SKIP_RETURN_CODE 77)
	set_tests_properties(${test_id} PROPERTIES
		FIXTURES_SETUP ${test_id}
		ENVIRONMENT "LAVATUBE_DESTINATION=${trace_file};POCL_CACHE_DIR=${work_dir}/pocl-cache;TOOLSTEST_NULL_RUN=0"
		ENVIRONMENT_MODIFICATION "OPENCL_LAYERS=path_list_prepend:$<TARGET_FILE:VkLayer_lavatube>")
	set_tests_properties(${test_id}_replay PROPERTIES
		FIXTURES_REQUIRED ${test_id}
		ENVIRONMENT_MODIFICATION "OPENCL_LAYERS=unset:")
endfunction()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT NO_TRACETOOLTESTS)
	find_library(LAVATUBE_OPENCL_TEST_LIBRARY NAMES OpenCL libOpenCL.so.1)
	if(LAVATUBE_OPENCL_TEST_LIBRARY)
		find_package(Threads REQUIRED)
		opencl_layer_test(basic_1 basic_1 100 READBACK_BYTES 4096 ARGS --cpu)
	endif()
endif()

function(model_layer_test test_name test_exe)
	if (NOT GPU_MODEL STREQUAL "")
		set(MODEL_TRACE_FILE ${CMAKE_CURRENT_BINARY_DIR}/vulkan_${ARGV0}_model.api)
		add_lavatube_test(model_layer_test_${ARGV0} COMMAND ${REMOVE_THEN_RUN} ${MODEL_TRACE_FILE} $<TARGET_FILE:vulkan_${ARGV1}> ${ARGV2} ${ARGV3} ${ARGV4} ${ARGV5} ${ARGV6} ${ARGV7})
		set_tests_properties(model_layer_test_${ARGV0} PROPERTIES
			FIXTURES_SETUP ${ARGV0}_model
			ENVIRONMENT "${GPU_MODEL};LAVATUBE_VIRTUAL_QUEUES=1;LAVATUBE_DELETE_EMPTY_TRACE=1;LAVATUBE_DESTINATION=vulkan_${ARGV0}_model;VK_LAYER_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;VK_INSTANCE_LAYERS=VK_LAYER_ARM_lavatube"
			ENVIRONMENT_MODIFICATION "LD_LIBRARY_PATH=path_list_prepend:${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d"
			LABELS gpu_model
			SKIP_RETURN_CODE 77
		)

		add_lavatube_test(model_layer_test_${ARGV0}_replay COMMAND ${RUN_IF_EXISTS} ${MODEL_TRACE_FILE} $<TARGET_FILE:lava-replay> -V -w none vulkan_${ARGV0}_model.api)
		set_tests_properties(model_layer_test_${ARGV0}_replay PROPERTIES
			ENVIRONMENT "${GPU_MODEL}"
			FIXTURES_REQUIRED ${ARGV0}_model
			LABELS gpu_model
			SKIP_RETURN_CODE 77
		)
	endif()
endfunction()

function(layer_test test_name test_exe)
	set(VERIFY_REPLAY_RESULT)
	if (test_name STREQUAL "device_fault" OR test_name STREQUAL "device_fault_ext")
		set(VERIFY_REPLAY_RESULT sh ${PROJECT_SOURCE_DIR}/cmake/expect_device_loss.sh)
	endif()
	add_lavatube_test(layer_test_${ARGV0} COMMAND vulkan_${ARGV1} --gpu ${ARGV2} ${ARGV3} ${ARGV4} ${ARGV5} ${ARGV6} ${ARGV7})
	set_tests_properties(layer_test_${ARGV0} PROPERTIES
		FIXTURES_SETUP ${ARGV0}
		ENVIRONMENT "LAVATUBE_VIRTUAL_QUEUES=1;LAVATUBE_DELETE_EMPTY_TRACE=1;LAVATUBE_DESTINATION=vulkan_${ARGV0};VK_LAYER_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;VK_INSTANCE_LAYERS=VK_LAYER_ARM_lavatube;LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d"
		SKIP_RETURN_CODE 77
	)

	add_lavatube_test(layer_test_${ARGV0}_raw COMMAND vulkan_${ARGV1} --gpu --no-explicit --no-trace-helpers ${ARGV2} ${ARGV3} ${ARGV4} ${ARGV5} ${ARGV6} ${ARGV7})
	set_tests_properties(layer_test_${ARGV0}_raw PROPERTIES
		FIXTURES_SETUP ${ARGV0}
		ENVIRONMENT "LAVATUBE_VIRTUAL_QUEUES=1;LAVATUBE_DELETE_EMPTY_TRACE=1;LAVATUBE_DESTINATION=vulkan_${ARGV0}_raw;VK_LAYER_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;VK_INSTANCE_LAYERS=VK_LAYER_ARM_lavatube;LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d"
		SKIP_RETURN_CODE 77
	)

	add_lavatube_test(layer_test_${ARGV0}_explicit COMMAND vulkan_${ARGV1} --gpu --no-trace-helpers ${ARGV2} ${ARGV3} ${ARGV4} ${ARGV5} ${ARGV6} ${ARGV7})
	set_tests_properties(layer_test_${ARGV0}_explicit PROPERTIES
		FIXTURES_SETUP ${ARGV0}
		ENVIRONMENT "LAVATUBE_VIRTUAL_QUEUES=1;LAVATUBE_DELETE_EMPTY_TRACE=1;LAVATUBE_DESTINATION=vulkan_${ARGV0}_explicit;VK_LAYER_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;VK_INSTANCE_LAYERS=VK_LAYER_ARM_lavatube;LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d"
		SKIP_RETURN_CODE 77
	)

	add_lavatube_test(layer_test_${ARGV0}_simulation COMMAND vulkan_${ARGV1} ${ARGV2} ${ARGV3} ${ARGV4} ${ARGV5} ${ARGV6} ${ARGV7})
	set_tests_properties(layer_test_${ARGV0}_simulation PROPERTIES
		FIXTURES_SETUP ${ARGV0}_simulation
		ENVIRONMENT "LAVATUBE_VIRTUAL_QUEUES=1;LAVATUBE_DELETE_EMPTY_TRACE=1;LAVATUBE_DESTINATION=vulkan_${ARGV0}_simulation;VK_LAYER_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;VK_INSTANCE_LAYERS=VK_LAYER_ARM_lavatube;LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d"
		SKIP_RETURN_CODE 77
	)

	set(TRACE_FILE ${CMAKE_CURRENT_BINARY_DIR}/vulkan_${ARGV0}.api)
	set(SIM_TRACE_FILE ${CMAKE_CURRENT_BINARY_DIR}/vulkan_${ARGV0}_simulation.api)
	set(RAW_TRACE_FILE ${CMAKE_CURRENT_BINARY_DIR}/vulkan_${ARGV0}_raw.api)
	set(MODEL_TRACE_FILE ${CMAKE_CURRENT_BINARY_DIR}/vulkan_${ARGV0}_model.api)
	add_lavatube_test(layer_test_${ARGV0}_replay COMMAND ${RUN_IF_EXISTS} ${TRACE_FILE} ${VERIFY_REPLAY_RESULT} $<TARGET_FILE:lava-replay> -V vulkan_${ARGV0}.api)
	set_tests_properties(layer_test_${ARGV0}_replay PROPERTIES SKIP_RETURN_CODE 77 FIXTURES_REQUIRED ${ARGV0})
	add_lavatube_test(layer_test_${ARGV0}_replay_raw COMMAND ${RUN_IF_EXISTS} ${RAW_TRACE_FILE} $<TARGET_FILE:lava-replay> --blackhole --allow-stalls vulkan_${ARGV0}_raw.api)
	set_tests_properties(layer_test_${ARGV0}_replay_raw PROPERTIES SKIP_RETURN_CODE 77 FIXTURES_REQUIRED ${ARGV0})
	add_lavatube_test(layer_test_${ARGV0}_replay_cpu COMMAND ${RUN_IF_EXISTS} ${TRACE_FILE} ${VERIFY_REPLAY_RESULT} $<TARGET_FILE:lava-replay> -C -V vulkan_${ARGV0}.api)
	set_tests_properties(layer_test_${ARGV0}_replay_cpu PROPERTIES FIXTURES_REQUIRED ${ARGV0} SKIP_RETURN_CODE 77)
	add_lavatube_test(layer_test_${ARGV0}_replay_blackhole COMMAND ${RUN_IF_EXISTS} ${TRACE_FILE} $<TARGET_FILE:lava-replay> -V -B vulkan_${ARGV0}.api)
	set_tests_properties(layer_test_${ARGV0}_replay_blackhole PROPERTIES SKIP_RETURN_CODE 77 FIXTURES_REQUIRED ${ARGV0})
	add_lavatube_test(layer_test_${ARGV0}_replay_blackhole_nonewsi COMMAND ${RUN_IF_EXISTS} ${TRACE_FILE} $<TARGET_FILE:lava-replay> -V -B -w none vulkan_${ARGV0}.api)
	set_tests_properties(layer_test_${ARGV0}_replay_blackhole_nonewsi PROPERTIES SKIP_RETURN_CODE 77 FIXTURES_REQUIRED ${ARGV0})
	add_lavatube_test(layer_test_${ARGV0}_replay_nonewsi COMMAND ${RUN_IF_EXISTS} ${TRACE_FILE} ${VERIFY_REPLAY_RESULT} $<TARGET_FILE:lava-replay> -V -w none vulkan_${ARGV0}.api)
	set_tests_properties(layer_test_${ARGV0}_replay_nonewsi PROPERTIES SKIP_RETURN_CODE 77 FIXTURES_REQUIRED ${ARGV0})
	add_lavatube_test(layer_test_${ARGV0}_replay_from_simulation COMMAND ${RUN_IF_EXISTS} ${SIM_TRACE_FILE} ${VERIFY_REPLAY_RESULT} $<TARGET_FILE:lava-replay> -V vulkan_${ARGV0}_simulation.api)
	set_tests_properties(layer_test_${ARGV0}_replay_from_simulation PROPERTIES FIXTURES_REQUIRED "${ARGV0}_simulation;${ARGV0}" SKIP_RETURN_CODE 77)
	add_test(NAME layer_test_${ARGV0}_write_out COMMAND ${RUN_IF_EXISTS} ${TRACE_FILE} ${CMAKE_CURRENT_BINARY_DIR}/lava-tool --skip-missing-input vulkan_${ARGV0}.api tmp_${ARGV0}.api)
	set_tests_properties(layer_test_${ARGV0}_write_out PROPERTIES FIXTURES_REQUIRED "${ARGV0};cleanup_tmp" FIXTURES_SETUP "layer_tmp_${ARGV0}" SKIP_RETURN_CODE 77)
	add_test(NAME layer_test_${ARGV0}_write_out_replay COMMAND ${RUN_IF_EXISTS} tmp_${ARGV0}.api ${VERIFY_REPLAY_RESULT} ${CMAKE_CURRENT_BINARY_DIR}/lava-replay --skip-missing-input -V tmp_${ARGV0}.api)
	set_tests_properties(layer_test_${ARGV0}_write_out_replay PROPERTIES FIXTURES_REQUIRED "layer_tmp_${ARGV0};cleanup_tmp" SKIP_RETURN_CODE 77)
	add_lavatube_test(layer_test_${ARGV0}_write_out_semantic COMMAND ${RUN_IF_EXISTS} ${TRACE_FILE} $<TARGET_FILE:packtool> diff --semantic --assert-sane vulkan_${ARGV0}.api tmp_${ARGV0}.api)
	set_tests_properties(layer_test_${ARGV0}_write_out_semantic PROPERTIES FIXTURES_REQUIRED "layer_tmp_${ARGV0};cleanup_tmp" SKIP_RETURN_CODE 77)

	if (NOT GPU_MODEL STREQUAL "")
		set(MODEL_CAPTURE_EXTRA_ARGS)
		if (ARGV1 STREQUAL "compute_wait")
			set(MODEL_CAPTURE_EXTRA_ARGS -W 1 -H 1 --payload-bytes 16 --dummy-copy-rounds 0)
		endif()
		add_lavatube_test(layer_test_${ARGV0}_model_capture COMMAND ${RUN_MODEL_TEST} ${REMOVE_THEN_RUN} ${MODEL_TRACE_FILE} $<TARGET_FILE:vulkan_${ARGV1}> ${ARGV2} ${ARGV3} ${ARGV4} ${ARGV5} ${ARGV6} ${ARGV7} ${MODEL_CAPTURE_EXTRA_ARGS})
		set_tests_properties(layer_test_${ARGV0}_model_capture PROPERTIES
			FIXTURES_SETUP ${ARGV0}_model
			ENVIRONMENT "${GPU_MODEL};LAVATUBE_VIRTUAL_QUEUES=1;LAVATUBE_DELETE_EMPTY_TRACE=1;LAVATUBE_DESTINATION=vulkan_${ARGV0}_model;VK_LAYER_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;VK_INSTANCE_LAYERS=VK_LAYER_ARM_lavatube"
			ENVIRONMENT_MODIFICATION "LD_LIBRARY_PATH=path_list_prepend:${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d"
			SKIP_RETURN_CODE 77
		)
		add_lavatube_test(layer_test_${ARGV0}_model_replay COMMAND ${RUN_MODEL_TEST} ${RUN_IF_EXISTS} ${MODEL_TRACE_FILE} ${VERIFY_REPLAY_RESULT} $<TARGET_FILE:lava-replay> -V -w none vulkan_${ARGV0}_model.api)
		set_tests_properties(layer_test_${ARGV0}_model_replay PROPERTIES ENVIRONMENT "${GPU_MODEL}" SKIP_RETURN_CODE 77 FIXTURES_REQUIRED ${ARGV0}_model)
		add_lavatube_test(layer_test_${ARGV0}_model_replay_gpu COMMAND ${RUN_MODEL_TEST} ${RUN_IF_EXISTS} ${TRACE_FILE} ${VERIFY_REPLAY_RESULT} $<TARGET_FILE:lava-replay> -V -w none vulkan_${ARGV0}.api)
		set_tests_properties(layer_test_${ARGV0}_model_replay_gpu PROPERTIES ENVIRONMENT "${GPU_MODEL}" SKIP_RETURN_CODE 77 FIXTURES_REQUIRED ${ARGV0})
		add_lavatube_test(layer_test_${ARGV0}_model_replay_cpu COMMAND ${RUN_MODEL_TEST} ${RUN_IF_EXISTS} ${SIM_TRACE_FILE} ${VERIFY_REPLAY_RESULT} $<TARGET_FILE:lava-replay> -V -w none vulkan_${ARGV0}_simulation.api)
		set_tests_properties(layer_test_${ARGV0}_model_replay_cpu PROPERTIES ENVIRONMENT "${GPU_MODEL}" SKIP_RETURN_CODE 77 FIXTURES_REQUIRED ${ARGV0}_simulation)
		add_lavatube_test(layer_test_${ARGV0}_gpu_replay_model COMMAND ${RUN_MODEL_TEST} ${RUN_IF_EXISTS} ${MODEL_TRACE_FILE} ${VERIFY_REPLAY_RESULT} $<TARGET_FILE:lava-replay> -V --gpu vulkan_${ARGV0}_model.api)
		set_tests_properties(layer_test_${ARGV0}_gpu_replay_model PROPERTIES SKIP_RETURN_CODE 77 FIXTURES_REQUIRED ${ARGV0}_model)
		add_lavatube_test(layer_test_${ARGV0}_cpu_replay_model COMMAND ${RUN_MODEL_TEST} ${RUN_IF_EXISTS} ${MODEL_TRACE_FILE} ${VERIFY_REPLAY_RESULT} $<TARGET_FILE:lava-replay> -V --cpu vulkan_${ARGV0}_model.api)
		set_tests_properties(layer_test_${ARGV0}_cpu_replay_model PROPERTIES SKIP_RETURN_CODE 77 FIXTURES_REQUIRED ${ARGV0}_model)
		set_tests_properties(
			layer_test_${ARGV0}_model_capture
			layer_test_${ARGV0}_model_replay
			layer_test_${ARGV0}_model_replay_gpu
			layer_test_${ARGV0}_model_replay_cpu
			layer_test_${ARGV0}_gpu_replay_model
			layer_test_${ARGV0}_cpu_replay_model
			PROPERTIES LABELS gpu_model
		)
	endif()
endfunction()

layer_test(general general)
if(NOT ANDROID)
	set(LAVATUBE_CHAMELEON_VULKANCORE_1_4_GPU_PATH "${PROJECT_SOURCE_DIR}/external/tracetooltests/share/chameleon/devices/VulkanCore-1.4")
	set(LAVATUBE_CHAMELEON_VULKANCORE_1_4_ENV "VK_DRIVER_FILES=${CMAKE_CURRENT_BINARY_DIR}/tracetooltests/chameleon_icd.json;CHAMELEON_GPU=${LAVATUBE_CHAMELEON_VULKANCORE_1_4_GPU_PATH}")
	set(LAVATUBE_CHAMELEON_LAYER_ENV "${LAVATUBE_CHAMELEON_VULKANCORE_1_4_ENV};LAVATUBE_VIRTUAL_QUEUES=1;LAVATUBE_DELETE_EMPTY_TRACE=1;LAVATUBE_DESTINATION=vulkan_general_chameleon_vulkancore_1_4;VK_LAYER_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;VK_INSTANCE_LAYERS=VK_LAYER_ARM_lavatube;LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d")
	set(LAVATUBE_RUN_IF_EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_if_exists.sh)
	set(LAVATUBE_CHAMELEON_TRACE ${CMAKE_CURRENT_BINARY_DIR}/vulkan_general_chameleon_vulkancore_1_4.api)
	set(LAVATUBE_GENERAL_TRACE ${CMAKE_CURRENT_BINARY_DIR}/vulkan_general.api)

	add_lavatube_test(layer_test_general_chameleon_vulkancore_1_4 COMMAND vulkan_general --gpu --no-trace-helpers)
	set_tests_properties(layer_test_general_chameleon_vulkancore_1_4 PROPERTIES
		FIXTURES_SETUP general_chameleon_vulkancore_1_4
		ENVIRONMENT "${LAVATUBE_CHAMELEON_LAYER_ENV}"
		SKIP_RETURN_CODE 77
		LABELS "chameleon;icd;lavatube"
	)

	add_lavatube_test(layer_test_general_chameleon_vulkancore_1_4_replay COMMAND ${LAVATUBE_RUN_IF_EXISTS} ${LAVATUBE_CHAMELEON_TRACE} $<TARGET_FILE:lava-replay> -V -w none --swapchain offscreen vulkan_general_chameleon_vulkancore_1_4.api)
	set_tests_properties(layer_test_general_chameleon_vulkancore_1_4_replay PROPERTIES
		FIXTURES_REQUIRED general_chameleon_vulkancore_1_4
		ENVIRONMENT "${LAVATUBE_CHAMELEON_VULKANCORE_1_4_ENV}"
		SKIP_RETURN_CODE 77
		LABELS "chameleon;icd;lavatube"
	)

	add_lavatube_test(layer_test_general_replay_chameleon_vulkancore_1_4 COMMAND ${LAVATUBE_RUN_IF_EXISTS} ${LAVATUBE_GENERAL_TRACE} $<TARGET_FILE:lava-replay> -V -w none --swapchain offscreen vulkan_general.api)
	set_tests_properties(layer_test_general_replay_chameleon_vulkancore_1_4 PROPERTIES
		FIXTURES_REQUIRED general
		ENVIRONMENT "${LAVATUBE_CHAMELEON_VULKANCORE_1_4_ENV}"
		SKIP_RETURN_CODE 77
		LABELS "chameleon;icd;lavatube"
	)
endif()
layer_test(fence_delay fence_delay)
model_layer_test(fence_delay fence_delay)
add_test(NAME script_fence_delay_1 COMMAND ${PROJECT_SOURCE_DIR}/scripts/lava-capture.py -o script_test_fence_delay_1.api --delayfence 2 --delayfence-threshold 100000 --layer-path ${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d ${CMAKE_CURRENT_BINARY_DIR}/tracetooltests/vulkan_fence_delay -f 2 -u frames -t 100000)
add_test(NAME script_fence_delay_2 COMMAND ${PROJECT_SOURCE_DIR}/scripts/lava-capture.py -o script_test_fence_delay_2.api --delayfence 3 --layer-path ${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d ${CMAKE_CURRENT_BINARY_DIR}/tracetooltests/vulkan_fence_delay -V 3 -f 3 -u frames)
layer_test(general_vulkan13 general -V 3)
layer_test(copying_1 copying_1)
add_test(NAME script_test_copying_1 COMMAND ${PROJECT_SOURCE_DIR}/scripts/lava-capture.py -o script_test_copying_1.api --dedicated-buffer --gpu 0 --layer-path ${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d ${CMAKE_CURRENT_BINARY_DIR}/tracetooltests/vulkan_copying_1 -V 2)
add_test(NAME script_test_copying_nomp COMMAND ${PROJECT_SOURCE_DIR}/scripts/lava-capture.py -o script_test_copying_nomp.api --no-multithread --automate --layer-path ${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d ${CMAKE_CURRENT_BINARY_DIR}/tracetooltests/vulkan_copying_1 -V 3)
add_test(NAME script_test_copying_nocomp COMMAND ${PROJECT_SOURCE_DIR}/scripts/lava-capture.py -o script_test_copying_nocomp.api --compression-type NONE --capture-layer ${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d ${CMAKE_CURRENT_BINARY_DIR}/tracetooltests/vulkan_copying_1 -V 4)
layer_test(copying_1_q1 copying_1 -q 1)
layer_test(copying_1_q2 copying_1 -q 2)
layer_test(copying_1_q3 copying_1 -q 3)
layer_test(copying_1_q4 copying_1 -q 4)
layer_test(copying_1_q5 copying_1 -q 5)
layer_test(copying_1_m1 copying_1 -m 1)
layer_test(copying_1_m2 copying_1 -m 2)
layer_test(copying_1_bda copying_1 -B -DA -V 2)
layer_test(copying_2 copying_2 -q 1)
layer_test(copying_2_vulkan13 copying_2 -V 3 -q 1)
layer_test(copying_3 copying_3)
layer_test(memory_1 memory_1)
layer_test(memory_1_1 memory_1_1)
layer_test(memory_1_1_vulkan13 memory_1_1 -V 3)
layer_test(thread_1 thread_1)
layer_test(thread_2 thread_2)
layer_test(thread_3 thread_3)
layer_test(thread_3_loop10 thread_3 -l 10)
layer_test(thread_4 thread_4)
layer_test(thread_4_2 thread_4 -V 3 -S 100)
layer_test(thread_4_3 thread_4 -V 2 -S 0)
layer_test(compute_bda_sc compute_bda_sc)
layer_test(compute_bda_sc_multi_create_info compute_bda_sc_unhappy --multi-create-info)
layer_test(compute_bda_sc_stage_pnext compute_bda_sc_unhappy --stage-pnext)
layer_test(compute_bda_pushconstant compute_bda_pushconstant)
layer_test(compute_bda_pushconstant_4 compute_bda_pushconstant -V 4)
layer_test(compute_bda_ubo compute_bda_ubo)
layer_test(compute_bda_ubo_ssbo compute_bda_ubo --ssbo)
layer_test(compute_bda_ubo_fb compute_bda_ubo --frame-boundary)
add_lavatube_test(layer_test_thread_3_replay_blackhole_stress_1 COMMAND $<TARGET_FILE:lava-replay> -V -B vulkan_thread_3.api)
set_tests_properties(layer_test_thread_3_replay_blackhole_stress_1 PROPERTIES FIXTURES_REQUIRED thread_3)
add_lavatube_test(layer_test_thread_3_replay_blackhole_stress_2 COMMAND $<TARGET_FILE:lava-replay> --no-dedicated -B vulkan_thread_3.api)
set_tests_properties(layer_test_thread_3_replay_blackhole_stress_2 PROPERTIES FIXTURES_REQUIRED thread_3)
add_lavatube_test(layer_test_thread_3_replay_blackhole_stress_3 COMMAND $<TARGET_FILE:lava-replay> -B vulkan_thread_3.api)
set_tests_properties(layer_test_thread_3_replay_blackhole_stress_3 PROPERTIES FIXTURES_REQUIRED thread_3)
add_lavatube_test(layer_test_thread_3_replay_blackhole_stress_4 COMMAND $<TARGET_FILE:lava-replay> -B vulkan_thread_3.api)
set_tests_properties(layer_test_thread_3_replay_blackhole_stress_4 PROPERTIES FIXTURES_REQUIRED thread_3)
add_lavatube_test(layer_test_thread_3_replay_blackhole_stress_5 COMMAND $<TARGET_FILE:lava-replay> -B vulkan_thread_3.api)
set_tests_properties(layer_test_thread_3_replay_blackhole_stress_5 PROPERTIES FIXTURES_REQUIRED thread_3)
add_lavatube_test(layer_test_thread_3_replay_blackhole_stress_6 COMMAND $<TARGET_FILE:lava-replay> -B vulkan_thread_3.api)
set_tests_properties(layer_test_thread_3_replay_blackhole_stress_6 PROPERTIES FIXTURES_REQUIRED thread_3)
add_lavatube_test(layer_test_thread_3_replay_blackhole_stress_7 COMMAND $<TARGET_FILE:lava-replay> -B vulkan_thread_3.api)
set_tests_properties(layer_test_thread_3_replay_blackhole_stress_7 PROPERTIES FIXTURES_REQUIRED thread_3)
add_lavatube_test(layer_test_thread_3_replay_blackhole_stress_8 COMMAND $<TARGET_FILE:lava-replay> -B vulkan_thread_3.api)
set_tests_properties(layer_test_thread_3_replay_blackhole_stress_8 PROPERTIES FIXTURES_REQUIRED thread_3)
add_lavatube_test(layer_test_thread_3_replay_blackhole_stress_9 COMMAND $<TARGET_FILE:lava-replay> -B vulkan_thread_3.api)
set_tests_properties(layer_test_thread_3_replay_blackhole_stress_9 PROPERTIES FIXTURES_REQUIRED thread_3)
layer_test(compute_1 compute_1)
layer_test(compute_1_indirect compute_1 --indirect)
layer_test(compute_1_indirect_offset compute_1 --indirect -ioff 9)
layer_test(compute_1_fb compute_1 --frame-boundary)
add_lavatube_test(layer_test_compute_1_1 COMMAND vulkan_compute_1 -pc)
set_tests_properties(layer_test_compute_1_1 PROPERTIES ENVIRONMENT "VK_LAYER_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;VK_INSTANCE_LAYERS=VK_LAYER_ARM_lavatube;LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;")
add_lavatube_test(layer_test_compute_1_2 COMMAND vulkan_compute_1 -pc -pcf test.bin)
set_tests_properties(layer_test_compute_1_1 PROPERTIES ENVIRONMENT "VK_LAYER_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;VK_INSTANCE_LAYERS=VK_LAYER_ARM_lavatube;LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;")
add_lavatube_test(layer_test_compute_1_3 COMMAND vulkan_compute_1 -pc -pcf test.bin)
set_tests_properties(layer_test_compute_1_1 PROPERTIES ENVIRONMENT "VK_LAYER_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;VK_INSTANCE_LAYERS=VK_LAYER_ARM_lavatube;LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;")
add_custom_command(TARGET packtool PRE_BUILD COMMAND rm -f test.bin)
layer_test(compute_2 compute_2)
layer_test(compute_2_2 compute_2 -j 1 -s 2)
layer_test(compute_2_m5 compute_2 -m5)
layer_test(compute_3 compute_3)
add_lavatube_test(layer_test_compute_3_frame_boundary_trace COMMAND vulkan_compute_3 --gpu --frame-boundary)
set_tests_properties(layer_test_compute_3_frame_boundary_trace PROPERTIES
	FIXTURES_SETUP Compute3FrameBoundaryTrace
	ENVIRONMENT "LAVATUBE_VIRTUAL_QUEUES=1;LAVATUBE_DELETE_EMPTY_TRACE=1;LAVATUBE_DESTINATION=vulkan_compute_3;VK_LAYER_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d;VK_INSTANCE_LAYERS=VK_LAYER_ARM_lavatube;LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/implicit_layer.d"
	SKIP_RETURN_CODE 77)
add_lavatube_test(layer_test_compute_3_frame_boundary_screenshot
	COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_if_exists.sh ${CMAKE_CURRENT_BINARY_DIR}/vulkan_compute_3.api
		$<TARGET_FILE:lava-replay> -C -w none --screenshots 0 --screenshot-prefix frame_boundary_ vulkan_compute_3.api)
set_tests_properties(layer_test_compute_3_frame_boundary_screenshot PROPERTIES
	FIXTURES_REQUIRED Compute3FrameBoundaryTrace
	FIXTURES_SETUP Compute3FrameBoundaryScreenshot
	SKIP_RETURN_CODE 77
	WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
add_lavatube_test(layer_test_compute_3_frame_boundary_screenshot_validate COMMAND check_png frame_boundary_0.png)
set_tests_properties(layer_test_compute_3_frame_boundary_screenshot_validate PROPERTIES
	FIXTURES_REQUIRED Compute3FrameBoundaryScreenshot
	WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
if(NOT ANDROID)
	add_lavatube_test(layer_test_compute_3_frame_boundary_screenshot_metadata
		COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/check_screenshot_metadata.py
			frame_boundary_0.png 0 VK_EXT_frame_boundary frame_boundary_image)
	set_tests_properties(layer_test_compute_3_frame_boundary_screenshot_metadata PROPERTIES
		FIXTURES_REQUIRED Compute3FrameBoundaryScreenshot WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
endif()
add_lavatube_test(layer_test_compute_3_frame_boundary_no_frame1
	COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_if_exists.sh ${CMAKE_CURRENT_BINARY_DIR}/vulkan_compute_3.api
		${CMAKE_COMMAND}
			-DREPLAY=$<TARGET_FILE:lava-replay>
			-DINPUT_TRACE=${CMAKE_CURRENT_BINARY_DIR}/vulkan_compute_3.api
			-DOUTPUT_PREFIX=${CMAKE_CURRENT_BINARY_DIR}/frame_boundary_unselected_
			-P ${PROJECT_SOURCE_DIR}/tests/replay_frame_boundary_no_frame1.cmake)
set_tests_properties(layer_test_compute_3_frame_boundary_no_frame1 PROPERTIES
	FIXTURES_REQUIRED Compute3FrameBoundaryTrace
	SKIP_RETURN_CODE 77)
layer_test(feature_1 feature_1)
layer_test(feature_2 feature_2)
layer_test(tool_1 tool_1)
layer_test(debug_marker debug_marker)
layer_test(debug_report debug_report)
layer_test(deferred_1 deferred_1)
layer_test(pipelinecache_1 pipelinecache_1)
layer_test(pnext_chain pnext_chain)
layer_test(as_1 as_1)
layer_test(as_2 as_2)
layer_test(as_3 as_3)
layer_test(as_4 as_4)
layer_test(as_5 as_5)
layer_test(as_6 as_6)
layer_test(as_7 as_7)
layer_test(raytracing_1 raytracing_1)
layer_test(raytracing_2 raytracing_2)
layer_test(raytracing_3 raytracing_3)
layer_test(raytracing_4 raytracing_4)
layer_test(raytracing_5 raytracing_5)
layer_test(raytracing_callable_bda raytracing_callable_bda)
layer_test(rayquery rayquery)
layer_test(aliasing_1 aliasing_1)
layer_test(aliasing_2 aliasing_2)
layer_test(aliasing_3 aliasing_3)
layer_test(aliasing_4 aliasing_4)
layer_test(aliasing_5 aliasing_5)
layer_test(aliasing_6 aliasing_6)
layer_test(aliasing_multilevel_containment aliasing_multilevel_containment)
layer_test(cooperative_matrix_math cooperative_matrix_math)
layer_test(privatedata privatedata)
layer_test(privatedataext privatedataext)
#layer_test(multidevice_1 multidevice_1) # assert failure on memory type
#layer_test(multiinstance multiinstance)
layer_test(mesh_1 mesh_1)
layer_test(graphics_1 graphics_1)
#layer_test(pipeline_binary compute_2 -b)
layer_test(pipeline_executable_properties pipeline_executable_properties)
layer_test(cooperative_matrix cooperative_matrix)
layer_test(extended_dynamic_state3 extended_dynamic_state3)
layer_test(push_descriptor push_descriptor)
layer_test(host_image_copy host_image_copy)
layer_test(host_image_copy_ext host_image_copy_ext)
layer_test(compute_aliasing compute_aliasing)
layer_test(compute_bda_copying_address compute_bda_copying_address -W 8 -H 8)
layer_test(compute_bda_copying_address_gpu_driven compute_bda_copying_address --gpu-driven -W 8 -H 8)
layer_test(compute_bda_copying_address_minimal compute_bda_copying_address_minimal)
layer_test(compute_descriptor_buffer compute_descriptor_buffer)
layer_test(descriptor_buffer_double_copy descriptor_buffer_double_copy)
layer_test(descriptor_buffer_mutable_type descriptor_buffer_mutable_type)
layer_test(maintenance7 maintenance7)
layer_test(memory_2 memory_2)
layer_test(memory_2_1 memory_2_1)
layer_test(pipeline_creation_cache_control pipeline_creation_cache_control)
layer_test(stress_1 stress_1 -c 2)
layer_test(address_remap_test_1 address_remap_test_1)
layer_test(timeline_semaphore_1 timeline_semaphore_1)
layer_test(trace_helpers trace_helpers)
layer_test(updatedescriptor_1 updatedescriptor_1)
layer_test(updatedescriptor_2 updatedescriptor_2)
layer_test(device_generated_commands_1 device_generated_commands_1)
layer_test(nested_commandbuffers nested_commandbuffers)
#layer_test(compute_shader_module_identifier compute_shader_module_identifier)
layer_test(compute_shader_object compute_shader_object)
layer_test(demo_bloom_minimal demo_bloom_minimal)
layer_test(demo_descriptor_buffer_minimal demo_descriptor_buffer_minimal)
layer_test(demo_descriptor_indexing demo_descriptor_indexing)
layer_test(vkquake2 vkquake2)
layer_test(anki_scene2 anki_scene2)
#layer_test(display display)
#layer_test(headless_surface headless_surface) -- driver issues on nvidia
layer_test(compute_device_generated compute_device_generated)
layer_test(graphics_multi_draw graphics_multi_draw --multi-draw-mode alternate)
layer_test(descriptor_heap_1 descriptor_heap_1)
layer_test(opacity_micromap opacity_micromap)
layer_test(raytracing_indirect_noop raytracing_indirect_noop)
#layer_test(swapchain_maintenance1 swapchain_maintenance1)
layer_test(surface_maintenance1 surface_maintenance1)
#layer_test(demo_graphics_pipeline_library demo_graphics_pipeline_library) -- crashes
#layer_test(external_fence_fd_capabilities external_fence_fd_capabilities)
#layer_test(external_fence_core_capabilities external_fence_core_capabilities)
#layer_test(external_memory_dma_buf external_memory_dma_buf)
layer_test(linear_optimal_mix linear_optimal_mix)
layer_test(demo_descriptor_heap_minimal demo_descriptor_heap_minimal)
layer_test(compute_descriptor_heap compute_descriptor_heap)
layer_test(compute_bda_sc_shader_object compute_bda_sc_shader_object)
layer_test(compute_bda_sc_shader_object_multi compute_bda_sc_shader_object --multi-create-info)
layer_test(aztec_simulator_slow_compute aztec_simulator_slow_compute)
layer_test(as_populate_instance_buffer as_populate_instance_buffer -cb 1)
layer_test(as_populate_instance_buffer_device_local as_populate_instance_buffer -dl -cb 1)
layer_test(as_populate_instance_buffer_cb16 as_populate_instance_buffer -cb 16)
layer_test(as_populate_instance_buffer_device_local_cb16 as_populate_instance_buffer -dl -cb 16)
layer_test(compute_wait_completion_event compute_wait -fb --wait-type completion-event)
add_lavatube_test(layer_test_compute_wait_completion_event_raw_screenshots
	COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_if_exists.sh ${CMAKE_CURRENT_BINARY_DIR}/vulkan_compute_wait_completion_event_raw.api
		$<TARGET_FILE:lava-replay> --screenshots 0,1 --screenshot-prefix compute_wait_raw_ vulkan_compute_wait_completion_event_raw.api)
set_tests_properties(layer_test_compute_wait_completion_event_raw_screenshots PROPERTIES
	FIXTURES_REQUIRED compute_wait_completion_event
	FIXTURES_SETUP ComputeWaitCompletionEventRawScreenshots
	SKIP_RETURN_CODE 77
	WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
add_lavatube_test(layer_test_compute_wait_completion_event_raw_frame0_red COMMAND check_png compute_wait_raw_0.png --expect-solid 255,0,0,255)
set_tests_properties(layer_test_compute_wait_completion_event_raw_frame0_red PROPERTIES
	FIXTURES_REQUIRED ComputeWaitCompletionEventRawScreenshots
	WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
add_lavatube_test(layer_test_compute_wait_completion_event_raw_frame1_green COMMAND check_png compute_wait_raw_1.png --expect-solid 0,255,0,255)
set_tests_properties(layer_test_compute_wait_completion_event_raw_frame1_green PROPERTIES
	FIXTURES_REQUIRED ComputeWaitCompletionEventRawScreenshots
	WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
layer_test(compute_wait_fence_status compute_wait -fb --wait-type fence-status)
layer_test(compute_wait_wait_fences compute_wait -fb --wait-type wait-fences)
layer_test(compute_wait_wait_semaphores compute_wait -fb --wait-type wait-semaphores)
layer_test(compute_wait_query_pool compute_wait -fb --wait-type query-pool)
layer_test(memory_budget memory_budget)
layer_test(device_memory_report device_memory_report)
layer_test(memory_tracking_1 memory_tracking_1)
layer_test(memory_tracking_2 memory_tracking_2)
layer_test(strict_sync strict_sync)
layer_test(device_fault device_fault)
layer_test(create_renderpass2 create_renderpass2)
layer_test(copy_commands2 copy_commands2)
layer_test(bind_memory2 bind_memory2)
layer_test(format_query format_query)
layer_test(get_physical_device_properties2 get_physical_device_properties2)
#layer_test(external_semaphore_fd_2 external_semaphore_fd_2)
#layer_test(external_semaphore_fd external_semaphore_fd)
#layer_test(external_fence_fd external_fence_fd)
#layer_test(external_fence_fd external_fence_fd)
layer_test(multiview multiview)
layer_test(pipeline_opacity_micromap pipeline_opacity_micromap)
layer_test(synchronization2 synchronization2)
layer_test(transform_feedback transform_feedback)
#layer_test(multithreaded_swapchain multithreaded_swapchain)
layer_test(dynamic_rendering dynamic_rendering)
layer_test(debug_utils debug_utils)
layer_test(buffer_bind_lifetime buffer_bind_lifetime)
layer_test(dedicated_memory dedicated_memory)
layer_test(device_local_memory device_local_memory)
#layer_test(memory_tracking_race memory_tracking_race) # TBD add support - and make it run faster
layer_test(as_scatter_upload as_scatter_upload)

layer_test(calibrated_timestamps calibrated_timestamps)
layer_test(conditional_rendering conditional_rendering)
layer_test( device_fault_ext device_fault_ext)
layer_test(dynamic_vertex_state dynamic_vertex_state)
layer_test(line_rasterization line_rasterization)
layer_test(modern_triangle modern_triangle)
#layer_test(present_wait2 present_wait2)
layer_test(push_descriptor_2 push_descriptor_2)
#layer_test(queue_remap_timeline queue_remap_timeline) # hangs
layer_test(raytracing_position raytracing_position)
layer_test(render_pass_striped render_pass_striped)
#layer_test(strict_sync_window strict_sync_window)
#layer_test(updatedescriptor_3 updatedescriptor_3) # not yet supported
#layer_test(window_1 window_1)
layer_test(init init)

# These require the Mali GPU model for now:
model_layer_test(shader_core_properties shader_core_properties)
model_layer_test(shader_core_builtins shader_core_builtins)
model_layer_test(shader_instrumentation shader_instrumentation)
model_layer_test(performance_counters performance_counters)

# The two below will fail as we lack support for interleaved data for VK_EXT_multi_draw for now
#layer_test(graphics_multi_draw_stride16 graphics_multi_draw --multi-draw-mode indexed --stride-mode aligned16)
#layer_test(graphics_multi_draw_stride32 graphics_multi_draw --multi-draw-mode draw --stride-mode aligned32)

# --- Simulator tests ---

function(markings_test test_name) # we must have an additional _raw.api trace for our trace target for this test
	add_lavatube_test(markings_compare_${ARGV0}_generate COMMAND $<TARGET_FILE:lava-tool> --skip-missing-input -S ${ARGV1}_raw.api ${CMAKE_BINARY_DIR}/vulkan_${ARGV0}_generated.api)
	set_tests_properties(markings_compare_${ARGV0}_generate PROPERTIES FIXTURES_REQUIRED "${ARGV0}" FIXTURES_SETUP "${ARGV0}_generate_markings" SKIP_RETURN_CODE 77)
	add_lavatube_test(markings_compare_${ARGV0}_compare COMMAND $<TARGET_FILE:packtool> diff --assert-markings ${CMAKE_BINARY_DIR}/vulkan_${ARGV0}.api ${CMAKE_BINARY_DIR}/vulkan_${ARGV0}_generated.api)
	set_tests_properties(markings_compare_${ARGV0}_compare PROPERTIES FIXTURES_REQUIRED "${ARGV0}_generate_markings" SKIP_RETURN_CODE 77)
endfunction()

markings_test(raytracing_1 ${CMAKE_BINARY_DIR}/vulkan_raytracing_1)
markings_test(raytracing_2 ${CMAKE_BINARY_DIR}/vulkan_raytracing_2)
markings_test(raytracing_3 ${CMAKE_BINARY_DIR}/vulkan_raytracing_3)
markings_test(raytracing_4 ${CMAKE_BINARY_DIR}/vulkan_raytracing_4)
markings_test(raytracing_5 ${CMAKE_BINARY_DIR}/vulkan_raytracing_5)
markings_test(as_2 ${CMAKE_BINARY_DIR}/vulkan_as_2)
markings_test(as_3 ${CMAKE_BINARY_DIR}/vulkan_as_3)
markings_test(as_4 ${CMAKE_BINARY_DIR}/vulkan_as_4)
markings_test(as_5 ${CMAKE_BINARY_DIR}/vulkan_as_5)
markings_test(as_6 ${CMAKE_BINARY_DIR}/vulkan_as_6)
markings_test(as_7 ${CMAKE_BINARY_DIR}/vulkan_as_7)
markings_test(anki_scene2 ${CMAKE_BINARY_DIR}/vulkan_anki_scene2)
markings_test(raytracing_indirect_noop ${CMAKE_BINARY_DIR}/vulkan_raytracing_indirect_noop)
markings_test(compute_bda_sc ${CMAKE_BINARY_DIR}/vulkan_compute_bda_sc)
markings_test(compute_bda_sc_multi_create_info ${CMAKE_BINARY_DIR}/vulkan_compute_bda_sc_multi_create_info)
markings_test(compute_bda_sc_stage_pnext ${CMAKE_BINARY_DIR}/vulkan_compute_bda_sc_stage_pnext)
markings_test(compute_bda_ubo ${CMAKE_BINARY_DIR}/vulkan_compute_bda_ubo)
markings_test(compute_bda_pushconstant ${CMAKE_BINARY_DIR}/vulkan_compute_bda_pushconstant)
markings_test(compute_bda_ubo_ssbo ${CMAKE_BINARY_DIR}/vulkan_compute_bda_ubo_ssbo)
markings_test(compute_bda_copying_address_minimal ${CMAKE_BINARY_DIR}/vulkan_compute_bda_copying_address_minimal)
# Known isolation case for copied buffer device address provenance: the generated
# trace currently adds one extra marking to the pre-submit buffer update.
set_tests_properties(markings_compare_compute_bda_copying_address_minimal_compare PROPERTIES WILL_FAIL TRUE)
markings_test(address_remap_test_1 ${CMAKE_BINARY_DIR}/vulkan_address_remap_test_1)
markings_test(demo_descriptor_buffer_minimal ${CMAKE_BINARY_DIR}/vulkan_demo_descriptor_buffer_minimal)
markings_test(descriptor_buffer_double_copy ${CMAKE_BINARY_DIR}/vulkan_descriptor_buffer_double_copy)
#markings_test(anki_simple ${CMAKE_CURRENT_SOURCE_DIR}/traces/anki_simple)
markings_test(as_populate_instance_buffer ${CMAKE_BINARY_DIR}/vulkan_as_populate_instance_buffer)
markings_test(as_populate_instance_buffer_device_local ${CMAKE_BINARY_DIR}/vulkan_as_populate_instance_buffer_device_local)
#markings_test(as_populate_instance_buffer_cb16 ${CMAKE_BINARY_DIR}/vulkan_as_populate_instance_buffer_cb16)
#markings_test(as_populate_instance_buffer_device_local_c16 ${CMAKE_BINARY_DIR}/vulkan_as_populate_instance_buffer_device_local_cb16)

# --- Android emulator tracing test ---

if (ANDROID)
	add_test(NAME android_emulator_trace COMMAND ${CMAKE_SOURCE_DIR}/tests/android_emulator_trace.sh ${CMAKE_BINARY_DIR}/libVkLayer_lavatube.so $<TARGET_FILE:lava-replay> ${CMAKE_SOURCE_DIR}/VkLayer_lavatube.json)
	set_tests_properties(android_emulator_trace PROPERTIES SKIP_RETURN_CODE 77 FIXTURES_REQUIRED EmulatorFixture)
	add_lavatube_test(android_replay_apk_smoke
		COMMAND ${CMAKE_SOURCE_DIR}/cmake/run_android_replay_test.sh
			${CMAKE_SOURCE_DIR}/scripts/lava-replay-android.py run
			--serial emulator-5554
			--output-dir /tmp/lavatube-android-replay-smoke
			${CMAKE_BINARY_DIR}/tracing_headless2.api -- -B -w none)
	set_property(TEST android_replay_apk_smoke APPEND PROPERTY FIXTURES_REQUIRED tracing_headless2)
	set_tests_properties(android_replay_apk_smoke PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 RESOURCE_LOCK android_emulator)
endif()

# -- cleanup --

add_test(NAME cleanup_tmp COMMAND ${CMAKE_COMMAND} -E rm -f ${CMAKE_CURRENT_BINARY_DIR}/tmp_*.api)
set_tests_properties(cleanup_tmp PROPERTIES FIXTURES_CLEANUP cleanup_tmp)
