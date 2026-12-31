cmake_minimum_required(VERSION 3.28)

find_package(Git REQUIRED)
execute_process(
    COMMAND ${GIT_EXECUTABLE} describe --tags --abbrev=0 --match "v[0-9]*"
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    OUTPUT_VARIABLE GIT_VERSION_TAG
    ERROR_QUIET
)
if(GIT_VERSION_TAG MATCHES "^v([0-9]+\\.[0-9]+\\.[0-9]+)")
    set(GIT_VERSION ${CMAKE_MATCH_1})
else()
    message(
        WARNING
        "No version tag found, as in a shallow clone or a source archive: building version 0.0.0"
    )
    set(GIT_VERSION 0.0.0)
endif()

project(reablink VERSION ${GIT_VERSION} LANGUAGES C CXX)

set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET "hidden")
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

include(FetchContent)

FetchContent_Declare(
    link
    GIT_REPOSITORY https://github.com/Ableton/link
    GIT_TAG Link-3.1.5
    # Link is header-only here: AbletonLinkConfig.cmake is included below, and its
    # own CMakeLists.txt, which builds the examples, stays out.
    SOURCE_SUBDIR
    do_not_add_subdirectory
    SYSTEM
    EXCLUDE_FROM_ALL
)

FetchContent_Declare(
    WDL
    GIT_REPOSITORY https://github.com/justinfrankel/WDL
    GIT_TAG origin/main
    SYSTEM
    EXCLUDE_FROM_ALL
)

FetchContent_Declare(
    reaper-sdk
    GIT_REPOSITORY https://github.com/justinfrankel/reaper-sdk
    GIT_TAG origin/main
    SYSTEM
    EXCLUDE_FROM_ALL
)

FetchContent_MakeAvailable(link WDL reaper-sdk)

# WDL and reaper-sdk follow a branch, so the log has to tell what a build contains.
foreach(dependency wdl reaper-sdk)
    execute_process(
        COMMAND ${GIT_EXECUTABLE} log -1 --format=%H
        WORKING_DIRECTORY ${${dependency}_SOURCE_DIR}
        OUTPUT_VARIABLE DEPENDENCY_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    message(STATUS "${dependency} commit: ${DEPENDENCY_COMMIT}")
endforeach()

if(NOT WIN32)
    # reaper_plugin.h includes ../WDL/swell/swell.h.
    file(
        CREATE_LINK "${wdl_SOURCE_DIR}/WDL" "${reaper-sdk_SOURCE_DIR}/WDL"
        SYMBOLIC
    )
endif()

add_library(reaper-sdk IMPORTED INTERFACE)
target_include_directories(
    reaper-sdk
    SYSTEM
    INTERFACE ${reaper-sdk_SOURCE_DIR}/sdk
)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

find_package(WDL REQUIRED)

target_link_libraries(reaper-sdk INTERFACE WDL::WDL)

set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_MINSIZEREL ON)
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO ON)

