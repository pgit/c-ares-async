// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// The library is linked into this program, and into a shared library that the program uses as well,
// so there are two copies of the category of the c-ares status codes -- and a code that comes out
// of the one has to compare equal to the same code made by the other all the same.
//
#include "shared_library.hpp"

#include <c_ares_async/error.hpp>

#include <ares.h>

#include <gtest/gtest.h>

TEST(SharedLibrary, HasTheSameCategory)
{
   EXPECT_TRUE(ares_category_of_shared_library() == c_ares_async::ares_category());
}

TEST(SharedLibrary, MakesTheSameCodes)
{
   EXPECT_EQ(ares_error_of_shared_library(ARES_ENOTFOUND),
             c_ares_async::make_ares_error(ARES_ENOTFOUND));
   EXPECT_NE(ares_error_of_shared_library(ARES_ENOTFOUND),
             c_ares_async::make_ares_error(ARES_ETIMEOUT));
}
