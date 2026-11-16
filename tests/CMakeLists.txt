# test targets without set_default_target_properties(): C++20 like everything else (older compilers default
# to C++14, e.g. GCC 8 on RHEL 8)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(WITH_FUZZERS)
	add_subdirectory(libfuzzer)
endif()

add_subdirectory(unit)

if(WITH_TESTS)
	add_subdirectory(cmake)
endif()