option(WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

include(${link_SOURCE_DIR}/AbletonLinkConfig.cmake)

add_library(${PROJECT_NAME}_lib STATIC)
add_library(${PROJECT_NAME} SHARED)
add_subdirectory(src)

configure_file(
    "${PROJECT_SOURCE_DIR}/config.h.in"
    "${PROJECT_BINARY_DIR}/config.h"
)

target_include_directories(
    ${PROJECT_NAME}_lib
    PUBLIC ${PROJECT_SOURCE_DIR}/src
    PRIVATE ${PROJECT_BINARY_DIR}
)
target_link_libraries(${PROJECT_NAME}_lib PUBLIC reaper-sdk Ableton::Link)
target_link_libraries(${PROJECT_NAME} PRIVATE ${PROJECT_NAME}_lib)

include(CTest)
set(OWNED_TARGETS ${PROJECT_NAME}_lib ${PROJECT_NAME})
if(BUILD_TESTING)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest
        GIT_TAG origin/main
        GIT_SHALLOW TRUE
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    set(INSTALL_GTEST OFF)
    FetchContent_MakeAvailable(googletest)

    add_executable(${PROJECT_NAME}_tests)
    file(
        GLOB_RECURSE TEST_SOURCES
        CONFIGURE_DEPENDS
        "src/*_test.cpp"
        "src/testing/*.cpp"
    )
    target_sources(${PROJECT_NAME}_tests PRIVATE ${TEST_SOURCES})
    target_link_libraries(
        ${PROJECT_NAME}_tests
        PRIVATE ${PROJECT_NAME}_lib GTest::gtest_main
    )
    include(GoogleTest)
    gtest_discover_tests(${PROJECT_NAME}_tests DISCOVERY_MODE PRE_TEST)
    list(APPEND OWNED_TARGETS ${PROJECT_NAME}_tests)
endif()

foreach(target ${OWNED_TARGETS})
    target_compile_features(${target} PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(
            ${target}
            PRIVATE
                /W3
                $<$<BOOL:${WARNINGS_AS_ERRORS}>:/WX>
                # Numeric conversions
                /wd4018
                /wd4244
                /wd4267
                /wd4305
                /wd4838
                # "Unsafe" standard C functions such as fopen
                /wd4996
                /EHsc
                # Optimized debugging, pooled strings, COMDAT functions
                $<$<NOT:$<CONFIG:Debug>>:/Zo>
                $<$<NOT:$<CONFIG:Debug>>:/GF>
                $<$<NOT:$<CONFIG:Debug>>:/Gy>
                $<$<NOT:$<CONFIG:Debug>>:/Zc:inline>
        )
    else()
        target_compile_options(
            ${target}
            PRIVATE
                -Wall
                -Wextra
                $<$<BOOL:${WARNINGS_AS_ERRORS}>:-Werror>
                -Wno-conversion
                -Wno-sign-conversion
                -Wno-sign-compare
                -Wno-float-conversion
                -Wno-narrowing
                $<$<CXX_COMPILER_ID:GNU>:-Wno-arith-conversion>
                # REAPER and WDL expect a signed char, also on ARM.
                $<$<PLATFORM_ID:Linux>:-fno-unsigned-char>
                # Compilers from Ubuntu's amd64v3 packages, as on GitHub's runners,
                # target CPUs with AVX2 by default. REAPER also runs on older CPUs.
                $<$<AND:$<PLATFORM_ID:Linux>,$<STREQUAL:${CMAKE_SYSTEM_PROCESSOR},x86_64>>:-march=x86-64>
        )
    endif()
endforeach()

if(MSVC)
    target_link_options(
        ${PROJECT_NAME}
        PRIVATE
            # Drop unreferenced code and duplicate sections
            $<$<NOT:$<CONFIG:Debug>>:/OPT:REF>
            $<$<NOT:$<CONFIG:Debug>>:/OPT:ICF>
            # Store the file name of the PDB instead of its full path
            /PDBALTPATH:%_PDB%
    )
endif()

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    if(WIN32)
        set(USER_CONFIG_DIR "$ENV{APPDATA}")
    elseif(APPLE)
        set(USER_CONFIG_DIR "~/Library/Application Support")
    else()
        set(USER_CONFIG_DIR "~/.config")
    endif()

    set(CMAKE_INSTALL_PREFIX
        "${USER_CONFIG_DIR}/REAPER"
        CACHE PATH
        "REAPER resource path where to install ReaPack"
        FORCE
    )
endif()

if(CMAKE_OSX_ARCHITECTURES)
    list(JOIN CMAKE_OSX_ARCHITECTURES "-" ARCH_NAME)
elseif(MSVC_CXX_ARCHITECTURE_ID)
    set(ARCH_NAME ${MSVC_CXX_ARCHITECTURE_ID})
else()
    set(ARCH_NAME ${CMAKE_SYSTEM_PROCESSOR})
endif()

string(TOLOWER "${ARCH_NAME}" ARCH_NAME)
set_target_properties(
    ${PROJECT_NAME}
    PROPERTIES
        PREFIX
            "" # disable the "lib" prefix
        OUTPUT_NAME "reaper_${PROJECT_NAME}-${ARCH_NAME}"
)

set(REAPER_USER_PLUGINS "UserPlugins")
install(
    TARGETS ${PROJECT_NAME}
    COMPONENT ${PROJECT_NAME}
    RUNTIME
        DESTINATION
            "${REAPER_USER_PLUGINS}" # Windows .dll
    LIBRARY
        DESTINATION
            "${REAPER_USER_PLUGINS}" # Linux .so/macOS .dylib
)

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/scripts/ReaBlink_Monitor.lua
    ${CMAKE_CURRENT_BINARY_DIR}/ReaBlink_Monitor_init.lua
    COPYONLY
)
install(
    FILES "${CMAKE_CURRENT_BINARY_DIR}/ReaBlink_Monitor_init.lua"
    COMPONENT ${PROJECT_NAME}
    DESTINATION "${REAPER_USER_PLUGINS}"
)

# Set the component as required
set(CPACK_COMPONENT_${PROJECT_NAME}_REQUIRED ON)
if(WIN32)
    install(
        FILES $<TARGET_PDB_FILE:${PROJECT_NAME}>
        COMPONENT ${PROJECT_NAME}
        DESTINATION "${REAPER_USER_PLUGINS}"
        OPTIONAL
    )
endif()

if(APPLE)
    set(CPACK_PACKAGING_INSTALL_PREFIX "/Library/Application Support/REAPER")
    set(CPACK_COMPONENTS_ALL ${PROJECT_NAME})
    set(CPACK_GENERATOR productbuild)
elseif(WIN32)
    set(CPACK_GENERATOR NSIS)
else()
    set(CPACK_GENERATOR TXZ)
endif()

if(CMAKE_SIZEOF_VOID_P EQUAL "8")
    set(CPUBITS "64")
else()
    set(CPUBITS "32")
endif()

if(${CMAKE_SYSTEM_NAME} MATCHES "Darwin")
    set(CPACK_PACKAGE_FILE_NAME "${PROJECT_NAME}-${PROJECT_VERSION}-macOS")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/README.md")
    execute_process(
        COMMAND
            ${CMAKE_COMMAND} -E create_symlink
            # source
            "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
            # target
            "${CMAKE_CURRENT_BINARY_DIR}/link_readme.txt"
    )
    set(CPACK_RESOURCE_FILE_README
        "${CMAKE_CURRENT_BINARY_DIR}/link_readme.txt"
    )
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
    execute_process(
        COMMAND
            ${CMAKE_COMMAND} -E create_symlink
            # source
            "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
            # target
            "${CMAKE_CURRENT_BINARY_DIR}/link_license.txt"
    )
    set(CPACK_RESOURCE_FILE_LICENSE
        "${CMAKE_CURRENT_BINARY_DIR}/link_license.txt"
    )
endif()

set(CPACK_NSIS_PACKAGE_NAME "${PROJECT_NAME}")
set(CPACK_NSIS_CPUBITS ${CPUBITS})

include(CPack)
