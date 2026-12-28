FetchContent_Declare(fu2
  GIT_REPOSITORY https://github.com/Naios/function2.git
  GIT_TAG 4.2.5
  EXCLUDE_FROM_ALL
)

FetchContent_MakeAvailable(fu2)

FetchContent_Declare(vault.pthash
  GIT_REPOSITORY https://github.com/chayden83/jermp.pthash.git
  EXCLUDE_FROM_ALL
)

FetchContent_MakeAvailable(vault.pthash)

FetchContent_Declare(xxhash
  GIT_REPOSITORY https://github.com/Cyan4973/xxHash.git
  GIT_TAG v0.8.3
  EXCLUDE_FROM_ALL
)

FetchContent_MakeAvailable(xxhash)

vault_add_library(vault.static_index)

target_sources(vault.static_index PRIVATE
  static_index.cpp
)

target_sources(vault.static_index PUBLIC FILE_SET HEADERS BASE_DIRS ${PROJECT_SOURCE_DIR}/include FILES
  ${PROJECT_SOURCE_DIR}/include/vault/static_index/static_index.hpp
)

target_include_directories(vault.static_index PRIVATE
  $<BUILD_INTERFACE:${xxhash_SOURCE_DIR}>
)

target_compile_definitions(vault.static_index PRIVATE
  XXH_INLINE_ALL
)

target_link_libraries(vault.static_index PRIVATE
  vault::pthash
)

target_link_libraries(vault.static_index PUBLIC
  function2
)

vault_install_targets(
  TARGETS vault.static_index
)

vault_install_export()
