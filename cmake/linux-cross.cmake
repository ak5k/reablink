if(NOT DEFINED ENV{ARCH})
    message(FATAL_ERROR "The ARCH environment variable is not set.")
endif()

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR $ENV{ARCH})

if($ENV{ARCH} STREQUAL "i686")
    # The x87 unit keeps extra precision, so equal tempos could compare as different.
    set(CMAKE_C_FLAGS "-m32 -msse2 -mfpmath=sse")
    set(CMAKE_CXX_FLAGS "-m32 -msse2 -mfpmath=sse")
elseif(NOT DEFINED ENV{TOOLCHAIN_PREFIX})
    message(FATAL_ERROR "The TOOLCHAIN_PREFIX environment variable is not set.")
else()
    set(CMAKE_C_COMPILER $ENV{TOOLCHAIN_PREFIX}-gcc)
    set(CMAKE_CXX_COMPILER $ENV{TOOLCHAIN_PREFIX}-g++)
endif()

if(DEFINED ENV{TOOLCHAIN_PREFIX})
    set(CMAKE_FIND_ROOT_PATH /usr/$ENV{TOOLCHAIN_PREFIX})
    set(CMAKE_LIBRARY_PATH /usr/lib/$ENV{TOOLCHAIN_PREFIX})
    set(CMAKE_INCLUDE_PATH /usr/include/$ENV{TOOLCHAIN_PREFIX})
endif()
