[![CI](https://github.com/pgit/c-ares-async/actions/workflows/ci.yml/badge.svg)](https://github.com/pgit/c-ares-async/actions/workflows/ci.yml)
[![Documentation](https://img.shields.io/badge/documentation-read-blue)](https://pgit.github.io/c-ares-async/)

# c-ares-async

A small, header-only wrapper around the [c-ares](https://c-ares.org/) DNS library that makes its
lookups asynchronous operations, using either
[Asio](https://www.boost.org/doc/libs/release/doc/html/boost_asio.html) or
[Corosio](https://github.com/cppalliance/corosio) as the async runtime.

> [!WARNING]
> This repository is purely experimental. It is not meant for production use, and anything in it
> can change or break at any time, without notice.

Asio's own `ip::tcp::resolver` runs `getaddrinfo()` on an internal thread: one lookup at a time,
blocking, and with addresses for an answer and nothing else. `c_ares_async::resolver` has c-ares do
the asking instead, driven by the event loop of the application -- no thread of its own, any
number of lookups in flight at once, and more to ask for than addresses:

* **addresses** of a host name, as endpoints to connect to;
* **HTTPS records** ([RFC 9460](https://www.rfc-editor.org/rfc/rfc9460)), which tell a client
  which protocols an endpoint speaks before it connects;
* over UDP and TCP, or over **DNS over TLS** ([RFC 7858](https://www.rfc-editor.org/rfc/rfc7858)),
  which c-ares has no transport for by itself -- and, where it is built with
  [anyhttp](https://github.com/pgit/anyhttp), over **DNS over QUIC**
  ([RFC 9250](https://www.rfc-editor.org/rfc/rfc9250)) and **DNS over HTTPS**
  ([RFC 8484](https://www.rfc-editor.org/rfc/rfc8484));
* as operations that take any completion token -- `use_awaitable`, `deferred`, `use_future`, a
  callback -- and can be cancelled.

On Corosio, which has [Capy](https://github.com/cppalliance/capy) as a dependency, the operations
are coroutines and nothing else. Which of the two runtimes is up to the program, one translation
unit at a time: the CMake targets `c_ares_async::asio` and `c_ares_async::corosio` each select
their own. Both can be in the same program, as everything is in an inline namespace of
the runtime's name. See [the Corosio runtime](doc/corosio.rst) for what the two map to.

## Example

```cpp
#include <c_ares_async.hpp>

#include <boost/asio.hpp>

#include <iostream>

namespace asio = boost::asio;

asio::awaitable<void> lookup(std::string host)
{
   c_ares_async::resolver resolver(co_await asio::this_coro::executor);

   const auto [ec, endpoints] =
      co_await resolver.async_resolve(host, "443", asio::as_tuple(asio::use_awaitable));

   if (ec)
      std::cerr << host << ": " << ec.message() << '\n';

   for (const auto& endpoint : endpoints)
      std::cout << host << ": " << endpoint << '\n';
}

int main()
{
   asio::io_context context;
   asio::co_spawn(context, lookup("example.com"), asio::detached);
   context.run();
}
```

Both runtimes have the same operation as a coroutine, which yields the error and the result as a
tuple -- `resolve()` and `resolve_https()`. On Corosio that is all there is, and the program around
it is Capy's:

```cpp
c_ares_async::Task<void> lookup(c_ares_async::Executor executor, std::string host)
{
   c_ares_async::resolver resolver(executor);

   const auto [ec, endpoints] = co_await resolver.resolve(host, "443");

   if (ec)
      std::cerr << host << ": " << ec.message() << '\n';

   for (const auto& endpoint : endpoints)
      std::cout << host << ": " << endpoint.address() << ':' << endpoint.port() << '\n';
}
```

[`example/asio/minimal.cpp`](example/asio/minimal.cpp) and
[`example/corosio/minimal.cpp`](example/corosio/minimal.cpp) are these two, going on to the HTTPS
record, and [`example/resolve`](example/resolve) is a command line with everything else: many
names at once, DNS over TLS, cancellation.

## Requirements

* Linux. Sockets are waited on as POSIX descriptors, and nothing else has been tried.
* A C++20 compiler and standard library. clang 23 with libc++ and GCC 14 with libstdc++ are the
  ones the tests run with.
* CMake 3.25 or later.
* [Boost](https://www.boost.org/) 1.88 or later for Asio, of which only headers are used. On
  Corosio there is no need for Boost: what is needed is
  [Capy](https://github.com/cppalliance/capy) and Corosio, which have no releases yet. This
  repository's own COROSIO build fetches them at pinned commits.
* [c-ares](https://c-ares.org/) 1.34 or later. Make that 1.34.7 where lookups get cancelled: up
  to there, `ares_cancel()` can run into
  [GHSA-6wfj-rwm7-3542](https://github.com/c-ares/c-ares/security/advisories/GHSA-6wfj-rwm7-3542),
  and CMake warns about it.
* [OpenSSL](https://www.openssl.org/) 3.2 or later, or [AWS-LC](https://github.com/aws/aws-lc),
  for DNS over TLS.

## Using it

There is nothing to build: the library is headers, and a program compiles what it uses of them.
With them installed, `find_package()` brings a target for each runtime and everything it depends
on. The runtime is a component, Asio unless Corosio is asked for:

```cmake
find_package(c_ares_async 0.1 REQUIRED)                      # c_ares_async::asio

target_link_libraries(app PRIVATE c_ares_async::asio)
```

```cmake
find_package(c_ares_async 0.1 REQUIRED COMPONENTS corosio)   # c_ares_async::corosio

target_link_libraries(app PRIVATE c_ares_async::corosio)
```

Corosio has no installed package yet, so the targets `Boost::corosio` and `Boost::capy` have to be
there before, from a build of Corosio that is part of the program's own.

The targets have the same names where the sources are part of the build instead, through
`add_subdirectory()` or `FetchContent`. Tests, examples and documentation are left out then:

```cmake
include(FetchContent)

FetchContent_Declare(
    c_ares_async
    GIT_REPOSITORY https://github.com/pgit/c-ares-async.git
    GIT_TAG <tag or commit>)
FetchContent_MakeAvailable(c_ares_async)

target_link_libraries(app PRIVATE c_ares_async::asio)
```

Either way the target asks for C++20, defines the macro that selects its runtime
(`C_ARES_ASYNC_ASIO` or `C_ARES_ASYNC_COROSIO`), and brings the include paths and libraries of the
runtime, of c-ares and of the TLS library. Without CMake, it takes the `include` directory, those
libraries, and `-DC_ARES_ASYNC_COROSIO=1` for Corosio -- nothing at all selects Asio. The headers
include those of the TLS library, which is how they tell OpenSSL and AWS-LC apart.

| Option | Default | |
| --- | --- | --- |
| `C_ARES_ASYNC_API` | `ASIO` | The I/O runtime to build the tests and examples on, `ASIO` or `COROSIO`, see [doc/corosio.rst](doc/corosio.rst). A COROSIO build fetches Capy and Corosio, unless they are there already. The runtime targets are there wherever their runtime is, whichever this is. |
| `C_ARES_ASYNC_TLS` | `OpenSSL` | The TLS library that the targets link, `OpenSSL` or `AWS-LC`. `ssl_ROOT` says where the latter is installed. |
| `C_ARES_ASYNC_ANYHTTP` | `OFF` | Adds DNS over QUIC and DNS over HTTPS: fetches and builds anyhttp, for its QUIC and its HTTP client (and with it Capy and Boost.HTTP), and makes the target `c_ares_async::anyhttp`, which the tests and examples then link. On either runtime, on Corosio with OpenSSL only, and not installed. See [doc/dns-over-quic.rst](doc/dns-over-quic.rst) and [doc/dns-over-https.rst](doc/dns-over-https.rst). |
| `C_ARES_ASYNC_BUILD_TESTS` | top-level only | Builds the tests. Also off where `BUILD_TESTING` is. |
| `C_ARES_ASYNC_BUILD_EXAMPLES` | top-level only | Builds the examples. |
| `C_ARES_ASYNC_BUILD_DOCS` | top-level only | Builds the code of the guide, and adds the `docs` target where there is a `doxygen` and a `python3` to make them with. |
| `C_ARES_ASYNC_INSTALL` | top-level only | Generates the install rules: the headers and the CMake package, for both runtimes. |

## Building, testing, installing

The build files set no compiler and no flags of their own. What the repository is developed with
is in [`CMakePresets.json`](CMakePresets.json), for the toolchain that the devcontainer brings
(clang, libc++, Boost, c-ares, OpenSSL, AWS-LC, GoogleTest):

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

| Preset | Directory | |
| --- | --- | --- |
| `dev` | `build` | Debug, AWS-LC. The one to work with. |
| `release` | `build-release` | The same, optimized. |
| `asan` | `build-asan` | With the address and undefined behaviour sanitizers. |
| `tsan` | `build-tsan` | With the thread sanitizer. |
| `openssl` | `build-openssl` | OpenSSL instead of AWS-LC. |
| `gcc` | `build-gcc` | GCC and libstdc++. |
| `corosio` | `build-corosio` | The tests and examples on Corosio instead of Asio. |
| `corosio-asan` | `build-corosio-asan` | The same, with the address and undefined behaviour sanitizers. |

Anywhere else it is a CMake project like any other:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
cmake --install build --prefix /usr/local
```

The tests need no network. They ask a DNS server of their own, which runs in the test on the
loopback interface and answers over UDP, TCP and TLS. [GoogleTest](https://github.com/google/googletest)
is used where it is installed and fetched where it is not. Two of the tests build a project of
their own, [`test/cmake_test`](test/cmake_test), against the installed headers and against the
source tree, on the runtime of the build -- which is what keeps the CMake snippets above true.
Others compile the headers into a shared library of their own, and, in a COROSIO build, put a
lookup on Asio into the same program as the ones on Corosio.

## Documentation

`cmake --build build --target docs` makes all of it into one site with
[Sphinx](https://www.sphinx-doc.org), see [doc](doc/README.md):

* [The programmer's guide](doc/programmers-guide.rst): what a program does with the library, step
  by step and with code. This is the place to start.
* [The API reference](doc/reference.rst), made from the comments in
  [`include/c_ares_async`](include/c_ares_async) by [Doxygen](https://www.doxygen.nl).
* [How the integration works](doc/design.rst): c-ares in an event loop.
* [The Corosio runtime](doc/corosio.rst): the second runtime, and what porting to it found.
* [HTTPS records](doc/https-records.rst)
* [DNS over TLS](doc/dns-over-tls.rst)
* [DNS over QUIC](doc/dns-over-quic.rst)
* [DNS over HTTPS](doc/dns-over-https.rst)

## Good to know

* **Cancelling one lookup cancels all of them.** c-ares has no handle for a single request, so
  what a cancellation can do is `ares_cancel()`, for the whole resolver. Every pending operation
  then completes with `c_ares_async::errors::canceled`, which compares equal to
  `errc::operation_canceled` on either runtime. On Asio, only a terminal cancellation counts.
* **A resolver is for one thread at a time,** and any number of them may be in use at once. Where
  the context runs on several threads, make the resolver's executor a strand -- a `capy::strand` on
  Corosio, which the resolver takes as it is -- and use the resolver from inside it only, cancelling
  included. The resolver calls neither `ares_library_init()` nor `ares_library_cleanup()`, which
  are not thread safe.
* **A lookup is not complete until the context ran its handler**, including where a resolver is
  destroyed with lookups pending: they complete as cancelled, but not from inside the destructor.
* **A translation unit that includes `resolver.hpp` compiles the resolver.** That is what being
  headers only comes to: with clang, about half a second more to parse than the declarations alone
  would take, and one to three seconds more to compile where a resolver is made, depending on the
  optimization. Keep the includes to the translation units that use one.
* **The library does not log.** What it would have logged goes to the function given to
  `resolver::set_logger()`, which is where the reason for a failed TLS handshake is to be found.
* **There is no promise of a stable interface before 1.0.** The minor version is part of the name
  of the shared library until then, and `find_package(c_ares_async 0.1)` does not accept 0.2.

## License

Distributed under the Boost Software License, Version 1.0. See [LICENSE_1_0.txt](LICENSE_1_0.txt)
or https://www.boost.org/LICENSE_1_0.txt.
