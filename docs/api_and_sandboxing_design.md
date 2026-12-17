# Compile API & Sandboxing Design (Overleaf Alternative)

> **Status: proposed (2026-11-26).** Design document for embedding
> `maketex::maketex` inside a Drogon C++ HTTP/WebSocket service to power an
> open-source Overleaf alternative.

## Motivation

`maketex` is structured as a standalone C++ core library (`maketex::maketex`,
depending only on `BLAKE3` and `SQLiteCpp`) with a thin CLI layer on top. That
boundary makes it well-suited to power a hosted or self-hosted collaborative
LaTeX editor backend (using [Drogon](https://drogon.org/)).

However, compiling **untrusted, multi-tenant LaTeX** inside a long-lived async
web server has fundamentally different security, isolation, and concurrency
requirements from a local CLI tool. This document captures the threat model,
the minimal seams needed in `maketex` core, the sandboxing strategy, and the
Drogon API architecture.

---

## High-Level Architecture

```
Browser (CodeMirror + PDF.js)
        │  HTTPS / WebSocket
        ▼
┌────────────────────────────────────────────────────────┐
│  Drogon API Server (async IO event loops)              │
│   ├─ REST: compile trigger, PDF download, SyncTeX      │
│   ├─ WS:   live BuildObserver progress & diagnostics   │
│   └─ ProjectCoordinator (per-project latest-wins       │
│        std::stop_source + bounded CompileWorkerPool)   │
└───────────────────────────┬────────────────────────────┘
                            │ worker threads (never IO threads)
                            ▼
┌────────────────────────────────────────────────────────┐
│  maketex::maketex (core library)                       │
│   ├─ BuildDriver (fixed-point loop, BLAKE3, SQLite)    │
│   ├─ DiagnosticExtractor (structured errors/warnings)  │
│   └─ IProcessRunner seam (injected by server)          │
└───────────────────────────┬────────────────────────────┘
                            │ sandboxed exec (bwrap / nsjail / gVisor)
                            ▼
┌────────────────────────────────────────────────────────┐
│  Isolated Compile Sandbox (per engine/tool invocation) │
│   ├─ RO bind: TeX Live tree, /usr, /lib                │
│   ├─ RW bind: /work (single project dir + .maketex/)   │
│   ├─ No network, clean env, private tmpfs /tmp         │
│   └─ cgroups v2 (CPU, RAM, PIDs) + rlimits + timeout   │
└────────────────────────────────────────────────────────┘
```

---

## Threat Model

TeX is Turing-complete and designed for single-user desktops, not untrusted
tenants. Even with `--shell-escape` disabled, a malicious `.tex` file can
attempt:

| Threat | Example Vector | Mitigation |
|---|---|---|
| **Server secret exfiltration** | `\directlua{tex.print(os.getenv("DATABASE_URL"))}` | Clean child environment (`inheritEnv = false` + explicit allowlist) |
| **Host file read / cross-tenant read** | `\input{/etc/passwd}`, Lua `io.open("/var/lib/projects/other/main.tex")`, `% !TEX root = ../../other/main.tex`, uploaded symlinks | Mount namespace exposing *only* `/work` + RO TeX tree; strip/reject symlinks escaping project root; enforce root containment in `DocumentProbe` |
| **Host file write** | `\openout` to `../` or `/tmp` | Mount namespace + `openout_any=p` + private `tmpfs` `/tmp` |
| **Network exfiltration / SSRF** | LuaSocket, `biber` remote `<bcf:datasource type="url">`, `tlmgr` | Unshared network namespace (`--unshare-net` / no network interface); disable auto-install in server mode |
| **CPU / infinite loop DoS** | `\def\x{\x}\x` | Per-pass & total compile timeouts + process-group kill (`SIGKILL`) + cgroup CPU quota |
| **Memory / OOM DoS** | TeX hash/pool exhaustion, giant `\message` stdout spam | cgroup `memory.max` + `WaitLimits::maxOutputBytes` cap in `Process` |
| **Disk / inode bomb** | `\loop \write` generating GBs of aux/log/PDF | `RLIMIT_FSIZE` + project workspace disk quota + `tmpfs` size limit |
| **Fork / orphan bomb** | Restricted `\write18` (`epstopdf`/`gs`) or enabled shell-escape spawning grandchildren | `POSIX_SPAWN_SETPGROUP` + `kill(-pgid, ...)` + cgroup `pids.max` |

---

## Required Seams in `maketex` Core

`maketex::maketex` already avoids `stdout`/`stderr`, signal handlers, `chdir()`,
and `setenv()`. Only a small set of core additions are needed to make it
server-ready without coupling the library to any specific sandbox or web
framework:

### 1. `IProcessRunner` / `ProcessLaunchSpec` seam
Currently `EngineBase` and `BuildDriver` call `launchProcess(...)` which
constructs `maketex::Process` directly. Introducing an optional runner hook on
`BuildOptions`:

```cpp
struct ProcessLaunchSpec {
    std::vector<std::string> argv;
    std::filesystem::path workingDir;
    std::vector<std::pair<std::string, std::string>> env;
    bool inheritEnv = true;
    WaitLimits limits;
};

using ProcessRunner = std::function<ProcessResult(const ProcessLaunchSpec&)>;
```

- **Default (CLI)**: spawns directly via `maketex::Process` (zero behavior change).
- **Server**: injects a runner that wraps `argv` in `bwrap` / `nsjail` (remapping
  host project paths to `/work` inside the sandbox and mapping them back if
  needed), or dispatches over gRPC/Unix socket to a dedicated sandboxed compile
  worker pool.

### 2. Environment isolation (`inheritEnv = false`)
Add `bool inheritEnv = true` (and optional explicit `baseEnv`) to `Process` and
`BuildOptions`. When `inheritEnv == false`, `Process` constructs `cenvp`
strictly from `baseEnv` + `extraEnv` instead of copying the host `environ`.

### 3. Process-group teardown (`POSIX_SPAWN_SETPGROUP`)
In [src/ProcessPosix.cpp](../src/ProcessPosix.cpp), place each spawned child in its own
process group (`POSIX_SPAWN_SETPGROUP`, `pgroup = 0`) and signal `-m_pid` in
`kill()` and `terminateAndReap()`. This guarantees that timeouts and
cancellations reap TeX *and* any grandchild processes (`epstopdf`, `gs`,
`pygmentize`).

### 4. Bounded output capture (`WaitLimits::maxOutputBytes`)
Add `std::optional<std::size_t> maxOutputBytes` to `WaitLimits`. Once captured
stdout+stderr exceeds the cap, continue draining the pipes (so the child does
not deadlock on a full pipe) while discarding excess bytes and setting a
`truncated` flag on `ProcessResult`.

### 5. Path containment & pre-configured TeX roots
- Add a `std::optional<std::filesystem::path> projectRoot` guard (or validate
  in `resolveRootDocument` / `BuildOptions`) so `% !TEX root` and relative
  paths cannot escape the tenant's workspace.
- Allow callers to pass `std::optional<std::vector<std::filesystem::path>>
  texSystemRoots` in `BuildOptions` so containerized/sandboxed workers don't
  probe the host `kpsewhich` when TeX Live lives at a fixed path inside the
  sandbox.
- Add a small path-sanitization helper (or document the boundary contract):
  API responses must return `Diagnostic::file` (project-relative) and **never**
  expose `Diagnostic::sourcePath` or absolute host paths in `BuildResult::published`.

**Not covered by `projectRoot`: files maketex itself opens because of what
the sandbox wrote.** The sandbox confines TeX, but the maketex process
reads files outside it at paths a document controls:

- it hashes every input and output listed in the `.fls`, and the `.bib`
  files named in the `.aux` (bibtex, biber and bib2gls inputs);
- the `.fls` and `.aux` are written inside the sandbox, so a document can
  forge them (`\openout` to `main.fls`) to name `/etc/shadow`, `/dev/zero`
  or a FIFO.

Only hashes are stored, so no content leaks, but the server can be made to
hang or burn CPU. Phase 2 closes this in maketex itself (`ReadGuard`):

- with a `projectRoot`, the state tracker hashes, and the `.aux` reader
  follows `\@input` into, only paths that resolve (symlinks included)
  inside the project or `texSystemRoots`; anything else counts as absent;
- in every build, nothing maketex hashes or parses is opened unless it is
  a regular file, so a FIFO or a device is never read;
- the preamble format's key hashes its inputs under the same rules.

**The document controls every name in the workspace.** Even with shell
escape restricted, a LuaLaTeX document's Lua code can rename and remove
files, make directories, and create symlinks (`lfs.link`); `--safer` does
not stop `lfs.link` and breaks fontspec. So any path maketex opens in the
workspace can be a link to a host file, and can become one between a check
and the open. maketex-server refuses creating links, FIFOs and device
nodes with a seccomp filter (maketex-server#7). maketex does not rely on
it: maketex also runs without the server, on projects someone else wrote.

So every read is checked on the file that was opened, not on its path
(`RegularFile`, maketex#61):

- Each file maketex reads because a build named it, or because a document
  could have put it there, is opened without blocking and checked with
  `fstat`. A directory, FIFO or device is refused unread. A FIFO is not
  opened at all when it can be seen beforehand, since opening one releases
  a writer waiting on it.
- With a `projectRoot`, the real path of the open file, as the system
  reports it (`/proc/self/fd` on Linux, `F_GETPATH` on macOS,
  `GetFinalPathNameByHandleW` on Windows), must lie inside the project or
  `texSystemRoots`. If it cannot be found, the read is refused.
- This covers the hasher; the `.log`, `.aux`, `.fls` and `.bcf` parsers;
  the engine probe; and the diagnostics. A log that names a file outside
  the project (a forged `(/etc/...` line) no longer makes the diagnostics
  name that file or read it for a line number.

maketex's own writes never go through a link (`NewFile`, maketex#62):

- Each file maketex writes in a project (the published PDF's temp file,
  `.gitignore`, the preamble `.tex`) is made exclusively, so a link left at
  its name is never followed. A name that is to be replaced is removed
  first: the name only, never what a link there leads to. With a
  `projectRoot`, the directory it is made in must lie inside the project,
  checked on the directory as opened.
- The published PDF is read as a `RegularFile` through the build's guard,
  and renamed over its destination, replacing a link there.
- The build lock is opened with `O_NOFOLLOW`. The state database is opened
  by its canonical path with `SQLITE_OPEN_NOFOLLOW`; a link at its name or
  a journal's is removed first. SQLite opens its journals with
  `O_NOFOLLOW` itself.
- Output subdirectories mirroring the sources are made one at a time, and
  never through a link.

What remains: a hard link inside the project to a host file has a real
path inside the project, so it passes. Making one needs a file on the same
filesystem, and maketex-server's filter refuses it. The engine's own writes
into the output directory follow whatever links are there; on the server
the filter means there are none.

Locally, maketex doesn't guard against links a project ships, in `.maketex`
or as `.maketex` itself. Building a project locally is trusted, as running
its Makefile is: its `maketex.toml` can run any command through `[[tool]]`,
turn on `shell-escape`, and set `output-dir` to any path, so refusing links
would not stop a hostile project.

---

## Sandboxing Strategy

Sandboxing should be layered — TeX config hardening alone is **not** sufficient
(LuaLaTeX exposes full Lua I/O, and `pdftex`/`xetex` still have decades-old C
parsers).

### Layer 1: TeX-level hardening (defense in depth)
Provide a locked-down `texmf.cnf` via `TEXMFCNF` inside the sandbox:
- `openin_any = p` (paranoid: no reading files outside current/subdirectories)
- `openout_any = p` (paranoid: no writing outside output directory)
- `shell_escape = f` (disabled by default; never enable for untrusted tenants,
  or only `p` with a minimal `shell_escape_commands` allowlist)
- Disable `biber --validate-control` remote URL fetches (`--no-remote` / network
  namespace)

### Layer 2: Linux Namespace Sandbox (`bwrap` or `nsjail`) — Recommended Default
For self-hosted and single-host Linux deployments, **Bubblewrap (`bwrap`)** or
**`nsjail`** provides strong isolation with ~5–15 ms overhead per invocation
(preserving fast incremental builds and `.fmt` preamble caches):

```sh
bwrap \
  --unshare-all \
  --die-with-parent \
  --new-session \
  --ro-bind /usr /usr \
  --ro-bind /lib /lib \
  --ro-bind /lib64 /lib64 \
  --ro-bind /usr/local/texlive /usr/local/texlive \
  --bind /var/lib/maketex-api/projects/<id> /work \
  --tmpfs /tmp \
  --proc /proc \
  --dev /dev \
  --chdir /work \
  --clearenv \
  --setenv PATH /usr/local/texlive/bin/x86_64-linux:/usr/bin:/bin \
  --setenv HOME /tmp \
  --setenv TEXMFVAR /tmp/texmf-var \
  --setenv TEXMFCNF /etc/maketex-sandbox: \
  -- pdflatex ...
```

Pair with:
- **cgroups v2** (`memory.max=1G`, `memory.swap.max=0`, `cpu.max=100000 100000`,
  `pids.max=64`)
- **rlimits** (`RLIMIT_FSIZE=100MB`, `RLIMIT_NOFILE=256`)
- **seccomp-bpf** profile (built directly into `nsjail`)
- **Pre-build symlink check**: reject any symlink inside `/work` whose target
  resolves outside `/work`.

### Phase 2 decisions

Settled before implementation (December 2026):

- **Where it lives.** The runner, the helper below, and the security suite
  are in the separate `maketex-server` repository, which consumes maketex
  through CPM. maketex keeps only the `ProcessRunner` seam.
- **bwrap, not nsjail.** Simpler, packaged everywhere, and enough for one
  TeX job per sandbox. A general seccomp profile is deferred to Phase 4.
  One narrow filter came earlier (maketex-server#7): it refuses creating
  links, FIFOs and device nodes, after LuaTeX's Lua turned out able to plant
  a symlink to a host file.
- **Target host: a VM or bare host with systemd.** The server runs as a
  systemd service with `Delegate=yes` and creates one child cgroup per
  build under its own. Running inside Docker or Kubernetes is possible but
  needs the container's seccomp and AppArmor profiles relaxed (bwrap cannot
  create namespaces under Docker's defaults) and a writable cgroup
  namespace, which weakens the container's own boundary. Development and CI
  use exactly that relaxed container, or a runner directly.
- **The workspace is mounted at its real path, not `/work`.** bwrap binds
  `/srv/maketex/w/<id>` at the same path inside the sandbox. maketex's
  arguments, `-output-directory`, search-path variables, and the paths TeX
  records in `.fls`/`.aux` then need no translation. A document can see its
  own workspace path, which reveals nothing useful if the path is neutral.
  The bwrap example above shows `/work` for readability.
- **Only what TeX needs is mounted.** `/usr` and the TeX tree read-only;
  for Debian's packaged TeX Live also `/etc/texmf` and `/var/lib/texmf`,
  never `/etc` as a whole. `/tmp` is a private tmpfs, and `HOME` and
  `TEXMFVAR` point into it.
- **Limits are set before bwrap starts, by a small helper.** bwrap does
  not do cgroups or rlimits, and moving a running build into a cgroup
  leaves a window in which a fork bomb's children escape it. The runner
  launches `maketex-sandbox-exec`, which joins the build's cgroup
  (`memory.max`, `cpu.max`, `pids.max`), sets `RLIMIT_FSIZE` and
  `RLIMIT_NOFILE`, then execs bwrap. Everything after inherits both.
- **Limits are per build, not per pass.** The server gives the runner a
  profile (workspace, read-only mounts, limits) for the whole build, as
  the lease in "Keep it out of the runner" describes, so a runaway
  document exhausts its build's budget rather than one pass's.
- **The host-side path guard is a maketex change.** With real-path
  mounts, nothing needs mapping back; what remains is that maketex hashes
  paths a document controls. maketex skips any path outside `projectRoot`
  and `texSystemRoots`, and anything that is not a regular file, released
  as maketex 1.4.0 for the server to pin.
- **Tests check outcomes.** Each threat is a fixture or a command run
  through the runner, and the test checks what actually happened: the
  connection failed, the file was not read, no process survived. Inside
  the sandbox, `/sys/class/net` still lists the host's interfaces (sysfs
  comes from the bound host `/sys`), so appearances prove nothing.

Order of work. Phase 2 PRs are numbered by their `maketex-server` pull
request; maketex changes go by their maketex number:

| PR | Change | Security tests added |
|---|---|---|
| maketex-server#2 | `BwrapRunner`: namespaces, real-path workspace, read-only TeX tree, private `/tmp`, clean environment | environment leak, host file read and write, network, process-tree teardown |
| maketex-server#3 | `maketex-sandbox-exec` and per-build cgroups: memory, processes, CPU, file size, open files | memory, fork bomb, disk, open files, fail-closed cgroup join |
| maketex-server#4 | Locked-down `texmf.cnf`; prebuilt format and font caches in the image | `\openin`/`\openout` refusal, LuaLaTeX cold-start time |
| maketex#56 | Path guard on hashing; release 1.4.0 | forged `.fls` naming `/dev/zero`, a FIFO, `/etc/shadow` |
| maketex-server#7 | seccomp filter: no links, FIFOs or device nodes | Lua `lfs.link`, shell `ln`/`mkfifo`/`mknod`, io_uring, x32 |
| maketex#61 | Reads checked on the opened file (`RegularFile`) | `.aux` linked out of the project, forged log naming a host file, FIFO, device |
| maketex#62 | Writes never go through links (`NewFile`) | links at the published PDF, its temp file, `.gitignore`, preamble, lock, state database and mirrored directories |
| maketex-server, last | Full suite through `runBuild` with malicious documents | everything above, end to end |

### Phase 3 decisions: workspaces and build limits

Settled and built in maketex-server#10 (December 2026). The full design,
with the alternatives considered, is in that repository's
`openspec/changes/archive/2026-12-05-add-workspaces-and-build-limits/`.

- **The kernel caps each workspace: XFS project quotas.** The workspaces
  volume is XFS mounted with `prjquota`. Each workspace gets a project ID
  of its own and `PROJINHERIT`, so everything made inside it is charged to
  that ID, and the volume's default project limits cap it. No privilege is
  needed: the owner of a directory may set its project ID, and `statfs` on
  it reports the project's usage. ext4 has no default limits, so every
  workspace would need a privileged helper to set its own.
- **A full workspace looks like a full disk.** XFS fails a write past the
  limit with `ENOSPC`, not `EDQUOT`. After a failed build the server reads
  the workspace's usage, and if it is within a margin of either limit, adds
  a `disk-quota` diagnostic giving the usage and the limits. Freeing space
  or clearing the build state is enough for the next build.
- **The server refuses to start without enforced quotas.** It checks that
  the volume is XFS with project quotas enforced, and that a probe
  workspace gets exactly the configured limits.
- **A workspace is capped before anyone can use it.** It is made under a
  staging name, given its project ID, then renamed to its 128-bit random
  ID. Project IDs come from a locked counter and are never reused.
- **Uploads go through directory descriptors.** Each path is walked with
  `openat2` and `RESOLVE_NO_SYMLINKS`, and the content goes to a temporary
  file renamed into place. No upload follows a link, leaves a partial
  file, or writes into `.maketex/`.
- **A build can't change its own quota.** The seccomp filter also refuses
  `FS_IOC_FSSETXATTR`, `FS_IOC_SETFLAGS` and `file_setattr`, so nothing in
  the sandbox can move a file to another project ID or clear
  `PROJINHERIT`. Under unprivileged bwrap the kernel refuses these anyway;
  the filter covers bwrap run as root.
- **`/tmp` has a size.** bwrap's `--size` caps the sandbox's tmpfs below
  the memory limit, so filling it fails a write with `ENOSPC` instead of
  ending in an out-of-memory kill.
- **One place decides each build.** `BuildLease` makes the build's cgroup
  and sandbox profile from the server's configuration, and destroying it
  kills whatever is left. `buildOptionsFor` sets every one of maketex's
  build options from the configuration and the request's main file,
  engine and SyncTeX setting. Nothing comes from the workspace, so an
  uploaded `maketex.toml` changes nothing. `buildProject` runs a build
  through both.
- **Starting limits**, to be replaced by Phase 4's measurements:

  | Setting | Default |
  |---|---|
  | Quota | 1 GiB and 50 000 files per workspace |
  | Largest file | 256 MiB |
  | Memory | 1 GiB |
  | Processes | 64 |
  | CPU | 1 CPU |
  | Open files | 256 |
  | `/tmp` | 64 MiB |
  | Per-program timeout | 60 s |
  | Output kept per program | 1 MiB |

### Phase 3 decisions: the compile service

Settled and built in maketex-server#13 (December 2026). The full design is
in that repository's
`openspec/changes/archive/2026-12-06-add-compile-service/`.

- **A fixed number of workers.** `CompileService` runs at most
  `compileWorkers` builds at once (one per CPU by default) on `std::jthread`
  workers under one mutex, and never two builds of one project.
- **A short queue, then 429.** While every worker is busy, up to
  `maxQueuedCompiles` compiles (32 by default) wait, starting in the order
  they arrived. Past that, `submit` throws `ServerBusyError`, which the API
  will answer with `429 Too Many Requests`. A compile that replaces a
  waiting one is never refused.
- **The newest compile wins, without overlapping builds.** A newer compile
  of a project takes its waiting compile's place in the queue, and stops
  its running build through that compile's `std::stop_source`. Unlike the
  sketch in "Threading & Concurrency Model", the new build starts only once
  the old one has ended and reported: two builds of one project would
  contend for `BuildLock` and write the same outputs. Stopping a build
  takes at most 3 seconds (`SIGTERM`, then `SIGKILL` after 2 seconds).
- **Every compile ends with exactly one outcome:** succeeded, failed,
  refused, superseded, cancelled or error. A build that throws gives
  `error`, and its worker carries on.
- **Listeners hear progress on the worker.** Each compile's listener hears
  `Started`, maketex's `BuildEvent`s, then `Finished`, never while the
  service holds its lock. A listener may call `submit` and `cancel`, so
  posting to Drogon's event loop stays the listener's job. `cancel` called
  on a worker returns without waiting, so a build never waits on itself.
- **A deadline for the whole build.** `buildDeadline` (180 seconds by
  default) stops a build however many passes it runs, with a
  `build-deadline` diagnostic. Waiting for a worker doesn't count. The
  configuration refuses a deadline shorter than one program's limit.
- **Requests are checked before they wait.** The main file's path, its
  `.tex` extension and the engine are checked when the compile is
  submitted. Whether the file exists is checked when the build starts.
- **Shutting down** refuses new compiles, cancels waiting ones, stops
  running builds, and returns once every worker has stopped.
- **ThreadSanitizer runs the scheduling tests in CI.** They use stand-in
  builds, so they need no sandbox.

### Phase 3 decisions: the HTTP API

Settled and built in maketex-server#15 (December 2026). The full design is
in that repository's `openspec/changes/archive/2026-12-09-add-http-api/`.

- **Three layers.** A core without Drogon (`ProjectApi`, `ProjectRegistry`,
  `ZipImport`, `PdfFile` and the outcome serializer) has one method per
  endpoint, and answers with a status, headers and a body. A thin adapter
  registers the routes with Drogon and moves requests and answers in and
  out. The program, `maketex-server`, reads a TOML configuration and
  handles signals. The core's tests need no sockets, and ThreadSanitizer
  checks the registry's locking.
- **Drogon v1.9.13 through CPM,** with its ORM, Brotli, YAML and examples
  off. jsoncpp, libuuid, zlib and libarchive come from the system. Request
  bodies are parsed strictly: duplicate keys, trailing data, comments and
  NaN are refused.
- **Three kinds of thread.** Drogon's IO loops (2) parse requests, check
  `Host` and `Origin`, answer from memory and stream PDFs. A bounded pool
  of file workers (4, with up to 64 tasks waiting, then `503`) does
  everything that touches the disk or waits. The compile service's workers
  run builds. Waiting for a compile with `?wait=` holds no thread: a timer
  on the IO loop and the compile's end race to answer it.
- **No authentication yet, so local clients only.** The server listens only
  on `127.0.0.0/8` or `::1`, and refuses to start on any other address, a
  host name included. A `Host` that isn't the server's own address or
  `localhost` gets `421`, which defeats DNS rebinding. A browser request
  from an origin not in `allowed-origins` (empty by default) gets `403`,
  WebSocket handshakes and preflights included. A compile request must be
  `application/json`, so a page can't start a compile with a plain form
  post. A later wrapper will add multi-user sign-up.
- **The stream keeps its order.** One WebSocket per project sends `started`,
  each `progress` event and `finished`. A new stream is first sent the
  latest compile's state, under the same lock as its subscription, so no
  event falls between the two. A per-project submit mutex keeps a replaced
  compile's `finished` before its successor's `started`, without changing
  the compile service.
- **Outcomes are rendered once,** when the compile finishes, and every
  answer and stream sends that text. No server path leaves the server:
  diagnostics' files are made relative to the project, and the workspace's
  path and the workspaces root are rewritten in every string. Diagnostics
  are sorted errors first and cut to 500, with a count of those left out.
- **A zip is checked whole before anything is written.** Only seekable zip
  is read, from its central directory. Links, devices, encrypted entries,
  bad or repeated paths, and more entries or stated bytes than the quota
  holds each refuse the whole archive. Each archive makes a new project,
  so a failure is undone by removing it. Writing counts each entry's bytes
  against its stated size and stops as soon as one overruns, so a zip bomb
  never gets past the quota.
- **The PDF is served from one descriptor.** It is opened with `openat2`
  and `RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS`, hashed with BLAKE3 for a
  strong `ETag`, and streamed from the same descriptor. Hashes are cached
  by inode, size and times: maketex publishes by rename, so an unchanged
  PDF is hashed once. `If-None-Match` gives `304`, and a single byte range
  gives `206`, for PDF.js.
- **Errors are JSON,** `{"error": "…"}`, mapped from exceptions in one place:
  a refused path, request or archive gives `400`, a missing project or file
  `404`, a full workspace `507` with its usage, a full compile queue `429`
  with `Retry-After`, and anything once the server is stopping `503`.
- **Starting and stopping.** `maketex-server --config <file>` names every
  unknown key and unusable value at once, and exits with status 2. A volume
  without enforced quotas, or a cgroup tree it can't prepare, exits with
  status 1. On `SIGTERM` or `SIGINT` the server answers new requests with
  `503`, stops every build, finishes queued file work, closes the streams,
  and exits 0.

### Phase 3 decisions: SyncTeX search

Settled and built in maketex-server#17 (December 2026). The full design is
in that repository's `openspec/changes/archive/2026-12-10-add-synctex-api/`.

- **TeX Live's `synctex`, run in the sandbox, not a parser in the server.**
  The document wrote the SyncTeX file, so the server never reads it: a
  memory bug in linked `synctex_parser.c` would hand one tenant the server
  and every other tenant's files, and a rewrite would drift from the
  results editors expect. Each search runs `synctex view` or `synctex edit`
  once, in about 30 ms, and the server reads what it prints.
- **The build's sandbox, read-only, with a cgroup of its own.** A search
  gets a build's mounts, rlimits, link filter and private `/tmp`, through a
  `BuildLease` of its own whose cgroup holds the build limits and is
  removed, with anything left in it, when the search ends. The workspace is
  mounted with `--ro-bind`, because `synctex` deletes the SyncTeX files it
  doesn't choose. Every `SYNCTEX_*` variable is dropped, so
  `SYNCTEX_EDITOR` can't make it run a program.
- **Paths: absolute in, relative out.** Forward search checks `file` with
  the upload path rules and passes its absolute path. Inverse search keeps
  a source only if its lexically normal path is inside the workspace,
  compared component by component rather than as a string prefix, and
  passes the upload path rules, which drop `.maketex/`. TeX Live's files
  and anything outside the project never appear, and nothing absolute is
  put in an answer.
- **The output is read strictly,** between `synctex`'s result lines: each
  result starts at its `Output:` line and gives each field once, numbers
  are finite, and pages and lines count from 1. An error line on either
  stream, a non-zero exit, a timeout or truncated output fails the search.
  A file name with a newline can't forge a result, because the forgery
  repeats a field. Answers list each box or source once, at most 100.
- **Positions are PDF points from the page's top-left corner,** `y` down,
  as `synctex` gives them. A box's `top` is its baseline less its height:
  `synctex` gives no depth below the baseline. Points are passed to
  `synctex` with `std::format("{:.4f}")`, which ignores the locale.
- **Statuses.** Parameters are checked on the IO thread, and a bad one
  gets `400` naming it. A missing SyncTeX file or PDF, both opened with
  `RESOLVE_NO_SYMLINKS`, gets `404` saying a build with SyncTeX on makes
  it. A search that fails or runs past `[synctex] timeout-seconds` (10 by
  default) gets `422`, which isn't logged; a missing `synctex` program is
  the server's fault, a logged `500`. Finding nothing is `200` with an
  empty list.
- **Searches share the file workers, behind a slot counter.** At most
  `[synctex] max-running` searches (2 by default, at most the file
  workers) run at once, across every project. The slot is taken on the IO
  thread before the search is queued, so one more gets `429` with
  `Retry-After`, a burst can't fill the file queue, and searches never
  count against the compile queue. The slot is an RAII token, given back
  on every path out, the file queue refusing the task included. On
  `SIGTERM`, running searches are killed through their stop token and
  answer `503`.

### Phase 3 decisions: the workspace lifecycle

Settled and built in maketex-server#20 (December 2026). The full design is
in that repository's
`openspec/changes/archive/2026-12-12-add-workspace-lifecycle/`.

- **Cold means forgotten, not evicted, for now.** A cold project's compiles
  leave the server's memory, so a request for one gets `404`. Its workspace
  and `.maketex/` stay on local disk, so its next build is still
  incremental. Moving cold workspaces to object storage, and LRU eviction
  under a disk budget, are Phase 4's, behind the same `acquire`.
- **One lifecycle class, beside the per-project coordinator.**
  `ProjectLifecycle` keeps an entry for each project that isn't cold: its
  counts of `Editor` and `Work` leases, and when its last lease was given
  back. A project with an `Editor` lease is hot, one with an entry and no
  `Editor` lease is warm, and one with no entry is cold, so every project
  starts cold. It knows no HTTP and takes its clock from the caller, so
  tests move time by hand. The sandbox runner and `BuildLease` are
  unchanged.
- **Whatever uses a project holds a lease, as an RAII token.** An open
  progress stream holds an `Editor` lease in its connection's context, so
  the lease goes however the connection ends. A request takes a `Work` lease
  once its workspace has opened, so made-up IDs leave nothing behind. A
  compile holds one from submission until its `finished` has been handled.
  Reading a compile's state, or waiting for it, takes none: neither is work
  on the project.
- **No grace period before warm.** A project is warm as soon as its last
  stream closes. The 30–60 minutes before warm in "Three states per project"
  are for microVMs, where hot means a live VM. A project goes cold
  `[lifecycle] cold-after-seconds` after its last lease was given back: a
  day by default, from 1 second to 30 days.
- **One sweep, under a lock order.** A timer sweeps every minute, or every
  cold timeout if that is shorter. The sweep holds the lifecycle's mutex
  while it asks the registry to forget each idle project, so no lease can be
  taken between finding a project idle and forgetting it. The order is the
  lifecycle's mutex, then the registry's, and leases are given back outside
  the registry's lock. The registry still keeps a project that has a stream,
  an unfinished compile or exclusive work, so a bug would show as a project
  that stays warm, not as a lost compile. Removing a project makes it cold
  at once.
- **Warm-up on connect: the stream names the build.** Warming up needs a
  main file, so the stream's URL gives it: `?main=…`, with optional `engine`
  and `synctex`, checked as a compile request is. The handshake refuses a
  bad parameter with `400`, and no stream opens. Without parameters nothing
  is built. Once the stream is subscribed, so it hears the build start, the
  server queues an ordinary compile.
- **A warm-up never displaces anyone.** `CompileService::submitIfIdle`
  decides under the service's lock: it stays out when the project has a
  compile waiting or building, when the queue is full, and when the server
  is stopping. A client's compile replaces a warm-up as it replaces any
  compile. A skipped warm-up sends nothing and logs nothing. Builds are
  incremental, so warming up a project that hasn't changed costs an
  up-to-date check.
- **`/health` counts the hot and warm projects,** under `projects`.
- **Tested without waiting.** The lifecycle, registry, compile service and
  API tests use a fake clock and hand-fired timers, and run under
  ThreadSanitizer. A mutation script makes seven mistakes, such as releasing
  a compile's lease when it starts or asking the registry to forget a
  project after dropping the lifecycle's mutex, and a test catches each one.
  The real program, with a one-second timeout, shows a project going cold,
  its compile answering `404`, and its next build up to date.

### Phase 4 decisions: metrics

Built in maketex-server#22 (December 2026). The full design is that
repository's `add-metrics` OpenSpec change.

- **`GET /api/v1/metrics`, in Prometheus's text format,** under the API's
  one prefix and behind the same `Host` and `Origin` checks as every other
  route. Prometheus runs on the same machine, or scrapes through a proxy
  there, since the server listens only on loopback.
- **prometheus-cpp's core library, behind one class.** `ServerMetrics` is
  the only file that includes it: no civetweb, push client or zlib, since
  Drogon serves the endpoint. Writing the text format by hand was
  considered, but histograms' cumulative buckets and label escaping are easy
  to get subtly wrong.
- **No metric names a project, a compile or a file.** Every label value
  comes from a closed set the server defines, such as a compile's status or
  maketex's `EngineKind`, and every series is there from the start, at zero.
  So no request can add a series, and a rate never reads as missing data.
- **What it measures:**
  - compiles by how they ended, the wait for a worker, and `429`s from a
    full queue;
  - each build's time by status, engine and start: `cold` for a project's
    first build since it was cold, `warm` after it. The flag lives on the
    lifecycle's entry for the project, which exists exactly while the
    project isn't cold;
  - passes, and builds already up to date: the cache's hit rate;
  - what each build used, read from its cgroup (`cpu.stat`, `memory.peak`)
    before the cgroup goes, and the limits it hit;
  - hot and warm projects, projects gone cold, and warm-ups by result;
  - for each progress stream, the time from its opening to its project's
    next PDF;
  - SyncTeX searches by direction and outcome, and how long `synctex` ran.
- **Recording never fails what it measures.** Each method is `noexcept`,
  and a metric that can't be recorded is lost. A compile is counted before
  its lease is given back, so a scrape never sees a project gone cold before
  its compile was counted.

### Phase 4 decisions: cold storage

Built in maketex-server#26, with its metrics in maketex-server#28. The full
design is that repository's `add-cold-storage` OpenSpec change.

- **The least recently used projects leave the volume under a disk
  budget.** `[cold-storage] directory` and `disk-budget-bytes` turn it on.
  At each sweep, a pass on a file worker sums the workspaces' usage and,
  over the budget, evicts the projects used longest ago until the volume is
  back to 90% of it. The low-water mark keeps one new project from evicting
  one old one each minute. A project with a lease is never evicted.
- **A `ColdStore` interface, whose first backend is a local directory.**
  It keeps one archive per project ID, put and got whole as streams, so a
  workspace is never held in memory, and S3's multipart upload and
  `GetObject` fit the same shape later. The directory must be on another
  volume than the workspaces, or its archives would count against the
  budget they relieve.
- **The archive is a pax tar, `.maketex/` included,** compressed by
  libzstd as one frame with its checksum. libarchive's own zstd filter
  writes no checksum, and a test that changed one byte showed the damage
  got through. `StateDatabase` keeps paths relative to the project, so a
  restored workspace keeps its cache hits, and its next build is up to date.
- **Using an evicted project restores it, under its own ID.** Every request
  that needs the project's files restores it first, `GET` of the project
  included, whose body holds the workspace's quota use. The restore unpacks
  into a staging directory with a new quota, renames it into place, then
  removes the archive. A crash between the two leaves both, and the next
  start removes the archive. `DELETE` removes an archive without restoring
  it, so a damaged one can still go.
- **A request that meets a move waits rather than being refused.** Work
  that meets a removal or a cache clear, which a client asked for, gets
  `409`, but an eviction is the server's own doing. The lifecycle's new
  `reserve` marks a project as moving and fails
  if a lease is held, and `acquire` waits for a move up to 30 seconds, on a
  file worker, then gives `503` with `Retry-After`. A stream's handshake
  doesn't wait: it answers `503`, and the editor connects again.
- **Last use is a file's time on the volume,** `<root>/used/<id>`, touched
  as the last lease on a project is given back, so it survives a restart.
- **`--restore-all`** brings every project back onto the volume, for
  rolling back or turning cold storage off: a server with no cold store
  can't see the projects in one.
- **Health and metrics:** `/health` counts the projects `evicted`, and the
  metrics count evictions and restores, time each restore, and show the
  budget, the workspaces' bytes and the cold store's. The bytes are those
  the last eviction pass measured, so a scrape reads no disk.

### Phase 4 decisions: the seccomp profile

Built in maketex-server#27. The full design is that repository's
`add-seccomp-profile` OpenSpec change. It is the general profile Phase 2
deferred.

- **One filter, built by libseccomp, installed by bwrap.**
  `maketex-sandbox-exec` writes the program to a pipe for bwrap's
  `--seccomp`, which installs it after its own setup, so bwrap can still
  make its namespaces and mounts. libseccomp knows each call's number on
  each architecture, compares 64-bit arguments, and kills a process that
  makes a call through another architecture or ABI, such as x32, as the
  hand-written link filter did.
- **A list of refusals, not an allow-list.** A build runs the host's
  programs on the host's C library, and Biber, xindy and Ghostscript are
  large runtimes whose calls depend on their input. An allow-list would
  fail builds when a new glibc or TeX Live used a call it lacked, as
  `clone3`, `rseq` and `close_range` each were once. The list follows
  Docker's and Flatpak's default profiles.
- **What it refuses,** besides the link filter's links, special files,
  io_uring and quota ioctls: new namespaces (`unshare`, `setns`, `clone`
  with a `CLONE_NEW*` flag) and mounts; module loading, `kexec`, reboot,
  swap, the clock, the kernel log and host names; BPF, perf events,
  userfaultfd, keyrings, `ptrace` and other processes' memory; file
  handles; sockets other than Unix, IPv4 and IPv6; and terminal input
  injection.
- **Refused calls fail with an error, not a kill:** `EPERM`, or
  `EAFNOSUPPORT` for a socket family. Tools probe for features, and a
  killed tool would fail a build that would otherwise succeed. `clone3`
  fails with `ENOSYS`, since its flags are in memory the filter can't read,
  and glibc then falls back to `clone`, whose flags it checks.
- **A nested user namespace matters most.** Under unprivileged bwrap it
  would give a program root over its own namespaces, and with it kernel
  code only root reaches. The filter refuses it wherever bwrap runs,
  including as root, where bwrap's `--disable-userns` wouldn't apply.
- **No switch turns it off,** until a host needs one, and bwrap isn't also
  given `--disable-userns`.
- **It costs under 2%:** a short pdfLaTeX document took 148 ms without the
  filter and 150 ms with it, and one engine pass over each of six example
  projects differed by 0% to 1.8%. libseccomp's binary tree stays off.

### Layer 3: Public Multi-Tenant SaaS (Strong Kernel Isolation)
If exposing the service to anonymous public users on the internet, run each
compile worker (or per-compile container) inside **gVisor (`runsc`)** or
**Firecracker / Kata microVMs** to protect against Linux kernel privilege
escalation exploits. Because `maketex`'s `IProcessRunner` abstracts process
execution, swapping from `bwrap` to gVisor/remote workers requires zero changes
to `BuildDriver`.

---

## Drogon API Design

### Threading & Concurrency Model
- **Never call `runBuild()` on a Drogon IO loop thread.** `runBuild()` blocks
  on `poll(2)`, `flock(2)`, and SQLite I/O.
- Run compiles on a dedicated, bounded `CompileWorkerPool` (e.g., `std::jthread`
  pool sized to `min(cores, maxConcurrentCompiles)` with a bounded queue and
  HTTP `429 Too Many Requests` backpressure).
- **Per-project latest-wins cancellation**:
  - Keep each running build's `std::stop_source`, by project.
  - When a user triggers a new compile (e.g. rapid Cmd+S in the editor), call
    `request_stop()` on the in-flight build, and start the new one once it
    has ended, instead of piling up builds behind `BuildLock`. Built this
    way: see "Phase 3 decisions: the compile service".
- **Event bridging**: `BuildOptions::observer` runs on the worker thread; post
  progress payloads onto Drogon's WebSocket connections via
  `wsConn->getLoop()->queueInLoop(...)` (or `wsConn->send(...)`, which Drogon
  makes thread-safe). Built this way: the registry calls the connection's
  `send`. See "Phase 3 decisions: the HTTP API".

### Endpoints

As built in maketex-server#15, and the two SyncTeX endpoints in
maketex-server#17. Every error answer is JSON with an `error` message.

| Method & Path | Purpose |
|---|---|
| `GET /api/v1/health` | Gives the number of builds running and compiles waiting. |
| `POST /api/v1/projects` | Creates a project: empty, or holding the files of an `application/zip` body. Returns `201 Created` with its 32-hex ID and `Location`. |
| `GET /api/v1/projects/{id}` | Gives the project's usage: its bytes and files, and the limit for each. |
| `DELETE /api/v1/projects/{id}` | Stops the project's compiles and removes it with all its files. |
| `PUT /api/v1/projects/{id}/files/{path}` | Writes the body as the file at `path`, making the directories on the way. |
| `DELETE /api/v1/projects/{id}/files/{path}` | Removes the file, or the directory and everything in it. |
| `POST /api/v1/projects/{id}/compile` | Triggers a build (`main`, optional `engine` and `synctex`). Returns `202 Accepted` with the `compileId`, its queue position and `Location`, or `429` when too many compiles are waiting. |
| `DELETE /api/v1/projects/{id}/compile` | Cancels the waiting compile and stops the running build. |
| `GET /api/v1/projects/{id}/compiles/{compileId}` | Gives the compile's state: `waiting` with its position, `running`, or `finished` with its outcome. With `?wait=<seconds>`, up to 60, it answers as soon as the compile finishes. |
| `WS /api/v1/projects/{id}/compile/stream` | Sends the latest compile's state on connect, then `started`, `progress` (`passStarted`, `passFinished`, `toolStarted`, `toolFinished`, `skippedUpToDate`, `rerunScheduled`) and `finished` with the outcome, for each compile. |
| `GET /api/v1/projects/{id}/pdf` | Serves the published PDF of `?main=` (default `main.tex`) with `ETag` (BLAKE3 hash) and HTTP Range support for PDF.js. |
| `GET /api/v1/projects/{id}/synctex/forward?file=...&line=...&column=...` | Forward search (source line → PDF boxes) via `synctex view`, in the build of `?main=`; `column` is optional. Gives `pdf` and `boxes`, each with its `page`, the point `x`, `y` to scroll to, and `left`, `top`, `width`, `height` to highlight, in PDF points from the page's top-left corner. `429` when too many searches are running, `422` when the search can't finish. |
| `GET /api/v1/projects/{id}/synctex/inverse?page=...&x=...&y=...` | Inverse search (PDF point → source) via `synctex edit`, in the build of `?main=`. Gives `sources`, each a project `file` and its `line`. |
| `DELETE /api/v1/projects/{id}/cache` | Cleans `.maketex/` (including `.aux`, `.maketex.db`, and `.fmt` cache) for a clean rebuild, and keeps the sources. |

### JSON Result Contract (Sanitized)

A finished compile, as `GET …/compiles/{compileId}` gives it. The stream's
`finished` message carries the same `outcome`.

```json
{
  "compileId": "5d0c8f3e2b7a4c1e9f6a0b3d2c1e4f5a",
  "state": "finished",
  "outcome": {
    "compileId": "5d0c8f3e2b7a4c1e9f6a0b3d2c1e4f5a",
    "status": "succeeded",
    "waitedMs": 2,
    "durationMs": 412,
    "success": true,
    "upToDate": false,
    "engine": "pdflatex",
    "engineReason": "",
    "passes": 2,
    "rerunReasons": ["pass 2: main.aux changed"],
    "diagnostics": [
      {
        "severity": "warning",
        "category": "undefined-citation",
        "file": "chapters/intro.tex",
        "line": 42,
        "message": "Citation 'knuth84' on page 2 undefined"
      }
    ],
    "diagnosticsOmitted": 0,
    "pdf": "main.pdf",
    "synctex": "main.synctex.gz"
  }
}
```

What changed from the first sketch:

- **`status`** is one of `succeeded`, `failed`, `refused`, `superseded`,
  `cancelled` or `error`. A compile that never built, such as one refused
  or replaced while waiting, has no build fields. A `refused` or `error`
  compile has a `message` saying why.
- **`pdf` and `synctex`** are the published files' paths, relative to the
  project, in place of `pdfEtag` and `synctexAvailable`. The `ETag` comes
  with the PDF itself.
- **A diagnostic** leaves out `file`, `line`, `category` and `hint` when it
  has none, and may give a `missingFile`.
- **`diagnosticsOmitted`** counts the diagnostics past the first 500.

---

## Workspace Lifecycle & Warm Starts

The usual session is a person editing one document for an hour or so and
then leaving. The first compile of that session, and the first after a
break, should be as fast as the hundredth. This section is about what has
to exist for that, and who keeps it.

### What "warm" means

With bwrap or nsjail, a sandbox is created per program and costs about
5–15 ms, so there is no box to keep alive. What is slow when cold is the
state around it:

| State | Cold cost | Scope |
|---|---|---|
| The project's `.maketex/`: `.maketex.db`, `.aux`/`.bbl`, the precompiled preamble `.fmt` | A full multi-pass rebuild instead of one incremental pass | Per project, writable |
| luaotfload's font database and other `TEXMFVAR` caches | Seconds to minutes on a first LuaLaTeX run | Shared, read-only |
| TeX Live's files in the page cache | Slower first passes | The host |
| A gVisor or Firecracker sandbox (Layer 3 only) | Hundreds of milliseconds to boot | Per session |

Warm therefore means: the project's workspace is on local disk with its
`.maketex/` intact, and the shared caches were built before anyone
arrived.

### Keep it out of the runner

The sandbox runner stays stateless: given a launch spec and a workspace,
it runs one program. Warmth is a separate **workspace lifecycle** layer
above it that decides what exists when a build arrives. The runner only
sees what a lease hands it:

```
Workspace lifecycle (policy)                 Sandbox runner (stateless)
  acquire(projectId) -> Lease                 run(spec, lease.workspace, lease.profile)
    restores the workspace, starts warm-up      bwrap: workspace at /work,
  release on disconnect, then idle timers       shared caches mounted read-only
  evicts cold workspaces to object storage
```

The runner never decides whether a workspace exists or should be kept,
and the lifecycle never knows how programs are isolated. Moving from bwrap
to microVMs changes what a lease holds, not the policy.

### Building shared caches into the image

luaotfload's font names database, font maps and format files are built
when the image is built and mounted read-only into every sandbox
(`TEXMFVAR` pointing at a writable per-session overlay for anything
genuinely new). No user pays for building them, and no tenant can write
into what another reads. This is the largest single win and costs nothing
at runtime.

### Three states per project

| State | When | Where the workspace is | A build |
|---|---|---|---|
| **Hot** | An editor is connected | Local disk | Runs at once, incrementally |
| **Warm** | Everyone disconnected, idle less than the warm timeout | Local disk | Still incremental: someone back from lunch waits for one pass |
| **Cold** | Idle past the warm timeout | Object storage, including `.maketex/` | Restored first, then incremental |

- **The disconnect is the signal.** Closing the editor closes its
  WebSocket, which starts the idle timer; gaps between compiles say little,
  since people read and think between saves. Starting values: hot to warm
  after 30–60 minutes without a connection, warm to cold after a day.
  Phase 4's metrics should replace these with measured ones.
- **Warm up on open, not on first compile.** When an editor connects, the
  lifecycle restores a cold workspace and starts a background build, which
  also rebuilds the preamble `.fmt` if needed. By the first save the build
  is a single warm pass.
- **Cold storage keeps incremental state.** `StateDatabase` stores paths
  relative to the project root, so a workspace restored onto any compile
  node, under any path, keeps its cache hits.
- **Eviction is LRU under a disk budget,** not only by age: a burst of
  new projects evicts the longest-idle warm ones first, and a hot
  workspace is never evicted.

### With microVMs (Layer 3)

There a sandbox does cost something to start, so "hot" also means one
live VM per connected session: acquired with the lease, kept while the
editor is connected, and shut down by the same idle timer. The runner
sends work to whichever VM its lease names.

### Where each part lands

- **Phase 2:** shared caches built into the sandbox image; the runner
  takes its workspace and mounts from a lease rather than finding them.
- **Phase 3:** the lifecycle layer itself (leases, the three states,
  warm-up on connect), beside the per-project coordinator. Built in
  maketex-server#20, where a cold project's compiles are forgotten and its
  workspace stays on local disk. See "Phase 3 decisions: the workspace
  lifecycle".
- **Phase 4:** cold storage and LRU eviction under a disk budget, with a
  request restoring an evicted workspace, and the metrics (cold vs warm
  build time, time to first PDF after connect, cache hit rate) that tune
  the timers. Built in maketex-server#26 and #28, with a local directory as
  the cold store and object storage left for later, and in
  maketex-server#22. See "Phase 4 decisions".

---

## Security Verification Plan (Before Launch)

Before exposing the API to untrusted users, ship an automated security test
suite verifying that malicious `.tex` fixtures are blocked cleanly:
1. **Env exfiltration**: LuaLaTeX `os.getenv("MAKETEX_TEST_SECRET")` returns `nil`.
2. **Host file read**: `\input{/etc/passwd}` and Lua `io.open("/etc/passwd")` fail.
3. **Cross-tenant escape**: `% !TEX root = ../other-tenant/main.tex` and symlinked
   `evil.tex -> /etc/passwd` are rejected before invoking TeX.
4. **Infinite loop**: `\def\x{\x}\x` terminates at `processTimeout` with zero
   surviving child/grandchild processes.
5. **Stdout flood**: infinite `\message{...}` loop is capped by
   `maxOutputBytes` without spiking server RSS.
6. **Network isolation**: Lua or `biber` URL fetch fails immediately inside the
   unshared network namespace.

---

## Phased Implementation Roadmap

1. **Phase 1 — Core seams (`maketex` repo)**: `POSIX_SPAWN_SETPGROUP`,
   `WaitLimits::maxOutputBytes`, `inheritEnv`/`baseEnv`, `ProcessRunner` hook,
   `projectRoot` containment, and optional `texSystemRoots` override.
   Built as `BuildOptions::processRunner`, `inheritEnvironment`,
   `maxProcessOutputBytes` and `projectRoot`, and process groups on POSIX
   (Windows job objects already end the whole tree).
2. **Phase 2 — Sandbox runner** (`maketex-server`, plus the path guard in
   maketex): `bwrap` `ProcessRunner`, the `maketex-sandbox-exec` helper for
   cgroups v2 and rlimits, TeX hardening, the host-side path guard for
   `.fls`/`.aux`-named files, and the security test suite. See "Phase 2
   decisions".
3. **Phase 3 — Drogon service**: worker pool, per-project latest-wins
   cancellation, REST + WebSocket streaming, PDF serving with `ETag`, SyncTeX
   forward/inverse endpoints. The service sets the build options itself: it
   never honours an uploaded `maketex.toml`'s `[[tool]]`, `shell-escape` or
   `output-dir`, which would let the project choose what runs and where it
   writes. Uploads refuse symlinks and special files.
   Done. Built: workspaces with a disk quota the kernel enforces, uploads,
   and the build options and limits, in maketex-server#10; the worker pool,
   with per-project latest-wins cancellation and a deadline for each build,
   in maketex-server#13; the HTTP and WebSocket API, with zip uploads and
   the PDF served with `ETag` and ranges, on loopback only, in
   maketex-server#15; SyncTeX forward and inverse search, run by `synctex`
   in the sandbox, in maketex-server#17; and the workspace lifecycle, with
   hot, warm and cold projects and a warm-up when an editor connects, in
   maketex-server#20. See "Phase 3 decisions".
4. **Phase 4 — Scale & hardening**: LRU workspace cache eviction,
   Prometheus metrics (compile duration, pass count, queue depth, cache hit
   rate), and the general seccomp profile Phase 2 deferred. Built: the
   metrics in maketex-server#22; cold storage, evicting the least recently
   used workspaces to a local directory under a disk budget, in
   maketex-server#26, with its metrics in #28; and the seccomp profile, built
   by libseccomp, in maketex-server#27. See "Phase 4 decisions". Alongside
   them: example projects, each built through the API, in
   maketex-server#23; a client that checks a running server against them, in
   #24; and an OpenAPI 3.1 description the tests hold the server to, in
   #25. The gVisor/Firecracker backend for public multi-tenant deployments
   is left out of Phase 4.
