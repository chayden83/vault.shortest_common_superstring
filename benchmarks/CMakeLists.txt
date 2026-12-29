# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

set(BENCHMARK_ENABLE_TESTING OFF)
set(BENCHMARK_ENABLE_INSTALL OFF)

FetchContent_Declare(googlebench
  GIT_REPOSITORY https://github.com/google/benchmark.git
  GIT_TAG v1.9.4
  EXCLUDE_FROM_ALL
  SYSTEM
)

FetchContent_MakeAvailable(googlebench)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(benchmark PRIVATE -Wno-error=pedantic -Wno-c2y-extensions)
  target_compile_options(benchmark_main PRIVATE -Wno-error=pedantic -Wno-c2y-extensions)
endif()

set(ALL_BENCHMARKS
  map_view
  flat_map
#  static_index
  frozen_vector
  fsst_dictionary
  segmented_vector
  shortest_common_superstring
  fam_vector
  unordered_flat_multimap
  unroll
  proxy_sort
)

message(STATUS "${PROJECT_NAME}: Benchmarks to be built: ${ALL_BENCHMARKS}")

add_custom_target(vault.shortest_common_superstring.benchmarks)

foreach(benchmark ${ALL_BENCHMARKS})
  add_executable(vault.shortest_common_superstring.benchmarks.${benchmark}.exe)
  
  target_sources(vault.shortest_common_superstring.benchmarks.${benchmark}.exe PRIVATE
    benchmarks.${benchmark}.cpp
  )

  target_link_libraries(vault.shortest_common_superstring.benchmarks.${benchmark}.exe PRIVATE
    range-v3::range-v3
    benchmark::benchmark
    benchmark::benchmark_main
    vault::map_view
    vault::flat_map
    vault::static_index
    vault::frozen_vector
    vault::segmented_vector
    vault::fam-vector
    vault::shortest_common_superstring
    vault::shortest_common_superstring.internal
  )

  add_custom_target(vault.shortest_common_superstring.benchmarks.${benchmark}
    COMMAND vault.shortest_common_superstring.benchmarks.${benchmark}.exe
  )

  add_dependencies(vault.shortest_common_superstring.benchmarks
    vault.shortest_common_superstring.benchmarks.${benchmark}
  )
endforeach()

target_sources(vault.shortest_common_superstring.benchmarks.map_view.exe PRIVATE
  benchmarks.map_view.hpp
  benchmarks.map_view.cpp
  benchmarks.map_view.impl.cpp
)

if(PROJECT_IS_TOP_LEVEL)
  if(NOT TARGET vault.benchmarks)
    add_custom_target(vault.benchmarks)
  endif()

  if(NOT TARGET benchmarks)
    add_custom_target(benchmarks)
  endif()

  add_dependencies(vault.benchmarks vault.shortest_common_superstring.benchmarks)
  add_dependencies(      benchmarks                             vault.benchmarks)
endif()
