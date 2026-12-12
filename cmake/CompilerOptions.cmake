# Per-target compiler configuration. Warnings are applied to project targets
# only, never to third-party code.

function(hte_configure_target target)
    if(MSVC)
        message(FATAL_ERROR "MSVC is not supported; use GCC or Clang")
    endif()

    target_compile_options(${target} PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wconversion
        -Wsign-conversion
        -Wshadow
        -Wnon-virtual-dtor
        -Wold-style-cast
        -Wcast-align
        -Woverloaded-virtual
        -Wdouble-promotion
        -Wimplicit-fallthrough
        -Wformat=2)

    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(${target} PRIVATE
            -Wduplicated-cond
            -Wduplicated-branches
            -Wlogical-op
            -Wuseless-cast)
    endif()

    if(HTE_WARNINGS_AS_ERRORS)
        target_compile_options(${target} PRIVATE -Werror)
    endif()

    if(HTE_NATIVE_ARCH)
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
            target_compile_options(${target} PRIVATE -mcpu=native)
        else()
            target_compile_options(${target} PRIVATE -march=native)
        endif()
    endif()
endfunction()
