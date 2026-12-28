FetchContent_Declare(
  Catch2
  GIT_REPOSITORY https://github.com/catchorg/Catch2.git
  GIT_TAG        v3.8.1
)

FetchContent_MakeAvailable(Catch2)

add_executable(vault.fam-vector.tests)

target_sources(vault.fam-vector.tests PRIVATE
  fam-vector.test.cpp
  unordered-flat-multimap.test.cpp
)

target_link_libraries(vault.fam-vector.tests PRIVATE
  Catch2::Catch2WithMain
  vault::fam-vector
)

add_test(vault.fam-vector.tests vault.fam-vector.tests)
