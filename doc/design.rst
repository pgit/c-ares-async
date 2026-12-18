.. cpp:namespace:: c_ares_async

How the integration works
=========================

c-ares is told about nothing but its own sockets, and is driven entirely from the event loop of
the application. :src:`src/resolver.cpp` holds all of it:

* the channel is created with ``ARES_OPT_SOCK_STATE_CB``, so c-ares reports every socket it opens,
  closes, or changes its read/write interest on -- no c-ares event thread is involved;
* each such socket gets an :cpp:class:`io_descriptor` from the backend, which does not own the
  socket, waits for readiness on it, and is detached again before c-ares closes it;
* :cpp:func:`resolver::run` waits for all of them, and for the next timeout, which is what
  ``ares_timeout()`` says;
* whatever comes first is fed back with `ares_process_fds()
  <https://c-ares.org/docs/ares_process_fds.html>`__, with no events for the timeout;
* the socket functions of the channel are our own (:src:`src/socket_functions.hpp`), for one
  reason: they turn TCP fast open down. Fast open makes a socket writable before its connection is
  up, and the write event is what c-ares takes for the connect having finished -- told otherwise, it
  writes the query a second time and drops the connection. DNS over TLS installs socket functions of
  its own, which refuse it just the same.

Which event loop that is makes no difference to any of it, see :doc:`event-loops`.

The loop in run()
-----------------

:cpp:func:`resolver::run` is structured concurrency with nothing but combinators. Each time round, it
makes a wait for everything that there is to wait for -- every socket in each direction that c-ares,
or the TLS handshake, is interested in, the next timeout, and a wakeup -- and races them with
``capy::when_any``. The first one that is through wins, the others are stopped, and ``when_any``
comes back once every one of them is through. Then c-ares hears of what has won, and it starts over.

The wakeup is for whatever changes while it waits: a lookup that has sent its query, or a socket
that c-ares has opened. It is a ``capy::async_waker``.

That stops and starts a wait for every socket on every event, which a set of tasks that can grow and
shrink while it runs would do without. Capy has no such thing, and a resolver has a socket or two at
a time.

What it buys is that nothing is pending while c-ares is called, and nothing is left once
:cpp:func:`run() <resolver::run>` is through. c-ares needs the one: it must not be re-entered, and a
wait that called ``ares_process_fds()`` from inside one that is running already would have c-ares
close its connections underneath itself. That is not far-fetched, as c-ares hands over its sockets
from inside of there, and a wait for one that is ready already may complete right where it starts. The
other is what keeps the lifetime of a resolver simple, see below.

Completion
----------

c-ares calls back from inside ``ares_getaddrinfo()`` or ``ares_process_fds()``, and whoever waits for
the answer would call right back into it if it were resumed in there. So a lookup leaves its result in
the frame of the coroutine that awaits it, and posts that to its executor, see
:src:`src/completion.hpp`.

For a name that c-ares can answer without a query -- an address, ``localhost``, an entry of
``/etc/hosts`` -- it calls back before the initiating function has even returned. Nothing is posted
then: the coroutine goes on once that function is through.

Cancellation
------------

Cancellation works, but only bluntly: c-ares has no handle for an individual ``ares_getaddrinfo()``
request, so cancelling one calls ``ares_cancel()``, which takes every pending query on the channel
with it -- the lookups of every other name in flight included. Each of them completes with
:cpp:var:`errors::canceled`, which is what ``ARES_ECANCELLED`` and ``ARES_EDESTRUCTION`` are
reported as. It compares equal to ``errc::operation_canceled``.

What does the cancelling is the ``std::stop_token`` of the awaiting coroutine. For an operation of
Asio's, :cpp:func:`capy_spawn` triggers that on a cancellation of the terminal type. A partial or
total cancellation alone promises a state that a coroutine cannot keep, and is ignored, which is what
Asio asks of an operation that does not support it.

A stop request that arrives once a lookup has completed, with its coroutine still to be resumed,
would take the lookups that are still pending with it. So the completion takes the stop callback
back first.

That puts some weight on ``ares_cancel()``, which is worth knowing about:
`GHSA-6wfj-rwm7-3542 <https://github.com/c-ares/c-ares/security/advisories/GHSA-6wfj-rwm7-3542>`__
is a use-after-free/double-free in c-ares' query-completion handling, where a query's callback
runs while the query is still linked into the channel, and one of the two documented triggers is
an application calling ``ares_cancel()``. It affects everything after 1.32.3 and is fixed in
**1.34.7** -- CMake warns about it where it finds an earlier one.

Lifetime
--------

Nothing of a resolver goes on by itself. What it waits for, it waits for in :cpp:func:`run()
<resolver::run>`, and that is through before the resolver goes: ``when_any`` sees to it, or
:cpp:func:`resolver::join`. So no wait ever finds the resolver gone, and there is nothing that would
have to ask.

When it is stopped, :cpp:func:`run() <resolver::run>` calls ``ares_cancel()``, as nothing would
complete the lookups that are still pending. With DNS over QUIC or HTTPS, it ends the connections as
well, and waits for that.

:cpp:func:`resolver::launch` is :cpp:func:`run() <resolver::run>` in a coroutine of its own, with a
stop source of its own, and :cpp:func:`resolver::join` requests the stop and waits for the end, see
:src:`src/background.hpp`. A destructor has no way to wait, so one that finds the resolver still
launched calls ``std::terminate``: going on would leave :cpp:func:`run() <resolver::run>` with a
resolver that is not there any more.

Destroying a resolver is ``ares_destroy()``, which fails what is pending with ``ARES_EDESTRUCTION``
and closes the sockets. The coroutines that wait for those lookups are posted like any other, so they
resume after the destructor has returned.

Logging
-------

The library writes nowhere. What it has to say -- the queries it starts and how they end, the
sockets c-ares opens, what a TLS handshake negotiated or why it failed -- goes to the function
given to :cpp:func:`resolver::set_logger`, and is not even formatted where there is none.

A library that is compiled
--------------------------

The interface is coroutines of Capy's on every event loop, so there is one library to compile, and
the headers have the declarations. What is behind a :cpp:class:`resolver` is in ``src/``, and the
class has a pointer to it. So a program compiles nothing of c-ares' integration or of the TLS
library, and no option of the build shows in a header: whether ``C_ARES_ASYNC_ANYHTTP`` is on makes
no difference to who uses the library, but for what its constructor takes.

* **The price is a virtual call for each wait,** which is nothing next to a DNS query.
* **Capy and Corosio are in the interface,** and neither has a stable ABI yet. A program has to be
  compiled with the commits that the library was, see :ref:`event-loop-constraints`.
* **The category of the c-ares codes is one object, although every shared library has a copy.** A
  static library may well be linked into a program and into the shared libraries it uses, and
  ``std::error_category`` compares by address: a code that one of them makes would compare unequal to
  the same code made elsewhere. The object is an inline variable with default visibility, so the
  dynamic linker binds every copy to the same one. :src:`test/shared_library_test.cpp` checks it
  across a shared library that is compiled with ``-fvisibility=hidden``.

Not done yet
------------

* Batching several ready descriptors into a single ``ares_process_fds()`` call -- one wait wins each
  time round, so each descriptor currently triggers a call of its own.
* DNS over QUIC and DNS over HTTPS on Asio's event loop, which take an anyhttp that has a backend of
  its own, see :doc:`event-loops`.
* Cancelling a single operation, see above.
* Anything but Linux: the sockets are waited on as POSIX descriptors, and the DNS over TLS
  transport creates its own with ``SOCK_NONBLOCK``.
