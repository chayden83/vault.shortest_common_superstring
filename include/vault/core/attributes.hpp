#pragma once

#ifndef VAULT_LIFETIMEBOUND
#  if defined(__has_cpp_attribute)
#    if __has_cpp_attribute(clang::lifetimebound)
#      define VAULT_LIFETIMEBOUND [[clang::lifetimebound]]
#    else
#      define VAULT_LIFETIMEBOUND
#    endif
#  else
#    define VAULT_LIFETIMEBOUND
#  endif
#endif

#ifndef VAULT_GSL_OWNER
#  if defined(__has_cpp_attribute)
#    if __has_cpp_attribute(gsl::Owner)
#      define VAULT_GSL_OWNER [[gsl::Owner]]
#    else
#      define VAULT_GSL_OWNER
#    endif
#  else
#    define VAULT_GSL_OWNER
#  endif
#endif

#ifndef VAULT_NO_UNIQUE_ADDRESS
#  if defined(_MSC_VER) && _MSC_VER >= 1929
#    define VAULT_NO_UNIQUE_ADDRESS [[msvc::no_unique_address]]
#  elif defined(__has_cpp_attribute)
#    if __has_cpp_attribute(no_unique_address)
#      define VAULT_NO_UNIQUE_ADDRESS [[no_unique_address]]
#    else
#      define VAULT_NO_UNIQUE_ADDRESS
#    endif
#  else
#    define VAULT_NO_UNIQUE_ADDRESS
#  endif
#endif

#ifndef VAULT_NOINLINE
#  if defined(_MSC_VER)
#    define VAULT_NOINLINE __declspec(noinline)
#  else
#    define VAULT_NOINLINE __attribute__((noinline))
#  endif
#endif
