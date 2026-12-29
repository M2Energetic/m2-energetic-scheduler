# Magento 2 Energetic Scheduler

![Magento 2 Energetic](media/M2Energetic.png)

Scheduler component for Magento 2 preloader optimization operating at the SQL level.

Flat lists of SQL queries for a page view are templated, and the entire batch of parallelized queries is executed at the beginning of the request.

## Build Requirements

The native scheduler is a C++17 program that links a MySQL client, OpenSSL and
zlib. There are two build flavours:

### Development build (`make native`, `make native-smoke`, `make test`)

Builds against the distribution libraries of the build machine (no
cross-compilation):

- C++17 compiler (`g++` or `clang++`), GNU Make
- MySQL client development headers and libraries — `mysql.h` plus `libmysqlclient`,
  discovered through `mysql_config` or `pkg-config --cflags/--libs mysqlclient`
  (Debian/Ubuntu: `libmysqlclient-dev`, RHEL/Alma/Rocky: `mysql-devel`,
  MariaDB equivalent: `mariadb-devel`)
- zlib development headers and library (`zlib1g-dev` / `zlib-devel`)

### Static release build (`make native-static`, `make native-binary`)

Produces a fully statically linked, stripped binary (`m2energetic-scheduler-native-<os>-<arch>`)
that has no runtime library dependencies on the target host — musl libc,
libstdc++, OpenSSL, MariaDB Connector/C and zlib are linked in.

Required tools:

- `zig` (used as the C/C++ cross compiler: `zig cc`, `zig c++`, `zig ar`,
  `zig ranlib`); verified with zig 0.16.0
- `cmake` (>= 3.31 verified), GNU Make
- `curl`, `tar`, `perl` (OpenSSL `Configure`), `sha256sum` (dependency checksums)

Build targets:

- `x86_64-linux-musl` → `m2energetic-scheduler-native-linux-amd64`
  (`make native-static` / `make native-binary`)
- `aarch64-linux-musl` → `m2energetic-scheduler-native-linux-arm64`
  (`make native-static-arm64` / `make native-binary-arm64`) — cross-compiled
  from any host, no emulator is used

`make static-deps` / `make static-deps-arm64` download and build the pinned
third-party libraries (OpenSSL 3.5.10, MariaDB Connector/C 3.1.20, zlib 1.2.12)
into `.cache/static-deps/<target>/prefix`; the archives are verified against
pinned SHA-256 checksums. The first run needs network access and takes a few
minutes; later builds reuse the cached archives.

The Go scheduler binaries (`m2energetic-scheduler-<os>-<arch>`) are built
separately and are not covered by this Makefile.

## Compatibility

- Magento Open Source / Commerce 2.4.6–2.4.10+
- MageOS 3.0.0–4.0.0+
- Hyva
- [Opengento FrankenPHP](https://github.com/opengento/magento2-frankengento)
- [MageOS Labs module worker mode](https://github.com/mage-os-lab/module-worker-mode)

## Scheduler component

The scheduler is a separate, long-running process packaged with M2Energetic as a platform-specific binary. Magento cron manages its lifecycle, so it stays available between storefront requests rather than being launched for each request.

For a supported page request, the Energetic module sends the scheduler an encrypted UDP trigger with the request context. The scheduler selects the corresponding schedule and runs its SQL queries concurrently against Magento's MySQL database, then publishes the results to Redis. While Magento renders the page, the module looks up query results in Redis. If a result is not available, Magento executes that query against MySQL as usual.

```text
Magento 2 (Energetic module)
  ├── encrypted UDP trigger ──> Scheduler (long-running process)
  │                               ├── executes scheduled SQL ──> MySQL
  │                               └── publishes results ───────> Redis
  ├── reads scheduled results <───────────────────────────────── Redis
  └── cache miss: executes query ───────────────────────────────> MySQL
```

Magento and the scheduler need access to the same MySQL database and Redis service. In addition to UDP triggers, the scheduler listens for TCP messages on its configured TCP address for request/response operations.
