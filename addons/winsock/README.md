# Winsock add-on

An optional module that gives 32-bit guest DLLs the classic Winsock calls, `wsock32.dll` and `ws2_32.dll`, on the host's own sockets: Winsock on Windows, BSD sockets on Linux. It is not part of the bridge32 core. It is built only on the public API in `include/bridge32/bridge32.h`, it is off unless you build it, and a guest gets network access only when its host turns it on.

The first user is a Quake 2 mod (Action Quake 2) whose game DLL imports Winsock directly.

## Building and using it

```sh
cmake -S . -B build -DBRIDGE32_WINSOCK=ON
cmake --build build
```

That adds the library `bridge32_winsock` (it links `bridge32`, and `ws2_32` on Windows). In the host:

```c
#include "bridge32/winsock.h"

b32_process *p = b32_process_create(&cfg);
b32_process_add_win32(p, &wcfg);   /* kernel32 and the C runtime: needed */
b32_winsock_add(p);                /* wsock32 and ws2_32                 */
/* host overrides of single functions go here, after the add-on */
b32_process_load(p, "gamex86.dll", data, size, 0, &m);
...
b32_process_destroy(p);            /* also closes the guest's sockets    */
```

A host that would rather send the guest's networking through its own code can leave the add-on out, or keep it and replace single functions with `b32_process_add_import_sig`. Replace them by ordinal too (`b32_process_add_import_ordinal_sig`): MSVC's `ws2_32.lib` and `wsock32.lib` import most of these by ordinal.

## What it provides

Under both DLL names, by name and by ordinal. The ordinals are Windows' own, which differ in three places: `inet_addr`, `inet_ntoa` and `ioctlsocket` are 10, 11 and 12 in `wsock32.dll` and 11, 12 and 10 in `ws2_32.dll`.

| Area | Functions |
|---|---|
| Start and errors | `WSAStartup`, `WSACleanup`, `WSAGetLastError`, `WSASetLastError` |
| Sockets | `socket`, `closesocket`, `bind`, `connect`, `listen`, `accept`, `shutdown`, `ioctlsocket` (`FIONBIO`, `FIONREAD`) |
| Data | `send`, `recv`, `sendto`, `recvfrom` |
| Waiting | `select`, `__WSAFDIsSet` (the `FD_ISSET` macro) |
| Options | `setsockopt`, `getsockopt` |
| Addresses | `getsockname`, `getpeername`, `htons`, `ntohs`, `htonl`, `ntohl`, `inet_addr`, `inet_ntoa` |
| Names | `gethostname`, `gethostbyname`, `gethostbyaddr` |

Anything else a DLL imports from these two DLLs still becomes a stub that names itself when called, as with any import bridge32 doesn't have: asynchronous Winsock (`WSAAsyncSelect`, `WSAEventSelect`, overlapped I/O), `WSAIoctl`, `getaddrinfo`, the service and protocol databases.

## What it translates

* **Sockets.** A guest `SOCKET` is a handle in the Windows layer's table (`b32_win32_handle_new`), so it fits the guest's `SOCKET` and `fd_set` on every host, never collides with kernel32's handles, and `CloseHandle` closes it as on Windows.
* **Structs.** `sockaddr_in` (and `sockaddr_in6`), `fd_set`, `timeval`, `hostent`, `WSADATA`, `linger`, `in_addr` and `ip_mreq` keep their 32-bit Windows layouts and are converted on every call. `hostent` and the `inet_ntoa` string live in guest memory, one per guest thread, and are reused by that thread's next call, as Windows does.
* **Constants.** Address families, `SOL_SOCKET` and its options, `IPPROTO_IP` options (which `winsock.h` and `winsock2.h` number differently: each DLL gets its own numbering), `ioctlsocket` commands and message flags take their Winsock values.
* **Errors.** Every failure sets the guest's last error (`WSAGetLastError` and `GetLastError` return the same value, as on Windows) to a `WSAE*` code; host `errno` values are translated on Linux.
* **Windows behaviour the host lacks.** On Linux: a datagram bigger than the buffer fills it and fails with `WSAEMSGSIZE`; a non-blocking `connect` reports `WSAEWOULDBLOCK`, and `select` reports a failed one in the except set; an accepted socket inherits non-blocking mode; a stream socket's port can be bound again while old connections are in `TIME_WAIT`; `SO_LINGER` uses Windows' 16-bit fields and `SO_RCVTIMEO`/`SO_SNDTIMEO` take milliseconds; writing to a closed connection never raises `SIGPIPE`. `select` with every set empty fails with `WSAEINVAL` on every host.
* **Blocking.** A call that waits (`select` with a timeout, `recv` and friends on a blocking socket, `connect`, `accept`, name lookups) releases the process while it waits, so the guest's other threads keep running. It works on host copies of the guest's buffers meanwhile.

## Limits

* `FIONREAD` on a datagram socket reports what the host reports: the next datagram's size on Linux, all queued data on Windows.
* Name lookups return IPv4 addresses only, as `gethostbyname` does.
* There is no sandbox: once a host turns the add-on on, the guest can reach any address the host process can.

Written from Microsoft's public Winsock documentation. No code comes from Wine or other reimplementations.
