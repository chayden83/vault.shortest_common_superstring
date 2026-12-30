vault_add_header_only_library(vault.core)

target_sources(vault.core PUBLIC FILE_SET HEADERS BASE_DIRS ${PROJECT_SOURCE_DIR}/include FILES
  ${PROJECT_SOURCE_DIR}/include/vault/core/attributes.hpp
  ${PROJECT_SOURCE_DIR}/include/vault/core/concepts.hpp
  ${PROJECT_SOURCE_DIR}/include/vault/core/destroy.hpp
  ${PROJECT_SOURCE_DIR}/include/vault/core/lifetime.hpp
  ${PROJECT_SOURCE_DIR}/include/vault/core/uninitialized-fill.hpp
  ${PROJECT_SOURCE_DIR}/include/vault/core/uninitialized-copy.hpp
  ${PROJECT_SOURCE_DIR}/include/vault/core/uninitialized-relocate.hpp
)

vault_install_targets(
  TARGETS vault.core
)

vault_install_export()
