# Coding Agents Guide

## Type Naming Convention

Naming follows the layer a type lives in.  The libraries under `deps/` are standard-library
shaped, so they use `snake_case`.  The OS under `rpibaremetalos/` uses CamelCase for its own
domain types -- 167 CamelCase types to 7 snake_case, and all 50+ enums CamelCase.

### Libraries -- `deps/` (minimalclib, minimalstdio, minimalstdlib, minimalcrypto, fat32filesystem, minimaltcpip, baremetalbase)

- **Primary type names** (classes, structs, enums, aliases) use lowercase `snake_case` (e.g., `block_header`, `lru_cache`, `binary_semaphore_array`).
- **Type aliases** should be descriptive and follow the same convention, often ending in `_type` or `_allocator_type` when it clarifies intent (e.g., `cache_entry_type`, `map_entry_allocator_type`).
- **Type-trait aliases** may use the standard C++ `_t` suffix (e.g., `common_type_t`, `remove_cvref_t`).
- **Avoid CamelCase** for new type names unless matching a standard-library type or existing external API.
- **Data members** are `snake_case_` with a trailing underscore, which marks a member as opposed to a local.  Public
  or private, struct or class makes no difference: `entry.state_`, `lease.address_`.  Only names that mirror the
  standard library keep theirs (`pair::first`, `from_chars_result::ptr`).
- **Name the fields when building a struct whose members share a type**, with designated initializers:
  `{.source_ = our_address, .destination_ = server}`.  A swapped pair then reads wrong at the call site, and
  members named out of order don't compile.  Rather than give a function two same-typed parameters a caller could
  swap, have it take such a struct (`ipv4_endpoints`, `link_addresses`, `udp_ports`).
- **Fallible operations return their result, not a `bool` and output references.**  Use the `<result>` types from
  minimalstdlib under a class's own alias: `value_result<Code, T>`, `status_result<Code>` when there is no value,
  `pointer_result<Code, T>` for a `unique_ptr`, `reference_result<Code, T>`, and `value_result_with_error_info`.  The
  code is an enum named `*_result_code` whose first value is `SUCCESS = 0`, with a `to_string` for it:
  `using parse_result = minstd::value_result<parse_result_code, arp_packet>;`.  A failure with no reason worth naming
  uses `minstd::simple_success_or_failure`.  Return a failure as `minstd::unexpected(code)`, never with `SUCCESS`.
  What an operation produces comes back in its result, never through a caller's buffer (see below).

### OS -- `rpibaremetalos/`

- **Classes, structs and enums** use `CamelCase` (e.g., `PlatformInfo`, `SDCardController`, `SchedulerClock`, `HostType`).  Acronyms stay upper-case: `EMMCControllerType`, `BCM2711ExceptionManager`, `RPI5PlatformInfo`.
- **Enums** are declared `typedef enum class Name : uint32_t { ... } Name;` with **ALL_CAPS values** (e.g., `LogLevel::DEBUG_1`, `TaskResultCodes::USER_BINARY_NOT_FOUND`).
- **Methods** are `PascalCase`.  **Member variables** are `snake_case_` with a trailing underscore, public struct members included.  **Local variables** are `snake_case`.
- **File names** are `snake_case`, named for the primary type they declare (`platform_info.h` holds `PlatformInfo`).
- **snake_case remains correct for library-style types written inside the OS** -- allocators and standard-library adapters (`dynamic_allocator`, `static_allocator`, `xoroshiro_random_device`, `numeric_limits`) -- and for names mirroring an external API (`iproc_rng200_dev`, after Linux's `iproc-rng200`).

## Strings, Buffers and Pointers

No naked pointers.  Text is a string, bytes are a buffer, an object that may be absent is a result or an optional.
A pointer is the last resort, used only where nothing else can do the job, and it stays inside the class that needs it.

### Rules
- **Text is a string.**  Take text as `minstd::string_view`: it accepts a literal, a `minstd::string` and a character
  array, and reads an array only to its end.  Return text a class holds as `const minstd::string &`.  Return text
  made on the spot as a `minstd::fixed_string<N>` sized for the longest result (`ipv4_address::string_type`), and an
  enum's name as a `minstd::string_view` of a literal.  Never `const char *`, and never a `char[]` parameter (it
  decays to a pointer and its size is never checked).
- **Bytes are a buffer.**  The types are minimalstdlib's `<bytes>`.  Take bytes to read as a `byte_view`.  Bytes an object owns live in a `byte_buffer<N>`,
  exposed read-only through its `view()`.  A function that produces bytes returns them, owned, by value
  (`dhcp_message::to_bytes()`, `dns_query::to_bytes()`), and never writes through a caller's `uint8_t *`.
- **Reads and writes are bounds-checked by the type.**  Read with `byte_view`'s `operator[]`, `be16()`, `be32()`,
  `first()` and `subview()`, which give zeros or an empty view past the end.  Build with `byte_buffer`'s `append*()`,
  which cut off what doesn't fit, and patch with `put_be16()`, which only rewrites bytes already written.  No pointer
  arithmetic, no `memcpy` to a computed address.
- **Compare bytes with `equal_bytes()`,** which stops at the first difference, so never for a secret or an authentication
  tag: minimalcrypto's own types compare those with `==`.
- **An invariant is a type.**  A value that must be valid (a normalized host name, a parsed address) is a class only a
  validating factory can make (`dns_name::parse()`), not a `const char *` with a precondition in a comment.
