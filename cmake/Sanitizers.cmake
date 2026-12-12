# Global sanitizer configuration. Applied to every target (including
# third-party code built from source) so that instrumentation is consistent,
# which ThreadSanitizer in particular requires.

if(HTE_SANITIZE)
    if(HTE_SANITIZE MATCHES "thread" AND HTE_SANITIZE MATCHES "address")
        message(FATAL_ERROR "ThreadSanitizer cannot be combined with AddressSanitizer")
    endif()

    message(STATUS "HTE: enabling sanitizers: ${HTE_SANITIZE}")
    add_compile_options(
        -fsanitize=${HTE_SANITIZE}
        -fno-omit-frame-pointer
        -fno-sanitize-recover=all)
    add_link_options(-fsanitize=${HTE_SANITIZE})
endif()
