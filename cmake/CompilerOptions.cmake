# Per-target compiler configuration. Warnings are applied to project targets
# only, never to third-party code.

include(CheckCXXCompilerFlag)
# GCC reports omitted designated-initializer fields via -Wextra; Clang needs
# this flag (Clang 19+), otherwise such code builds on macOS but fails in CI.
check_cxx_compiler_flag(-Wmissing-designated-field-initializers
                        HTE_HAS_WMISSING_DESIGNATED_FIELD_INITIALIZERS)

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

    if(HTE_HAS_WMISSING_DESIGNATED_FIELD_INITIALIZERS)
        target_compile_options(${target} PRIVATE -Wmissing-designated-field-initializers)
    endif()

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