- **Something that may be absent is a result, not a null pointer.**  Return `reference_result<Code, T>` for a
  reference that may be missing, and hold a reseatable one as `minstd::optional<minstd::reference_wrapper<T>>`.
  Split "set or clear" into two methods (`set_activity_listener(listener &)`, `clear_activity_listener()`) rather
  than taking a pointer that may be null.
- **Where a pointer is unavoidable, contain it.**  Memory from outside -- a device ring, a C struct, a CLI token --
  enters through one explicit boundary (`byte_view(const uint8_t *, size_t)`, `minstd::string_view(token)`), and
  `data()` exists only to copy back out to such an interface.  An atomic slot read from an ISR may hold a pointer,
  private to its class.  `unique_ptr` and `pointer_result` own heap objects; a raw owning pointer never appears.

```cpp
const ipv4_address::parse_result gateway = ipv4_address::from_string(minstd::string_view(parser.NextToken()));
const dns_query::bytes_type query = dns_query{id, name}.to_bytes();      //  owns its bytes; can't overflow
send(query.view());
context << minstd::format(buffer, "{} is {}\n", name.text(), address.to_string());
```

## Class `static constexpr` Constants

### Rules
- **Use ALL_CAPS with underscores** for class `static constexpr` constants (e.g., `WORD_BITS`, `TAIL_MASK`).

### Examples
- `block_header`
- `cache_entry_type`
- `map_entry_allocator_type`
- `common_type_t`

## Class Member Ordering

### Rules
- **Private nested types first**: When a class contains private nested structs or classes (implementation details like nodes, blocks, arenas), place them in a `private:` section at the top of the class, before the `public:` section.
- **Public API second**: The `public:` section with constructors, destructors, and public methods follows the private types.
- **Private members and methods last**: A second `private:` section contains member variables, helper methods, and virtual method overrides.
- **Public nested types are an exception**: When a nested type is part of the public API (e.g., iterators, tokens, entries), it belongs in the `public:` section.

### Layout
```cpp
class example_resource
{
private:
    // Constants
    static constexpr size_t SOME_CONSTANT = 64;

    // Private nested structs/classes (implementation details)
    struct internal_node { ... };
    struct internal_block { ... };

public:
    // Constructors, destructor, public methods
    example_resource(...);
    ~example_resource();
    size_t size() const noexcept;

private:
    // Member variables
    size_t count_;

    // Helper methods
    void do_something();

    // Virtual method overrides
    void *do_allocate(size_t bytes, size_t alignment) override;
};
```

### Reference Files
- `lockfree_single_arena_resource.h`, `avl_tree`, `list`, `forward_list`

## Comments

Let the code speak for itself.  Clear names and obvious code come first; a comment is for what
the code cannot say.  Fewer, shorter comments are better than many distracting ones.

### Rules
- **Comment what a reader cannot see**: lifetime and ownership rules, threading and ISR safety,
  memory ordering, why a choice was made, and behavior a caller depends on that the signature does
  not show (e.g. "a duplicate id is reported even when the database is full").
- **Don't restate names**: no comment on a method, data member, constant or enum value whose name
  already says what it is (`// Remaining space` above `Available()`, `// The statistic this link
  records` above `Statistic()`).  Plain enum values get no comment; annotate only a value with a
  non-obvious meaning (`TIMESTAMP, // raw timer ticks; 0 = never`).
- **Don't restate what the compiler enforces**: if a `static_assert`, concept, `requires` clause,
  `= delete` or `final` already guarantees it, don't also say it in prose.
- **Avoid fragile comments**: they go stale silently.  Don't list every result code a function can
  return -- name only the ones whose meaning a caller relies on.  Don't name callers ("the reaper
  task calls this"), describe history ("ids 13-15 were …"), or state facts about other modules
  that nothing here checks.
- **Keep them short**: a function comment is usually one line, a class comment a few lines plus,
  where it helps, one short usage example.  Don't repeat in a member comment what the class comment
  already says.
- **Be correct**: when changing code, update or delete the comments it touches.  A wrong comment is
  worse than none.

## Source Layout

Under `rpibaremetalos/`, one directory per privilege level, each with its own `include/` and `src/`:

- **`kernel/`** -- EL1.  `kernel/include/` holds its own headers; `kernel/src/c/devices/` is the kernel's side of each
  device: the interfaces kernel code uses, the proxies that call an EL0 driver, and the drivers still in the kernel.
- **`kernel/config/`** -- the limits the kernel builds its dependencies with (`minimaltcpip_config.h`).
- **`hypervisor/`** -- EL2, built and updated separately (`hypervisor/AGENTS.md`).
- **`supervisor/`** -- EL3, the armstub.  It copies the hypervisor out of `boot_bundle.bin`, checks its signature and
  `kernel8.img`'s, and starts neither if one is bad: the green LED then blinks 2 for the hypervisor or 3 for the kernel,
  with no console output.  It trusts the keys it was built with, so copy all three files to a board together.
- **`crypto/`** -- the signed-image header and its check for EL1, EL2 and EL3, the tool that signs images, and the
  committed test key.  It calls only `deps/minimalcrypto`, uses no FP/SIMD and is compiled by each component.  Cryptographic
  primitives come from that library: don't write one here.
