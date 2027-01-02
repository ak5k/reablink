cmake_minimum_required(VERSION 4.2)

set(USE_GIT_HOOKS ON)
set(INSTALL_AFTER_BUILD ON)
include(common/cmake/prepare.cmake)

project(
    reablink
    VERSION ${_version}
    LANGUAGES
        C
        CXX
)

set(TESTS_WITHOUT_MAIN ON)
set(REAPER_TESTS ON)
include(common/cmake/reaper-plugin.cmake)

FetchContent_Declare(
    link
    GIT_REPOSITORY https://github.com/Ableton/link
    GIT_TAG Link-3.1.5
    # Link is header-only here: AbletonLinkConfig.cmake is included below, and its
    # own CMakeLists.txt, which builds the examples, stays out.
    SOURCE_SUBDIR do_not_add_subdirectory
    SYSTEM
    EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(link)
include(${link_SOURCE_DIR}/AbletonLinkConfig.cmake)
target_link_libraries(${PROJECT_NAME}_lib PUBLIC Ableton::Link)
if(APPLE)
    # Asio otherwise uses thread-local variables, which macOS has only since 10.7.
    target_compile_definitions(${PROJECT_NAME}_lib PUBLIC ASIO_DISABLE_THREAD_KEYWORD_EXTENSION=1)
endif()
