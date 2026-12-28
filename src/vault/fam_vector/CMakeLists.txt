vault_add_library(vault.fam-vector)

target_sources(vault.fam-vector PRIVATE
  implicit_btree_layout_policy.cpp
)

target_sources(vault.fam-vector PUBLIC FILE_SET HEADERS BASE_DIRS ${PROJECT_SOURCE_DIR}/include FILES
  ${PROJECT_SOURCE_DIR}/include/vault/fam-vector/fam-vector.hpp
  ${PROJECT_SOURCE_DIR}/include/vault/fam-vector/uninitialized-copy.hpp
  ${PROJECT_SOURCE_DIR}/include/vault/fam-vector/uninitialized-relocate.hpp
)

vault_install_targets(
  TARGETS vault.fam-vector
)

vault_install_export()