- **`userland/`** -- EL0: `runtime/` (start-up, system-call stubs, the linker script, C++ support, string functions),
  `apps/` (programs loaded from the SD card), `drivers/` (one directory per driver, and `lib/` for what they share), `services/` (one
  per service), `library/` (heap, logging and random numbers for a program that links the libraries under `deps/`).
- **`include/`** -- only what components share: `uapi/` (the kernel/userland ABI), `hypervisor_config.h` and the
  low-level headers the supervisor and hypervisor also read.  A header only the kernel uses goes in `kernel/include/`.

## EL0 Drivers and Services

A driver has a device, or stands in for one in tests.  A service has none: the filesystem, the network and the command line.  What this
section says of drivers goes for services too, unless it is about devices.

A driver is a user program in `rpibaremetalos/userland/drivers/<name>/`, its `main()` in `<name>_driver.c` or `.cpp`,
that sees only `include/uapi`.  The build signs it, with the record in `userland/drivers/records/<name>.record`, into one file,
`<name>.drv` (`include/uapi/program_record.h`): add it to `CARD_DRIVERS` (`Makefile.aarch64.mk`), and the build puts it in
`/drivers` on the boot partition.  A changed driver needs only its file copied: `driver swap NAME` runs it at
once, and so does the next start.  A restart after an exit uses the copy the kernel kept in memory.
A driver or service that isn't the system's own needs no change to the kernel: it is found by its file, at boot or with `driver load NAME` or `service load NAME`, as below.
A service is in `userland/services/<name>/`, its `main()` in `<name>_service.cpp` and its record in `userland/services/records/<name>.record`.  Its file is
`<name>.svc`, in `/services` (`CARD_SERVICES`), and its commands are `list services` and `service swap NAME`.
The drivers of the console, the screen and the SD card, the filesystem service and the command line are in `boot_bundle.bin` instead (`BUNDLE_DRIVERS`, `BUNDLE_SERVICES`,
`include/boot_bundle_config.h`), which the firmware loads: a changed one needs that file copied, and the system halts if one is missing or refused,
unless it is `optional_`, as the screen's is.
They are in `/drivers` and `/services` as well, for a swap.  What drivers share goes in `userland/drivers/lib/` (the SDHCI host), and what every EL0 program needs in `userland/runtime/` (EL0 has no libc).
Pure code can be host-tested by including the source in a test, as `wifi_chip_erom_test.cpp` and
`sdhci_clock_test.cpp` do.

- **Driver logic is C++, protocol code may stay C.**  C++ at EL0 has no exceptions, RTTI, heap or libstdc++
  (`userland/runtime/cxx_runtime.cpp`); `main` is `extern "C"`, takes the
  `StartInformation` page (`include/uapi/start_information.h`), and `crt0.S` runs global constructors before it.  A C
  header called from C++ carries `extern "C"` guards.
- **Hardware differences are subclasses, chosen once.**  The kernel names the controller in the driver's argument;
  a factory (`SdhciHost::Create`) turns it into the controller's object, and nothing after asks which it is.  A
  controller that behaves differently overrides a virtual of the standard one (`sdhci_controllers.cpp`); one that
  doesn't uses the standard class.

- **The kernel runs drivers and services alike:** both are a `SystemProgram` (`services/system_program.h`), which the program manager
  starts, restarts and swaps.  What differs is in `DeviceDriver` and `Service`: the manager
  uses the kind only to check a file and to name it.
- **The kind is signed** with the record, and the kernel refuses a driver's file for a service and the reverse.  Only a service
  may have a heap or rights to the system, and only a driver a device.
- **A service may link the libraries under `deps/`.**  Only a service is compiled with kernel headers, for the interfaces a library shares with the kernel, and
  its makefile rule, a call of `SERVICE`, names each kernel source it takes: plain code, with no privileged instruction.  Its heap is
  `ProgramHeap`, as the OS's allocators mask interrupts.  Nothing constructed before `main()` may need the library's setup.

