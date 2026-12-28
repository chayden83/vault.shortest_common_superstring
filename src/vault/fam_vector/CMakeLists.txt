FetchContent_Declare(tagged_ptr
  GIT_REPOSITORY https://github.com/marzer/tagged_ptr
  GIT_TAG HEAD
  EXCLUDE_FROM_ALL
)

FetchContent_MakeAvailable(tagged_ptr)

vault_add_header_only_library(vault.fam-vector)

target_sources(vault.fam-vector PUBLIC FILE_SET HEADERS BASE_DIRS ${PROJECT_SOURCE_DIR}/include FILES
  ${PROJECT_SOURCE_DIR}/include/vault/fam_vector/fam-vector.hpp
  ${PROJECT_SOURCE_DIR}/include/vault/fam_vector/uninitialized-copy.hpp
  ${PROJECT_SOURCE_DIR}/include/vault/fam_vector/uninitialized-relocate.hpp
)

target_include_directories(vault.fam-vector INTERFACE
  $<BUILD_INTERFACE:${CMAKE_BINARY_DIR}/_deps/tagged_ptr-src/include>
)

vault_install_targets(
  TARGETS vault.fam-vector
)

vault_install_export()
