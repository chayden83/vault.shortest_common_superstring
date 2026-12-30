FetchContent_Declare(
  Catch2
  GIT_REPOSITORY https://github.com/catchorg/Catch2.git
  GIT_TAG        v3.8.1
)

FetchContent_MakeAvailable(Catch2)

add_executable(vault.core.tests)

target_sources(vault.core.tests PRIVATE
  uninitialized-algorithms.test.cpp
  uninitialized-fill.test.cpp
)

target_link_libraries(vault.core.tests PRIVATE
  Catch2::Catch2WithMain
  vault::core
)

add_test(vault.core.tests vault.core.tests)