- **Give it only what it needs:**
  - its device in `user_device_registry.cpp`, whose pages must also be on the board's stage-2 allow-list
    (`hypervisor_memory.c`);
  - what the kernel does for that device's driver in `user_device_setup.cpp`: whether the board has it, what the driver is told of it at its start, and a reset
    if it must start from a known state.  The manager runs the reset on its own task before every start, restarts and swaps included (the WiFi chip's power cycle);
  - its record, a text file that names its kind, the devices it opens (`device`), the channels it serves (`serve`) and calls (`channel`), and for a
    service its rights to the system (`system`, below) and its heap (`memory`) if it uses `sc_Malloc()`.  Raise its version with each change, and
    add its rights to `test/src/program_records_test.cpp`, which holds every record against what its program is meant to have;
  - only for one that the kernel itself calls or depends on, a row in `SYSTEM_PROGRAMS` (`program_manager.cpp`), a `DeviceDriver` or a `Service`, with the most its record may
    ask for (`ProgramLimits`), and its channel in `SYSTEM_CHANNELS` (`channel_registry.h`).
- **The kernel refuses a file that asks for more** than its program may have, belongs to another program or isn't signed by a key it trusts, and the program stays
  down (`REFUSED`).  One whose device the board lacks is `no device`.
- **A program found on the card is known by its record alone.**  At boot the kernel lists `/drivers` and `/services` (`services/program_finder.h`) before it starts any program from the
  card.  The file has the record's name, with `_` for `-`, and is refused, with a line in the log, if its name, a channel it serves or a device of its
  is another program's.  It starts at boot if its record has `run at-boot`, and has the lowest priority with `run background`.
- **Its later files may serve and open only what it was registered with,** as that was checked against the other programs'.  Its other rights are those of the file that runs.  It
  stays known until the next boot, with or without its file.
- **A channel that isn't the system's is there once a program that serves it is registered:** its `serve` line says what it carries beside its messages, `data-size 64 KB` or
  `rings`, or nothing.  That never changes, so a new version with another is refused.  Until then `sc_ChannelConnect()` returns `CHANNEL_NO_SERVER`, and any signed program may ask for the channel.
- **Ids are for the running system only:** `ChannelId` and `ProgramId` name the system's own, and those of the found ones come after them, in the order they were found.  The
  kernel's code asks for one of those by name (`FindChannel()`, `FindProgram()`).
- **Device registers** take `DeviceRead32` / `DeviceWrite32`, or `DeviceWrite8` where a register needs a byte store:
  single accesses, since EL2 can't emulate a pair or a writeback on a trapped page.  A block through a mediated data
  port takes one `sc_DeviceTransfer`, falling back to single reads on `DEVICE_NOT_SUPPORTED`.
- **The protocol** is a header in `include/uapi`.  The kernel's proxy treats whatever the driver writes as untrusted.
- **A proxy never hangs its caller:** calls take timeouts, and a call that times out calls `RestartProgram`.  While a
  driver starts or restarts, calls wait for it for up to 4 s beyond their timeout, and for 2 s while it is swapped.  Code that
  can't block, an ISR or a holder of a spinlock, uses a ring and `Channel::Signal()`, never `Call()`.
- **The kernel reads files with `BootFile`** (`filesystem/boot_file.h`), and the command line works on volumes with `CardVolume`
  (`userland/services/cli/card_volume.h`), both through the filesystem service: only it has FAT32, and only it calls the SD card's driver.
  The program manager's task may use neither: it restarts the service.  A change isn't repeated when the service exits under it, as it may
  have been made.
- **An EL0 program calls a channel as a client**, with `sc_ChannelConnect` and `sc_ChannelCall`, given a `channel` line in its
  record.  A driver with clients receives with `sc_ChannelReceiveFrom`: it says who sent each request, and
  returns `CHANNEL_CLIENT_EXITED` when a client is gone, so the driver frees what it kept for it.  A server that would
  call itself, through others or not, is refused.  A client whose call timed out after 10 s or more can have the hung
  driver restarted with `sc_ServerRestart`, if its `channel` line has `restart-server`; one that has the driver's packet rings can at any time.
- **A reply that doesn't fit ends the call:** both sides get `CHANNEL_TOO_LONG`, the client gets none of it, and the server can receive
  the next request.  The request was carried out all the same.
- **A bus master's DMA memory belongs to its device,** not to a channel: `dma_size` in its row of `user_device_registry.cpp`.  The
  driver has it non-cacheable at `registers + DEVICE_DMA_OFFSET`, and copies between it and its channel's data area, so no client
  shares memory with the device.
- **Every driver and service can be replaced while it runs:** it calls `sc_ProgramTakeOver()` before it opens anything, and
  `sc_ProgramHandOver()` when a receive returns `CHANNEL_QUIESCE` (`include/uapi/program_swap.h`).  `SwapProgram()` then
  replaces it without failing a call.  A driver with a reset function has its device reset between the two: its proxy's
  listener gets `Released()`, as after an exit.  A new version that keeps exiting is replaced by the old one.
- **What clients would lose in a swap is passed on:** the old driver calls `sc_ProgramPassState()` before it hands over, and
  `sc_ProgramPassMoreState()` for each further piece; the new one calls `sc_ProgramTakeState()` for each, before its first receive.  A
  piece is at most 64 KB, and a driver has 4, and one more for each 64 KB of its heap.  The new one checks all of it and
  starts without it if it makes no sense.  The filesystem service passes its open files (`service_state.h`) and the network
  service its sockets and the stack's state, so handles survive a swap, though not a crash or a kill.
- **The state's layout has a number,** at the front of the state and in the record's `state-layout`: raise both with any change to
  it.  A swap to a file with another number is refused, as the new version couldn't read the state;
  `driver swap NAME drop-state` or `service swap NAME drop-state` (`SwapState::DROP`) replaces it all the same, and its clients lose what they had open.
- **A swapped driver's own connections to other channels end as it hands over,** so a NIC's driver takes the new service at once.
- **A network driver** serves the packet rings of `include/uapi/packet_ring.h` on its channel, for one client: the network
  service, or a test program.  `userland/drivers/test_nic/` is the reference.  Who has the rings, and what they are told, is
  `RingServer`'s (`userland/drivers/lib/ring_server.h`): without a client, leave the rings alone.  Take the driver's own
  requests from the kernel only.  To add a NIC, give it a bit in the service's argument (`NETWORK_ARGUMENT_*`), a
  `RingInterface` in the service, a row in `interfaces[]` (`net/network.cpp`) and `rings` on its record's `serve` line.
- **A client has the rings with `sc_ChannelMapRings()`,** which maps them, and only them, for one client at a time; it then attaches as
  `packet_ring.h` describes.  When a driver exits, the kernel clears the link and the token in the rings' status, so its client
  sees the link down until the next driver serves.  The rings are free again once the client is released and the driver has started afresh.
- **The network service** (`userland/services/network/`) has the only TCP/IP stack, on the NICs' rings (`RingInterface`), and gives
  programs and the kernel sockets (`include/uapi/network.h`).  It has one
  thread, so no request may wait for the network: answer `NETWORK_WOULD_BLOCK`, and let the stack's events notify the client.
  `SocketService` makes no system calls, so its tests run on the host.  What the stack knows of an interface goes out as the
  structs of `network.h` (`interface_report.cpp`), and a traced frame as text, so no client parses frames.
- **The kernel parses no frames.**  It uses minimaltcpip for addresses and names only, and the build fails if the stack is linked
  into it.
- **The kernel and the command line ask the service with the same functions,** `net/network_calls.h`: plain code, over the
  `AskNetwork()` that each has of its own (`net/network_client.h`).  Only the kernel configures interfaces and traces their
  frames (`net/network.h`).  A program with `system network` asks it to, with `sc_Manage()`.
- **The kernel keeps each interface's settings** (`net/network.cpp`), as given to `ConfigureNetworkInterface()` and the like, and
  tells them to every new service process.  One that took over the old one's state ignores those it already has, so
  addresses and leases stay.  Sockets survive a swap; a handle is stale after an exit, or a swap that drops the state.
- **What the service passes on** is its handles and links (`SocketService::Save()`, `RingInterface::Link()`), then what
  minimaltcpip's `network_stack::save()` writes.  A change to either, or to the stack's limits, raises `NETWORK_STATE_LAYOUT`
  (`network_state_layout.h`): a `static_assert` in `socket_service.cpp` catches a new stack layout or limit, not a new field of the service's own.
- **A program waits for events with `sc_EventWait()`:** a bit for each channel it calls (`CHANNEL_EVENT_BIT`), set when the server
  calls `sc_ChannelNotify()`, exits, or receives for the first time.  Events merge, so look at what may have changed.  One
  that also serves a channel waits in its receive, which returns `CHANNEL_EVENT`, then takes them with `EVENT_NO_WAIT`.
  It receives in every round, even with frames waiting: a driver on its core can always have more, and its callers would time out.
- **The command line** (`userland/services/cli/`) has the console's input and runs all commands but some tests.  A new command goes
  in the program, as a function and a row of its table (`commands.cpp`).
- **A test runs where the code it calls does.**  One that uses a service as any client can is in the program: `test_<name>.cpp`,
  over `TestRun` (`test_support.h`), with `program_control.h` to start, kill and swap drivers.  A test that needs the kernel from inside,
  or `hello.bin` as a second program, is in the kernel (`kernel/src/c/cli/`): a `test` that the program doesn't have goes there as text
  (`cli/kernel_commands.h`).  The kernel runs one at a time on a task of its own, so it goes on if the command line is replaced meanwhile.
- **What a program may ask of the system is a `system` line in its record** (`include/uapi/management.h`): the console's input
  (`console-input`) with `sc_ConsoleRead()`, the kernel's state (`inspect`) with `sc_Inspect()`, and with `sc_Manage()` the operations of the
  groups `power`, `programs`, `update`, `network` and `modules`.  They don't wait, but for the
  hypervisor's update and for a driver or service to answer: an event tells the program when to call again.  A new operation gets its group in
  `GroupOfOperation()` (`task/system_groups.h`), and without one is refused to all.
- **What a process may do is its `GrantTable`** (`task/grant_table.h`), made from its signed file before it runs, and never changed.  A handle is
  an index into it, so it means nothing in another process.  The kernel takes the channel or device from the grant
  (`Channel(handle)`, `Device(handle)`), and never makes an id of a handle.  `ChannelSet` and `UserDeviceSet` are for bookkeeping, and grant nothing.
- **A swap goes by the new version's own grants:** it is refused unless they cover each channel the old one serves and each device
  it has open, and the old one goes on.  `list grants [NAME]` shows what each running program has.
- **A record's entries only allow, and the kernel refuses a file with anything in it that it doesn't know,** as that may be a limit: another
  type of entry, or a name.  The kernel enforces two attributes, both on a `channel` line: `rings`, to map the channel's packet rings, and `restart-server`, for `sc_ServerRestart()`.
  All others there are for the channel's server.  `userland/tools/program_record.py` makes the record, and its `show` prints that of a signed file.
- **A server limits its clients by the attributes of their `channel` lines,** such as `channel filesystem read path /data`.  Its own line names all that it
  knows, `serve filesystem understands "read write path ..."`, and the kernel passes on no request of a client with another: `CHANNEL_NOT_PERMITTED`, also after a swap
  to a version that no longer knows it.  The names, and that list, are in the protocol's header (`FILESYSTEM_SCOPE_*`, `FILESYSTEM_UNDERSTANDS`), and `program_records_test.cpp` compares it with the record.
- **Such a server asks `ScopesOfClients::Of()`** (`userland/runtime/client_scopes.h`, over `sc_ChannelClientGrant()`) for each request, and `Forget()`s a client on `CHANNEL_CLIENT_EXITED`.  What a
  client may do is in a pure header that the host tests include (`file_rights.h`, `network_rights.h`, `usb_rights.h`).  Each line is a scope of its own: a request needs one line that allows all of it.  A line
  without attributes gives nothing there.  Only a request that the kernel itself sent is unlimited, and the client's id alone doesn't say that.  A server without `understands` serves all its clients alike.
- **A path is checked folder by folder, by where each is on the volume** (`FolderCheck`), and the service goes on with the folder that it checked, never with the path again.  `.` and `..` are refused to all.  What is directly in the
  boot volume's root, and in its folders `drivers`, `services`, `apps`, `modules`, `firmware` and `overlays`, needs `system-files` too.
- **Each system call names what a program must hold to make it,** in `NeededFor()` (`task/system_call_needs.h`), and the kernel checks that
  before the call's handler runs: `SYS_NOT_PERMITTED`.  A call missing there is refused to all, so add a new one.
- **What a program may do never depends on the build.**  An unsigned one runs in every build, with the safe calls only: it writes text
  without control characters, has at most 16 MB of heap and 8 MB of stack, exits, yields, sleeps, and reads its own statistics.
- **A test's program has rights only from a signed file too:** `hello.bin` with a record from `userland/apps/records/`, as `tests/NAME.exe` on the card.  A new one is a record there,
  a row in `cli/test_programs.h`, and one in `program_records_test.cpp`.  `HelloProgram` and `ForkTestProgram()` start it; `ForkServiceTask()` is for the unsigned `hello.bin`.
- **What a program asks for and must wait on,** such as a WiFi scan, runs on a kernel task (`RequestTask`, `task/request_task.h`).
  `EVENT_COMMAND_FINISHED` tells of the end, and `sc_Inspect()` gives the result.
- **The kernel gives its state as structs** (`include/uapi/inspection.h`, `services/inspection.cpp`), a page of a list at a time,
  and the program makes the text.  What a command needs of the kernel is a field or a subject there, not a call of its own.
- **A big buffer that the kernel takes often is a `PageBuffer`** (`platform/page_buffer.h`), not a block of its heap: the heap never
  merges freed blocks, and holds back over a hundred on each core before it uses one again.
- **The screen** is the `video` driver's (`userland/drivers/video/`).  The kernel has the firmware allocate the framebuffer at boot, gives the driver its first
  screen as the device `framebuffer`, and draws nothing.  It writes the console's text to a ring in the driver's channel (`include/uapi/video.h`)
  and never waits: a driver that falls behind loses text, and a new one draws the ring's 64 KB again, so it passes on no state.
- **A driver that nothing waits for** is `background_` in its definition, and has the lowest priority.  One with much to do at a time looks at its channel in
  between, as a swap waits 500 ms for it.
- **A busy driver keeps lower priorities waiting** for up to several hundred milliseconds, as a task's counter falls by one each 50 ms tick.  So
  what callers wait for runs above the default of 1: a service, a driver, and above both the program manager (`services/system_program.h`).
- **A program that serves no channel** has `sc_EventWait()` as its only wait, and `EVENT_HAND_OVER` there tells it of a swap:
  it then calls `sc_ProgramHandOver()`, as a server does on `CHANNEL_QUIESCE`.  The kernel's events are bits 61 to 63, above any channel's.
- **A test in the kernel waits with `SleepFor()`, never `PhysicalTimer::Wait()`,** which keeps the core from what it waits for.  A task that
  measures time has a priority to match (`TIMING_PRIORITY`), or it measures how busy the SD card's driver is.
- **A driver's tests** go in `test drivers`, including killing the driver and checking its proxy recovers.

## Toolchain

The compiler is Arm GNU Toolchain 15.2.Rel1 (GCC 15.2.1).  Every project builds C with `-std=c17` and C++ with
`-std=c++20`, including EL0 programs and the native test builds.  Strict C17 has no `asm` keyword, so C code writes
`__asm__`.

## What Goes on a Card

`image/debug`, or `image/release` for a release, holds all of a card's files and nothing else: copy the whole of it.  The build
empties it first, so it is never a mixture of two builds.

- **What no card needs goes in the build directory:** `sd.img`, the ELF files, the symbols, and a release's `hypervisor.bin` for `hypervisor update`.
- **QEMU's card is filled from the same directory,** so the tests run what a board gets.  A new file for the card needs only its copy there.
- **`test/tools/sync_card.ps1` updates a card on Windows** when it is inserted.  It knows by name which files only the board tests need:
  add a new one to its `TEST_FILES`, or it stays on a card that goes from debug to release.

## Release Build

`make all RELEASE=1 SIGNING_KEY=/path/key.pem SIGNING_KEY_ID=2 SIGNING_KEYS=2:/path/key.pem` builds what is shipped, into
`build/release` and `image/release`.  The key stays outside the repository.  `make qemu-regression` with the same variables runs a
short suite on it.

- **A release has no tests, and nothing that only they need:** no `test` command, test driver, test device, `hello.bin` or right to
  reach them.
- **Code for the tests alone is within `#ifdef WITH_TESTS`,** which every other build and the host tests define.  Three places are left out whole:
  `kernel/src/c/cli/`, `userland/services/*/test_*.cpp`, and the drivers that the makefile adds to `CARD_DRIVERS` for the tests.
- **The tests' drivers are found on the card as any other,** so the kernel has no row for them.  One that `test load` copies, or that a test swaps in, is in `/tests` (`TEST_DRIVERS`).
- **A test's device comes first in its enum,** so that one `#ifdef` there and one in its table leave it out.

## Kernel Memory Permissions

Nothing in the kernel is both writable and executable.  Code is read-only, `.rodata` is read-only and never executes, and
all other memory never executes, on every core (`SCTLR_EL1.WXN`).  A write to a `const` object faults and stops the
kernel, so don't cast `const` away to write.  A new linker section goes on the right side of `__rodata_start` and
`__rodata_end` (`kernel/link.template.ld`), as the page tables follow those symbols (`platform_mmu.h`).  Stage-2 holds the
same for code and `.rodata`, whatever the kernel's own tables say (`hypervisor/AGENTS.md`).  `test wxn` checks both.

Pins and clocks are set in `InitializePlatform()`, before stage-2 is on.  Their registers can't be reached after that.

## Floating Point and SIMD

FP/SIMD is on at EL0 and EL1 all the time.  `float`, `double` and SIMD work in all kernel and library code, interrupt
handlers included, with no guard, special file or section.

### Rules
- **Every kernel entry saves all of FP/SIMD** in its exception frame (`KernelEntry`), runs the kernel on the default
  FPCR, and restores everything on exit (`KernelExit`).  `FullCPUState`, `S_FP_SIMD_FRAME_OFFSET` and
  `S_FULL_CPU_STATE_FRAME_SIZE` describe one layout and change together.
- **A task switch saves only d8-d15, FPCR and FPSR** (`SwitchCPUState`).  It is a function call, so the other registers
  are caller-saved, and an interrupted task's are already in its exception frame.
- **Hand-written assembly follows AAPCS64:** it preserves d8-d15 and FPCR for its caller.
- **EL2 and EL3 stay on `-mgeneral-regs-only`.**  They don't save the kernel's registers, so a single FP instruction
  there corrupts whatever they interrupted.  Nothing they link may be built with FP.
- **After changing these flags, rebuild from clean** (`make deps_clean`, `make clean`, `make all`).  Make does not
  track flags.

### Validation

Run `test fpsimd` and the QEMU regression, whose second pass enforces alignment.  This must print nothing, as EL2 and
EL3 may not touch FP/SIMD:

```bash
aarch64-none-elf-objdump -d --no-show-raw-insn build/hypervisor.elf build/supervisor.elf |
  grep -E '[ ,\[{][qdsv]([0-9]|[12][0-9]|3[01])([,. ]|$)'
```

## Plans

### Rules
- **Plans go in `plans/`** at the repository root, one Markdown file per piece of work, named in upper case for it:
  `plans/MINIMALTCPIP_LONG_LINKS_PLAN.md`.  A plan written elsewhere, such as in plan mode, is moved there.
- **Plans stay local**: `plans/` is in `.gitignore`.  Don't commit a plan; what a change needs to explain goes in its
  commit message, its PR or the README.

## Git Workflow

### Rules
- **Always work in a branch**: Never commit directly to `main`. Create a feature branch for every set of changes so that all work flows through a GitHub pull request.
- **Never commit unless explicitly told to**: Do not stage or commit changes without an explicit instruction from the user to do so. Building, testing, and editing files is fine at any time; committing is not.

## Pre-Commit Cleanup

Always remove temporary, debug, and junk files before creating any commit.

### Rules
- **Never commit temp/debug output**: Files such as `gdb_output*.txt`, `core`, `*.log`, `*.tmp`, scratch files, or any file created during a debugging session must be deleted before committing.
- **Inspect before staging**: Run `git status` and review all untracked and modified files. Remove anything that is not intentional source, documentation, or build configuration.
- **Use `.gitignore`**: If a category of temp file recurs, add a pattern to `.gitignore` rather than relying on manual cleanup each time.
- **No "I'll clean it up later" commits**: Every commit should leave the repository in a clean, reviewable state with no leftover investigation artifacts.

## Unit Test Creation

Tests live in `rpibaremetalos/test/src/` and use the CppUTest framework.  They run natively
(x86-64 host) via `make test` from `rpibaremetalos/`.

### File Template

```cpp
// Copyright <year> Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "cpputest_support.h"        //  Always first -- pulls in TestHarness + heap helpers

#include "path/to/header_under_test.h"

//  Additional includes as needed (e.g. <string.h>, <limits>, "heaps.h")

namespace
{
    //  …all test groups and tests…
}
```

Every test file is wrapped in an anonymous namespace.  Files are auto-discovered by the
Makefile (`wildcard test/src/*.cpp`), so no Makefile change is needed to add a new test
file.  However, if the module under test is not already compiled into the test binary,
add its `.cpp` to `CPP_SRC` (or `C_SRC`) in `Makefile.test.mk`.

### Test Groups

One `TEST_GROUP` per logical aspect of the API (constants, parsing, formatting,
comparison, copy semantics, etc.).  Wrap each group in the diagnostic pragmas because
CppUTest generates a variable that triggers `-Wunused-variable`:

```cpp
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
    TEST_GROUP(MyFeatureTests)
    {};
#pragma GCC diagnostic pop
```

### Naming Conventions

- **Group names**: `CamelCase` + `Tests` suffix, named for the feature being tested
  (e.g., `UUIDConstantTests`, `ParseHexUint32PrefixTests`, `PointerResultExpandedTests`).
- **Test names**: `PascalCase` verb phrase describing the *behavior* under test
  (e.g., `NumericDigitsMapToTheirValue`, `ReseedingReproducesFirstUuid`,
  `TrichotomyHoldsAcrossGeneratedSet`).  Avoid names that describe a single input value;
  name the behavior instead.

### Grouping Principle -- One Test Per Behavior, Not Per Input

This is the most important rule.  A test should verify one *behavior* and may contain
multiple `CHECK_*` calls covering several related inputs.  Do **not** create one test
per input value.

**Good** -- one behavior, many inputs:
```cpp
TEST(ParseHexUint32StopTests, StopsAtWhitespaceAndControlChars)
{
    CHECK_EQUAL(0x1A, ParseHexUint32("1A BC"));
    CHECK_EQUAL(0x1A, ParseHexUint32("1A\tBC"));
    CHECK_EQUAL(0x1A, ParseHexUint32("1A\nBC"));
    CHECK_EQUAL(0x1A, ParseHexUint32("1A\rBC"));
}
```

**Good** -- exhaustive range via loop:
```cpp
TEST(HexDigitValueTests, NumericDigitsMapToTheirValue)
{
    for (char c = '0'; c <= '9'; ++c)
    {
        CHECK_EQUAL(c - '0', HexDigitValue(c));
    }
}
```

**Bad** -- one test per input:
```cpp
TEST(HexDigitValueTests, DigitZeroReturnsZero)  { CHECK_EQUAL(0, HexDigitValue('0')); }
TEST(HexDigitValueTests, DigitOneReturnsOne)    { CHECK_EQUAL(1, HexDigitValue('1')); }
// …ten more identical tests…
```

When in doubt, ask: *if this test fails, does the failure message tell me which specific
input was wrong?*  If yes, the inputs belong in the same test.  `CHECK_EQUAL` prints both
expected and actual values, so the failing line identifies the exact input.

### Assertions

| Macro | Use for | Example |
|---|---|---|
| `CHECK_EQUAL(a, b)` | Numeric equality (most common) | `CHECK_EQUAL(42, result.Value());` |
| `CHECK_TRUE(expr)` | Boolean true | `CHECK_TRUE(result.Successful());` |
| `CHECK_FALSE(expr)` | Boolean false | `CHECK_FALSE(a == b);` |
| `CHECK(expr)` | General truthiness | `CHECK(a != b);` |
| `STRCMP_EQUAL(a, b)` | C-string equality | `STRCMP_EQUAL("de:ad:be:ef:01:23", buf);` |
| `POINTERS_EQUAL(a, b)` | Pointer identity | `POINTERS_EQUAL(buf, ret);` |

**Enum comparisons**: cast both sides to `int` (or the underlying type) to avoid
CppUTest printing the enum name instead of the value:
```cpp
CHECK_EQUAL(static_cast<int>(SimpleSuccessOrFailure::SUCCESS),
            static_cast<int>(result.ResultCode()));
```

### What to Cover

For every class or function under test, aim for these categories (skip any that don't
apply):

1. **Constants and defaults** -- static members, default-constructed state, sentinel
   values (e.g., `NIL`, `MAX`, all-zeros).
2. **Core functionality** -- the primary operation with representative inputs.
3. **String / formatting** -- `ToString`, buffer lengths, dash positions, case.
4. **Bit-level invariants** -- version bits, variant bits, flag fields.  Verify both
   the accessor method *and* the string representation agree.
5. **Comparison operators** -- reflexivity (`a == a`, `!(a < a)`), ordering between
   known sentinels, trichotomy (for every pair exactly one of `<`, `==`, `>` holds),
   anti-symmetry (`a < b` iff `b > a`).
6. **Determinism** -- seed → generate → record; re-seed → generate → compare.  Also
   verify that `SeedRNG(0)` or equivalent falls back to a default.
7. **Copy / move semantics** -- copy constructor, assignment, move constructor,
   move assignment.  Verify the value survives and (for move) the source is valid.
8. **Edge cases** -- empty input, max-length input, overflow / wrap-around, leading
   zeros, sign characters, whitespace-only.
9. **Error / failure paths** -- failure codes, null pointers, missing entities.
10. **Integration / real-world patterns** -- the way the code is actually called in
    production (chained results, sequential operations).

### Build Environment Constraints

The test build uses a non-standard toolchain configuration.  Be aware of these
limitations:

- **`-DCPPUTEST_USE_STD_C_LIB=0`** -- the standard C library is *not* linked.
  `strlen`, `strchr`, etc. are unavailable.  Use the minimalclib equivalents declared
  in `deps/minimalclib/include/string.h` (e.g., `strnlen`, `strncmp`, `strtoklit`).
  Include them with `#include <string.h>` (resolves to minimalclib's header via
  `-I../deps/minimalclib/include`).
- **`-fno-exceptions -fno-rtti`** -- no `try/catch`, no `dynamic_cast` on polymorphic
  types at runtime (compile-time casts are fine).
- **`-D__NO_LOGGING__`** -- logging macros compile to nothing.
- **Heap resources** -- `__os_dynamic_heap_resource`, `__os_static_heap_resource`,
  `__os_filesystem_cache_heap_resource` are defined in `cpputest_main.cpp`.  Do not
  redefine them in test files.  If you need `dynamic_new<T>()` (from `heaps.h`),
  include `heaps.h` which declares the resources `extern` -- but do **not** also write
  your own `extern` declaration in the test file, as the by-value vs by-reference
  forms conflict.
- **`putchar_`** -- stubbed in `cpputest_main.cpp`; required by minimalstdio's `printf`.
  No action needed in test files.

### Validation

After creating or modifying tests, always run:

```bash
cd rpibaremetalos && make test
```

The full suite must pass.  To run only the new test group during development:

```bash
./test/build/cpputest_main.exe -g MyNewGroupTests
```
