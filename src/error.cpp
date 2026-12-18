// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

#include <c_ares_async/error.hpp>

#include <string>

namespace c_ares_async
{

namespace detail
{

class ares_error_category final : public error_category
{
public:
   const char* name() const noexcept override { return "c-ares"; }
   std::string message(int value) const override { return ares_strerror(value); }
};

//
// std::error_category compares by address, so there has to be one object, and a static library may
// well be linked into a program and into the shared libraries it uses. Being inline and visible
// is what has the dynamic linker bind them all to the same: a static variable would be one each.
//
[[gnu::visibility("default")]] inline const ares_error_category category;

} // namespace detail

const error_category& ares_category() noexcept { return detail::category; }

error_code make_ares_error(int status) noexcept
{
   return {status, ares_category()}; // ARES_SUCCESS is 0, so this stays falsy on success
}

} // namespace c_ares_async
