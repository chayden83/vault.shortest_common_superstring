find_package(Boost COMPONENTS headers REQUIRED)

vault_add_header_only_library(vault.fam-vector)

target_sources(vault.fam-vector PUBLIC FILE_SET HEADERS BASE_DIRS ${PROJECT_SOURCE_DIR}/include FILES
  ${PROJECT_SOURCE_DIR}/include/vault/fam_vector/fam-vector.hpp
  ${PROJECT_SOURCE_DIR}/include/vault/fam_vector/unordered-flat-multimap.hpp
)

target_link_libraries(vault.fam-vector INTERFACE
  Boost::headers
  vault::core
)

vault_install_targets(
  TARGETS vault.fam-vector
)

vault_install_export()
