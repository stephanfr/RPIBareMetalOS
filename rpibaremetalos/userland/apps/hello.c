// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  The EL0 side of the address-space tests.  Built as a fixed-address flat binary linked
//      at S_USER_IMAGE_BASE (see user/user.template.ld) and loaded by LoadUserBinary().
//
//  The case number and its payload are packed into the start information's one argument:
//
//      case    = argument & 0xFF
//      payload = argument >> 8
//
//  Cases:
//
//      0  -> the positive case: it just prints
//      1  -> read the kernel linear map        -> permission fault (EL1-only)
//      2  -> read 0x80000, the kernel image PA -> translation fault: nothing
//                                is mapped there in a task's TTBR0
//      3  -> write user text                   -> permission fault (RO)
//      4  -> execute from the stack            -> permission fault (UXN)
//      5  -> per-task heap isolation           -> must print "isolated"
//      ...
//      12 -> user statistics: sets the four below, then waits for the kernel to zero the gauge (a service)
//      13 -> the statistics system calls, run while a case 12 process (payload: its process id) waits (a service)
//      14 -> an ordinary process: its statistics are private data, never registered
//      15 -> sc_Sleep for payload milliseconds, timed with the system counter
//      16 -> writes to payload, a page the kernel maps but stage-2 doesn't, once the kernel sets the gauge to 2
//      17 -> writes and reads back offset 0x20 of payload, EL2's mediated test device, once the gauge is 2
//                                                         -> killed by the abort EL2 injects (a service)
//      18 -> the device calls on the test timer; payload holds CASE_18_* flags.  Reports 0x1800 + its failure count
//                in the gauge, then waits for the kernel to set it to 2 (a service)
//      19 -> serves the test-echo channel until asked to exit or crash (a service; the program manager's test-echo
//                driver runs it from the copy embedded in the kernel).  With CASE_19_CHECKS it first reports 0x1900 +
//                its start-up failures in the gauge.  With CASE_19_EXPECT_* it only checks that opening the channel
//                is refused, and reports 0x1900 + its failure count as case 18 does
//      20 -> checks its FP/SIMD registers start at zero and survive switches and syscalls; reports 0x2000 + its failure
//                count in the gauge, then waits for the kernel to set it to 2 (a service)
//      21 -> the kernel-only clone call  -> refused, its result pointers not written
//      22 -> calls a kernel function that only returns, payload bytes into the kernel's linear map
//                                                         -> permission fault (UXN)
//      23 -> a client of the test-echo channel, which a case 19 process serves; payload holds CASE_23_* flags.  Reports
//                0x2300 + its failure count as case 18 does
//      24 -> checks its start information; the public statistic holds the first bytes of its random numbers.  Reports
//                0x2400 + its failure count as case 18 does (a service)
//      25 -> write the start information       -> permission fault (RO)
//      26 -> takes the test NIC's packet rings from the kernel and echoes frames through them until the gauge is
//                CASE_26_STOP; payload holds CASE_26_* flags.  Its counter is the frames echoed, its public statistic the
//                times it attached.  Reports 0x2600 + its failure count when it starts to echo, and again as case 18 does
//      27 -> a client of the network service, over the test NIC; payload holds CASE_27_* flags.  Reports 0x2700 + its
//                failure count as case 18 does; with CASE_27_UNTIL_STOPPED also once connected, and then streams until the
//                gauge is CASE_27_STOP
//      28 -> asks for the console's input, a halt, a kernel command and the drivers' state, as only the command line may  -> refused
//      29 -> reads a debug register            -> EL2 traps it, and it is undefined
//      30 -> an unsigned program without a grant: makes every system call but the safe ones -> refused; then asks for more
//                heap than it may have, and writes control characters, which are dropped
//      31 -> an unsigned program: writes the last page of the stack it may have, then the one below it -> translation fault
//      32 -> a client of the test-echo driver with two scopes: checks that the driver is given them, each time the kernel sets the gauge
//                to CASE_32_EXPECT_ALLOWED, and that its call is refused for CASE_32_EXPECT_REFUSED.  Reports 0x3200 + its failure
//                count first, after each, and for CASE_32_STOP as case 18 does
//      33 -> a client of the filesystem service with rights to some folders (payload 0), or to all but the system's files
//                (payload 1).  Reports 0x3300 + its failure count as case 18 does
//      34 -> a client of the network service that may listen on one port and read the status.  Reports 0x3400 + its failure count as
//                case 18 does

#include <stdint.h>

#include "console.h"
#include "filesystem.h"
#include "network.h"
#include "packet_ring.h"
#include "program_record.h"
#include "start_information.h"
#include "system_calls.h"
#include "user_address_space.h"

//  The base of the kernel's linear map, which the fault cases probe.  Kernel addresses are not part of the user ABI,
//      so this is not in include/uapi: it must match S_KERNEL_VA_BASE in include/asm_config.h.

#define KERNEL_VA_BASE    0xFFFFFF8000000000UL

//  Registered by the loader before main() runs in a service loaded from this binary; in an ordinary process they
//      are private data.

#define HELLO_GAUGE_ID      1u
#define HELLO_COUNTER_ID    2u
#define HELLO_STAMP_ID      3u
#define HELLO_PUBLIC_ID     4u

USER_GAUGE_STATISTIC(hello_gauge, USER_STATISTIC_PRIVATE, HELLO_GAUGE_ID, "hello", "gauge", "Set to the case 12 payload", 0);
USER_COUNTER_STATISTIC(hello_counter, USER_STATISTIC_PRIVATE, HELLO_COUNTER_ID, "hello", "counter", "Incremented 1000 times by case 12", 0);
USER_TIMESTAMP_STATISTIC(hello_stamp, USER_STATISTIC_PRIVATE, HELLO_STAMP_ID, "hello", "stamp", "Stamped by case 12");
USER_GAUGE_STATISTIC(hello_public, USER_STATISTIC_PUBLIC, HELLO_PUBLIC_ID, "hello", "public", "Set to HELLO_PUBLIC_VALUE by case 12", 0);

#define HELLO_BINARY_PATH   "hello.bin"                         /* what the kernel tests fork */

#define HELLO_PUBLIC_VALUE  0x7075626CLL                        /* "publ" */
#define CASE_13_OWN_VALUE   0x1313LL
#define CASE_14_VALUE       0x1414LL

static uint32_t ProcessId(void)
{
    uint64_t id;
    __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(id));
    return (uint32_t)id;
}

static int SameString(const char *a, const char *b)
{
    while ((*a != '\0') && (*a == *b))
    {
        a++;
        b++;
    }

    return *a == *b;
}

static uint64_t CounterTicks(void)
{
    uint64_t ticks;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(ticks));
    return ticks;
}

static uint64_t CounterFrequency(void)
{
    uint64_t frequency;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    return frequency;
}

//  Cases 16 and 17: sets the gauge to 1, then waits up to 10 s for the kernel to set it to 2.

static int WaitForTheKernel(const char *timeout_message)
{
    UserGaugeSet(&hello_gauge, 1);

    const uint64_t deadline = CounterTicks() + (10 * CounterFrequency());

    while (UserStatisticGet(&hello_gauge) != 2)
    {
        if (CounterTicks() > deadline)
        {
            sc_Write(timeout_message);
            return 0;
        }

        sc_Yield();
    }

    return 1;
}

//  Cases 18 and 19: sets the gauge to 'report', then waits up to 10 s for the kernel to set it to 2.

#define CASE_24_REPORT          0x2400LL
#define CASE_18_REPORT          0x1800LL
#define CASE_18_EXPECT_DENIED   0x1             /* forked without the grant */
#define CASE_18_EXPECT_BUSY     0x2             /* forked while another process owns the timer */
#define CASE_18_NO_INTERRUPTS   0x4             /* QEMU's raspi4b: the timer's interrupt never reaches the GIC */
#define CASE_18_INTERRUPTS      10

#define TIMER_CS                0x00
#define TIMER_CLO               0x04
#define TIMER_C3                0x18
#define TIMER_MATCH_3           0x08
#define TIMER_TICKS_PER_MS      1000            /* the system timer runs at 1 MHz */

static void ReportToTheKernel(long long report)
{
    UserGaugeSet(&hello_gauge, report);

    const uint64_t deadline = CounterTicks() + (10 * CounterFrequency());

    while ((UserStatisticGet(&hello_gauge) != 2) && (CounterTicks() <= deadline))
    {
        sc_Yield();
    }
}

static int Check(int passed, const char *failure)
{
    if (!passed)
    {
        sc_Write(failure);
    }

    return passed ? 0 : 1;
}

static int TestTimerInterrupts(uint32_t timer, uint64_t registers)
{
    int failures = 0;

    for (int i = 0; i < CASE_18_INTERRUPTS; i++)
    {
        DeviceWrite32(registers + TIMER_CS, TIMER_MATCH_3);
        DeviceWrite32(registers + TIMER_C3, DeviceRead32(registers + TIMER_CLO) + (2 * TIMER_TICKS_PER_MS));

        failures += Check(sc_InterruptWait(timer, 1000000) == DEVICE_SUCCESS, "case 18: FAIL no timer interrupt within 1 s\n");
        failures += Check((DeviceRead32(registers + TIMER_CS) & TIMER_MATCH_3) != 0, "case 18: FAIL woken without a match\n");

        DeviceWrite32(registers + TIMER_CS, TIMER_MATCH_3);

        failures += Check(sc_InterruptAck(timer) == DEVICE_SUCCESS, "case 18: FAIL the ack was refused\n");
    }

    return failures;
}

static int TestDeviceCalls(unsigned long flags)
{
    uint32_t timer = 0;
    uint64_t registers = 0;
    int failures = 0;

    if (flags & CASE_18_EXPECT_DENIED)
    {
        return Check((sc_DeviceOpen(DEVICE_NAME_TEST_TIMER, &timer, &registers) == SYS_NOT_PERMITTED) && (registers == 0),
                     "case 18: FAIL opened without the grant\n");
    }

    failures += Check(sc_DeviceOpen("no-such-device", &timer, &registers) == DEVICE_NOT_FOUND, "case 18: FAIL an unknown device was not refused\n");
    failures += Check((sc_DeviceOpen(DEVICE_NAME_CONSOLE_UART, &timer, &registers) == DEVICE_NOT_PERMITTED) && (registers == 0),
                      "case 18: FAIL opened a device it wasn't given\n");
    failures += Check(sc_InterruptWait(0, 1000) == DEVICE_INVALID_HANDLE, "case 18: FAIL a wait on an unopened device was not refused\n");
    failures += Check(sc_InterruptAck(0x100) == DEVICE_INVALID_HANDLE, "case 18: FAIL a bad handle was not refused\n");

    const int opened = sc_DeviceOpen(DEVICE_NAME_TEST_TIMER, &timer, &registers);

    if (flags & CASE_18_EXPECT_BUSY)
    {
        failures += Check(opened == DEVICE_BUSY, "case 18: FAIL opened a device another process owns\n");
        return failures;
    }

    if (opened != DEVICE_SUCCESS)
    {
        sc_Write("case 18: FAIL the test timer did not open\n");
        return failures + 1;
    }

    uint32_t reopened = 0xFFFFFFFF;
    uint64_t registers_again = 0;

    failures += Check((sc_DeviceOpen(DEVICE_NAME_TEST_TIMER, &reopened, &registers_again) == DEVICE_SUCCESS) &&
                      (reopened == timer) && (registers_again == registers),
                      "case 18: FAIL opening it again gave a different answer\n");
    failures += Check((registers >= S_USER_DEVICE_BASE) && (registers < S_USER_DEVICE_TOP), "case 18: FAIL mapped outside the device windows\n");
    failures += Check(sc_DeviceOpen(DEVICE_NAME_TEST_TIMER, &timer, (uint64_t *)KERNEL_VA_BASE) == DEVICE_BAD_ADDRESS,
                      "case 18: FAIL a kernel address for the result was not refused\n");

    //  Its handles are its own: one device and one channel, which it calls but doesn't serve, so no interrupt may go there.

    uint32_t echo = 0xFFFFFFFF;
    uint64_t echo_data_size = 0;

    failures += Check((timer == 0) && (sc_InterruptAck(timer + 1) == DEVICE_INVALID_HANDLE), "case 18: FAIL its only device is not handle 0\n");
    failures += Check((sc_ChannelConnect(CHANNEL_NAME_TEST_ECHO, &echo, &echo_data_size) == CHANNEL_SUCCESS) && (echo == 0),
                      "case 18: FAIL its only channel is not handle 0\n");

    for (uint32_t handle = 0; handle < 2 * PROGRAM_MAX_CHANNELS; handle++)
    {
        failures += Check(sc_InterruptRoute(timer, handle) == DEVICE_INVALID_HANDLE, "case 18: FAIL routed an interrupt to a channel it doesn't serve\n");
    }

    //  The timer isn't a page EL2 mediates, so a transfer through it is refused, whatever its arguments.

    uint32_t words[4] = {0};

    failures += Check(sc_DeviceTransfer(0x100, 0, words, 4, DEVICE_TRANSFER_TO_BUFFER) == DEVICE_INVALID_HANDLE,
                      "case 18: FAIL a transfer on a bad handle was not refused\n");
    failures += Check(sc_DeviceTransfer(timer, TIMER_CLO, words, 4, DEVICE_TRANSFER_TO_BUFFER) == DEVICE_NOT_SUPPORTED,
                      "case 18: FAIL a transfer through an unmediated page was not refused\n");
    failures += Check(sc_DeviceTransfer(timer, TIMER_CLO, words, DEVICE_TRANSFER_MAX_WORDS + 1, DEVICE_TRANSFER_TO_BUFFER) == DEVICE_NOT_SUPPORTED,
                      "case 18: FAIL a transfer of more than a block was not refused\n");
    failures += Check(sc_DeviceTransfer(timer, 0x1000, words, 4, DEVICE_TRANSFER_TO_BUFFER) == DEVICE_NOT_SUPPORTED,
                      "case 18: FAIL a transfer past the registers was not refused\n");
    failures += Check(sc_DeviceTransfer(timer, TIMER_CLO, (void *)KERNEL_VA_BASE, 4, DEVICE_TRANSFER_TO_BUFFER) == DEVICE_BAD_ADDRESS,
                      "case 18: FAIL a transfer into kernel memory was not refused\n");

    //  Its own registers, mapped for it to read and write, but not memory the kernel copies through.

    UserStatisticRecord record;

    failures += Check(sc_ReadStatistic(USER_STATISTIC_SELF, HELLO_GAUGE_ID, (UserStatisticRecord *)(registers + TIMER_C3)) == USER_STATISTIC_BAD_ADDRESS,
                      "case 18: FAIL a result into the device's registers was not refused\n");
    failures += Check(sc_FindStatistic(USER_STATISTIC_SELF, (const char *)registers, "gauge", &record) == USER_STATISTIC_INVALID_ARGUMENT,
                      "case 18: FAIL a string in the device's registers was not refused\n");
    failures += Check(sc_DeviceTransfer(timer, TIMER_CLO, (void *)registers, 1, DEVICE_TRANSFER_TO_DEVICE) == DEVICE_BAD_ADDRESS,
                      "case 18: FAIL a transfer from the device's registers was not refused\n");

    const uint32_t before = DeviceRead32(registers + TIMER_CLO);
    sc_Sleep(2000);
    failures += Check(DeviceRead32(registers + TIMER_CLO) - before >= 2 * TIMER_TICKS_PER_MS, "case 18: FAIL the timer's counter did not advance\n");

    //  Nothing armed: C3 a full counter wrap away, and any match from before cleared and its ring drained.

    DeviceWrite32(registers + TIMER_CS, TIMER_MATCH_3);
    DeviceWrite32(registers + TIMER_C3, DeviceRead32(registers + TIMER_CLO) - 1);
    sc_InterruptAck(timer);
    sc_InterruptWait(timer, 1000);

    failures += Check(sc_InterruptWait(timer, 20000) == DEVICE_TIMED_OUT, "case 18: FAIL a wait with nothing armed did not time out\n");

    if (!(flags & CASE_18_NO_INTERRUPTS))
    {
        failures += TestTimerInterrupts(timer, registers);

        if (failures == 0)
        {
            sc_Write("case 18: device interrupts OK\n");
        }
    }

    if (failures == 0)
    {
        sc_Write("case 18: device calls OK\n");
    }

    return failures;
}

//  Case 19: the test-echo channel's protocol.  The first byte of a request is its operation; `test drivers` sends
//      them (kernel/src/c/cli/test_command.cpp).

#define CASE_19_REPORT          0x1900LL
#define CASE_19_EXPECT_DENIED   0x1             /* forked without the grant */
#define CASE_19_EXPECT_BUSY     0x2             /* forked while another process serves the channel */
#define CASE_19_EXPECT_CYCLE    0x8             /* forked with a grant to call the channel too */
#define CASE_19_CHECKS          0x4             /* nobody calls until it reports its start-up checks in the gauge */

#define CASE_19_NEVER_READY     0x10            /* never takes over */
#define CASE_19_KEEPS_SERVING   0x20            /* won't hand over the first time it is told to quiesce */
#define CASE_19_DIES_ADOPTING   0x40            /* exits once it has taken over */
#define CASE_19_SLOW_TO_QUIESCE 0x80            /* takes 250 ms to hand over, of the 500 it has */
#define CASE_19_OPENS_TIMER     0x100           /* has the test timer open too */

#define ECHO_OP_ECHO            1               /* replies with each byte of the request plus one */
#define ECHO_OP_SLOW            2               /* sleeps for the little-endian milliseconds in bytes 1-4, then replies */
#define ECHO_OP_STATUS          3               /* replies with its failure count, then the replies the kernel dropped */
#define ECHO_OP_OVERSIZE        4               /* a byte n: replies too long in the n-th of four ways */
#define ECHO_OP_EXIT            5               /* exits without replying */
#define ECHO_OP_DATA            6               /* replies with the data's length, and the data with each byte complemented */
#define ECHO_OP_CRASH           7               /* writes to the kernel's memory, and is killed */
#define ECHO_OP_HANG            8               /* spins at EL0 without replying, until it is killed */
#define ECHO_OP_WHO             9               /* replies with the process id of the request's sender */
#define ECHO_OP_EXITS           10              /* replies with how many clients have exited, then the last one's process id */
#define ECHO_OP_HEAP            11              /* asks for a page of heap, and replies with 1 if it got one, else 0 */
#define ECHO_OP_STATE           12              /* replies with the swaps since the driver last started, then the failures all of them counted */
#define ECHO_OP_SCOPES          13              /* replies with sc_ChannelClientGrant()'s result for the sender and the length, and the scopes as data */

#define ECHO_DATA_SIZE          0x10000         /* the test-echo channel's data area */

#define ECHO_IDLE_US            10000000        /* exits after 10 s with no request */

static int TestChannelRefused(unsigned long flags)
{
    uint32_t channel = 0;
    uint64_t page = 0;
    uint64_t data_size = 0;
    const int opened = sc_ChannelOpen(CHANNEL_NAME_TEST_ECHO, &channel, &page, &data_size);

    if (flags & CASE_19_EXPECT_DENIED)
    {
        return Check(opened == SYS_NOT_PERMITTED, "case 19: FAIL served a channel without the grant\n");
    }

    if (flags & CASE_19_EXPECT_CYCLE)
    {
        return Check(opened == CHANNEL_CYCLE, "case 19: FAIL served a channel it may call\n");
    }

    return Check(opened == CHANNEL_BUSY, "case 19: FAIL served a channel another process serves\n");
}

static void PutWord(volatile uint8_t *bytes, uint32_t value)
{
    for (int i = 0; i < 4; i++)
    {
        bytes[i] = (uint8_t)(value >> (8 * i));
    }
}

static uint32_t GetWord(const volatile uint8_t *bytes)
{
    uint32_t value = 0;

    for (int i = 0; i < 4; i++)
    {
        value |= (uint32_t)bytes[i] << (8 * i);
    }

    return value;
}

//  What the test-echo driver passes on at a swap: how many there have been, its failures, and a pattern, in as many pieces as the
//      kernel takes.

#define STATE_PIECES        4
#define LAST_PIECE_LENGTH   100

static uint8_t driver_state[PROGRAM_STATE_MAX];

static uint8_t DriverStateByte(uint32_t index, uint32_t swaps)
{
    return (uint8_t)((index * 7) + (index >> 8) + swaps);
}

static int PassProgramState(uint32_t swaps, uint32_t failures)
{
    PutWord(driver_state, swaps);
    PutWord(driver_state + 4, failures);

    for (uint32_t i = 8; i < sizeof(driver_state); i++)
    {
        driver_state[i] = DriverStateByte(i, swaps);
    }

    int result = sc_ProgramPassState(driver_state, sizeof(driver_state));

    for (uint32_t piece = 1; (piece < STATE_PIECES) && (result == PROGRAM_SUCCESS); piece++)
    {
        for (uint32_t i = 0; i < sizeof(driver_state); i++)
        {
            driver_state[i] = DriverStateByte(i, swaps + piece);
        }

        result = sc_ProgramPassMoreState(driver_state, (piece < STATE_PIECES - 1) ? sizeof(driver_state) : LAST_PIECE_LENGTH);
    }

    return result;
}

static int TakeMorePieces(uint32_t swaps)
{
    int same = 1;

    for (uint32_t piece = 1; piece < STATE_PIECES; piece++)
    {
        const uint64_t expected = (piece < STATE_PIECES - 1) ? sizeof(driver_state) : LAST_PIECE_LENGTH;
        uint64_t length = 0;

        same = same && (sc_ProgramTakeState(driver_state, sizeof(driver_state), &length) == PROGRAM_SUCCESS) && (length == expected);

        for (uint32_t i = 0; i < expected; i++)
        {
            same = same && (driver_state[i] == DriverStateByte(i, swaps + piece));
        }
    }

    return same;
}

static uint32_t TakeProgramState(uint32_t *swaps)
{
    uint32_t failures = 0;
    uint64_t length = 1;

    *swaps = 0;

    const int too_small = sc_ProgramTakeState(driver_state, sizeof(driver_state) - 1, &length);

    if (length != 0)
    {
        int same = 1;

        failures += Check((too_small == PROGRAM_STATE_TOO_LONG) && (length == sizeof(driver_state)), "case 19: FAIL state over the capacity was not refused\n");
        failures += Check((sc_ProgramTakeState(driver_state, sizeof(driver_state), &length) == PROGRAM_SUCCESS) && (length == sizeof(driver_state)),
                          "case 19: FAIL the passed state was not given\n");

        *swaps = GetWord(driver_state) + 1;
        failures += GetWord(driver_state + 4);

        for (uint32_t i = 8; i < sizeof(driver_state); i++)
        {
            same = same && (driver_state[i] == DriverStateByte(i, *swaps - 1));
        }

        failures += Check(same, "case 19: FAIL the passed state differs\n");
        failures += Check(TakeMorePieces(*swaps - 1), "case 19: FAIL a further piece of state differs\n");
    }

    failures += Check((sc_ProgramTakeState(driver_state, sizeof(driver_state), &length) == PROGRAM_SUCCESS) && (length == 0), "case 19: FAIL state was given twice\n");
    failures += Check(sc_ProgramTakeState(driver_state, sizeof(driver_state), (uint64_t *)KERNEL_VA_BASE) == PROGRAM_BAD_ADDRESS,
                      "case 19: FAIL a kernel address for the state's length was not refused\n");

    return failures;
}

static uint8_t scopes[PROGRAM_RECORD_ENTRIES_SIZE];
static uint8_t scopes_again[PROGRAM_RECORD_ENTRIES_SIZE];

static void ServeEchoChannel(unsigned long flags)
{
    uint32_t channel = 0;
    uint64_t page = 0;
    uint64_t data_size = 0;
    uint64_t data_length = 0;
    uint32_t failures = 0;
    uint32_t abandoned = 0;
    uint32_t exited_clients = 0;
    uint32_t last_exited = 0;
    uint32_t swaps = 0;
    int kept_serving = 0;
    int passes_nothing = 0;
    ChannelRequest from;

    if (flags & CASE_19_NEVER_READY)
    {
        for (;;)
        {
            sc_Sleep(1000000);
        }
    }

    //  Before it takes over: from then on it serves the channel, opened or not.

    failures += Check(sc_ChannelOpen("no-such-channel", &channel, &page, &data_size) == CHANNEL_NOT_FOUND, "case 19: FAIL an unknown channel was not refused\n");
    failures += Check((sc_ChannelOpen(CHANNEL_NAME_CONSOLE, &channel, &page, &data_size) == CHANNEL_NOT_PERMITTED) && (page == 0),
                      "case 19: FAIL served a channel it wasn't given\n");
    failures += Check(sc_ChannelReceive(0, 1000, 0) == CHANNEL_INVALID_HANDLE, "case 19: FAIL a receive on an unopened channel was not refused\n");
    failures += Check(sc_ChannelReply(0x100, 0, 0) == CHANNEL_INVALID_HANDLE, "case 19: FAIL a bad handle was not refused\n");

    failures += Check(sc_ProgramTakeOver() == PROGRAM_SUCCESS, "case 19: FAIL it could not take over\n");

    if (flags & CASE_19_DIES_ADOPTING)
    {
        return;
    }

    if (sc_ChannelOpen(CHANNEL_NAME_TEST_ECHO, &channel, &page, &data_size) != CHANNEL_SUCCESS)
    {
        sc_Write("case 19: FAIL the test-echo channel did not open\n");
        return;
    }

    failures += TakeProgramState(&swaps);

    uint32_t reopened = 0xFFFFFFFF;
    uint64_t page_again = 0;
    uint64_t data_size_again = 0;

    failures += Check((sc_ChannelOpen(CHANNEL_NAME_TEST_ECHO, &reopened, &page_again, &data_size_again) == CHANNEL_SUCCESS) &&
                      (reopened == channel) && (page_again == page) && (data_size_again == data_size),
                      "case 19: FAIL opening it again gave a different answer\n");
    failures += Check(data_size == ECHO_DATA_SIZE, "case 19: FAIL the data area is the wrong size\n");
    failures += Check((page >= S_USER_CHANNEL_BASE) && (page + CHANNEL_DATA_OFFSET + data_size <= S_USER_CHANNEL_TOP),
                      "case 19: FAIL mapped outside the channel memory\n");
    failures += Check(sc_ProgramTakeOver() == PROGRAM_SUCCESS, "case 19: FAIL taking over again was refused\n");
    failures += Check(sc_ChannelReply(channel, 0, 0) == CHANNEL_NOT_SERVING, "case 19: FAIL a reply with no request was not refused\n");
    failures += Check(sc_ChannelReceive(channel, 20000, (uint64_t *)KERNEL_VA_BASE) == CHANNEL_BAD_ADDRESS,
                      "case 19: FAIL a kernel address for the data length was not refused\n");
    failures += Check(sc_ChannelReceiveFrom(channel, 20000, (ChannelRequest *)KERNEL_VA_BASE) == CHANNEL_BAD_ADDRESS,
                      "case 19: FAIL a kernel address for the request was not refused\n");

    //  Only while nobody calls: as a managed driver, its first request may already be waiting.

    if (flags & CASE_19_OPENS_TIMER)
    {
        uint32_t timer = 0;
        uint64_t registers = 0;

        failures += Check(sc_DeviceOpen(DEVICE_NAME_TEST_TIMER, &timer, &registers) == DEVICE_SUCCESS, "case 19: FAIL the test timer did not open\n");
    }

    if (flags & CASE_19_CHECKS)
    {
        failures += Check(sc_ChannelNotify(channel, 0xFFFFFFFE) == CHANNEL_NO_CLIENT, "case 19: FAIL notified a process that isn't a client\n");
        failures += Check(sc_ChannelNotify(channel, CHANNEL_SERVER) == CHANNEL_INVALID_HANDLE, "case 19: FAIL signalled itself\n");
        failures += Check(sc_ProgramHandOver() == PROGRAM_NO_SWAP, "case 19: FAIL handed over with no swap\n");
        failures += Check(sc_ProgramPassState(driver_state, 8) == PROGRAM_NO_SWAP, "case 19: FAIL passed state on with no swap\n");
        failures += Check(sc_ProgramPassMoreState(driver_state, 8) == PROGRAM_NO_SWAP, "case 19: FAIL passed more state on with no swap\n");
        failures += Check(sc_ChannelReceive(channel, 20000, &data_length) == CHANNEL_TIMED_OUT, "case 19: FAIL a receive with no caller did not time out\n");
        UserGaugeSet(&hello_gauge, CASE_19_REPORT + failures);
    }

    volatile uint8_t *request = (volatile uint8_t *)(page + CHANNEL_REQUEST_OFFSET);
    volatile uint8_t *reply = (volatile uint8_t *)(page + CHANNEL_REPLY_OFFSET);
    volatile uint8_t *data = (volatile uint8_t *)(page + CHANNEL_DATA_OFFSET);

    for (;;)
    {
        const int length = sc_ChannelReceiveFrom(channel, ECHO_IDLE_US, &from);

        data_length = from.data_length;

        if (length == CHANNEL_CLIENT_EXITED)
        {
            exited_clients++;
            last_exited = from.client;
            continue;
        }

        if (length == CHANNEL_QUIESCE)
        {
            if (flags & CASE_19_KEEPS_SERVING)
            {
                failures += (kept_serving == 0) ? Check(PassProgramState(1000, 1000) == PROGRAM_SUCCESS, "case 19: FAIL passing state on was refused\n") : 0;
                kept_serving = 1;
                sc_Sleep(10000);
                continue;
            }

            if (flags & CASE_19_SLOW_TO_QUIESCE)
            {
                sc_Sleep(250000);
            }

            //  After a swap called off, whose state must be gone, it hands over without any.

            if (!passes_nothing)
            {
                failures += Check(sc_ProgramPassState(driver_state, PROGRAM_STATE_MAX + 1) == PROGRAM_STATE_TOO_LONG, "case 19: FAIL too much state was not refused\n");
                failures += Check(sc_ProgramPassState((const void *)KERNEL_VA_BASE, 8) == PROGRAM_BAD_ADDRESS, "case 19: FAIL state from the kernel was not refused\n");
                failures += Check(PassProgramState(swaps + 1, failures) == PROGRAM_SUCCESS, "case 19: FAIL passing state on was refused\n");
                failures += Check(PassProgramState(swaps, failures) == PROGRAM_SUCCESS, "case 19: FAIL passing state on again was refused\n");
                failures += Check(sc_ProgramPassMoreState(driver_state, 1) == PROGRAM_STATE_TOO_LONG, "case 19: FAIL too many pieces of state were not refused\n");
            }

            failures += Check(sc_ProgramHandOver() == PROGRAM_NO_SWAP, "case 19: FAIL handing over returned\n");
            continue;
        }

        if (kept_serving)
        {
            failures += Check(sc_ProgramHandOver() == PROGRAM_NO_SWAP, "case 19: FAIL handed over to a swap called off\n");
            failures += Check(sc_ProgramPassState(driver_state, 8) == PROGRAM_NO_SWAP, "case 19: FAIL passed state to a swap called off\n");
            passes_nothing = 1;
            flags &= ~(unsigned long)CASE_19_KEEPS_SERVING;
            kept_serving = 0;
        }

        if (length == CHANNEL_TIMED_OUT)
        {
            sc_Write("case 19: FAIL no request for 10 s\n");
            return;
        }

        if ((length < 1) || (length > CHANNEL_MESSAGE_MAX))
        {
            sc_Write("case 19: FAIL a receive returned an impossible length\n");
            return;
        }

        int result = CHANNEL_SUCCESS;

        switch (request[0])
        {
            case ECHO_OP_ECHO:
                failures += Check(sc_ChannelReceive(channel, 1000, 0) == CHANNEL_REPLY_PENDING, "case 19: FAIL a second receive was not refused\n");
                failures += Check(data_length == 0, "case 19: FAIL an echo came with data\n");

                for (int i = 0; i < length; i++)
                {
                    reply[i] = (uint8_t)(request[i] + 1);
                }

                result = sc_ChannelReply(channel, (uint64_t)length, 0);
                break;

            case ECHO_OP_DATA:
                for (uint64_t i = 0; i < data_length; i++)
                {
                    data[i] = (uint8_t)~data[i];
                }

                PutWord(reply, (uint32_t)data_length);
                result = sc_ChannelReply(channel, 4, data_length);
                break;

            case ECHO_OP_SLOW:
            {
                const uint32_t milliseconds = (uint32_t)request[1] | ((uint32_t)request[2] << 8) | ((uint32_t)request[3] << 16) | ((uint32_t)request[4] << 24);

                sc_Sleep((uint64_t)milliseconds * 1000);

                reply[0] = ECHO_OP_SLOW;
                result = sc_ChannelReply(channel, 1, 0);

                if (result == CHANNEL_ABANDONED)
                {
                    abandoned++;
                    result = CHANNEL_SUCCESS;
                }

                break;
            }

            case ECHO_OP_STATUS:
                PutWord(reply, failures);
                PutWord(reply + 4, abandoned);
                result = sc_ChannelReply(channel, 8, 0);
                break;

            case ECHO_OP_WHO:
                PutWord(reply, from.client);
                result = sc_ChannelReply(channel, 4, 0);
                break;

            case ECHO_OP_HEAP:
                PutWord(reply, ((long)sc_Malloc(4096) > 0) ? 1 : 0);
                PutWord(reply + 4, 0);
                result = sc_ChannelReply(channel, 8, 0);
                break;

            case ECHO_OP_STATE:
                PutWord(reply, swaps);
                PutWord(reply + 4, failures);
                result = sc_ChannelReply(channel, 8, 0);
                break;

            case ECHO_OP_SCOPES:
            {
                uint64_t length = 0;
                uint64_t none = 1;
                const int from_kernel = (from.client == CHANNEL_KERNEL_CLIENT);
                const int given = sc_ChannelClientGrant(channel, from.client, scopes, sizeof(scopes), &length);

                failures += Check((sc_ChannelClientGrant(channel, 0xFFFFFFFE, scopes_again, sizeof(scopes_again), &none) == CHANNEL_NO_CLIENT) && (none == 0),
                                  "case 19: FAIL given the scopes of a process that isn't a client\n");
                failures += Check(sc_ChannelClientGrant(0x100, from.client, scopes_again, sizeof(scopes_again), &none) == CHANNEL_INVALID_HANDLE,
                                  "case 19: FAIL given scopes for a bad handle\n");

                if (!from_kernel)
                {
                    failures += Check(sc_ChannelClientGrant(channel, CHANNEL_KERNEL_CLIENT, scopes_again, sizeof(scopes_again), &none) == CHANNEL_NO_CLIENT,
                                      "case 19: FAIL a program's request passed for the kernel's\n");
                    failures += Check((sc_ChannelClientGrant(channel, from.client, scopes_again, length - 1, &none) == CHANNEL_TOO_LONG) && (none == length),
                                      "case 19: FAIL scopes longer than their buffer were not refused\n");
                    failures += Check((sc_ChannelClientGrant(channel, from.client, (void *)KERNEL_VA_BASE, sizeof(scopes), &none) == CHANNEL_BAD_ADDRESS) &&
                                          (sc_ChannelClientGrant(channel, from.client, scopes_again, sizeof(scopes_again), (uint64_t *)KERNEL_VA_BASE) == CHANNEL_BAD_ADDRESS),
                                      "case 19: FAIL scopes into kernel memory were not refused\n");
                }

                for (uint64_t i = 0; i < length; i++)
                {
                    data[i] = scopes[i];
                }

                PutWord(reply, (uint32_t)given);
                PutWord(reply + 4, (uint32_t)length);
                result = sc_ChannelReply(channel, 8, length);
                break;
            }

            case ECHO_OP_EXITS:
                PutWord(reply, exited_clients);
                PutWord(reply + 4, last_exited);
                result = sc_ChannelReply(channel, 8, 0);
                break;

            case ECHO_OP_OVERSIZE:
            {
                //  For a caller with room for 8 bytes and no data.

                static const struct
                {
                    uint64_t length;
                    uint64_t data_length;
                } replies[] = {{CHANNEL_MESSAGE_MAX + 1, 0}, {16, 0}, {8, 1}, {8, ECHO_DATA_SIZE + 1}};

                const uint32_t way = request[1] % 4;

                //  The refused reply answered the request all the same.

                failures += Check(sc_ChannelReply(channel, replies[way].length, replies[way].data_length) == CHANNEL_TOO_LONG, "case 19: FAIL a reply too long was not refused\n");
                failures += Check(sc_ChannelReply(channel, 8, 0) == CHANNEL_NOT_SERVING, "case 19: FAIL a second reply was not refused\n");
                break;
            }

            case ECHO_OP_EXIT:
                return;

            case ECHO_OP_CRASH:
                *(volatile uint64_t *)KERNEL_VA_BASE = 0;
                sc_Write("case 19: FAIL NOT KILLED\n");
                return;

            case ECHO_OP_HANG:
                for (volatile uint64_t spins = 0;; spins++)
                {
                }

            default:
                sc_Write("case 19: FAIL an unknown operation\n");
                failures++;
                result = sc_ChannelReply(channel, 0, 0);
                break;
        }

        failures += Check(result == CHANNEL_SUCCESS, "case 19: FAIL a reply was refused\n");
    }
}

//  Case 23.

#define CASE_23_REPORT          0x2300LL
#define CASE_23_EXPECT_DENIED   0x1             /* forked without the grant */
#define CASE_23_EXPECT_UNSERVED 0x2             /* forked while no process serves the channel */
#define CASE_23_HOLD            0x4             /* reports, then makes a call it is killed in */
#define CASE_23_HUNG            0x8             /* hangs the driver, and has it restarted */
#define CASE_23_HUNG_WITHOUT_RIGHT 0x10         /* hangs the driver, but may not have it restarted */

#define CLIENT_TIMEOUT_US       1000000

static uint8_t client_out[ECHO_DATA_SIZE + 8];
static uint8_t client_in[ECHO_DATA_SIZE + 8];

static int EchoWorks(uint32_t channel)
{
    const uint8_t question[3] = {ECHO_OP_ECHO, 20, 30};
    uint8_t answer[8] = {0};
    ChannelClientCall call = {.request = question, .request_length = sizeof(question), .reply = answer, .reply_capacity = sizeof(answer),
                              .timeout_microseconds = CLIENT_TIMEOUT_US};

    return (sc_ChannelCall(channel, &call) == CHANNEL_SUCCESS) && (call.reply_length == 3) && (call.data_in_length == 0) &&
           (answer[0] == ECHO_OP_ECHO + 1) && (answer[1] == 21) && (answer[2] == 31);
}

static int DataWorks(uint32_t channel, uint64_t length)
{
    const uint8_t question[1] = {ECHO_OP_DATA};
    uint8_t answer[4] = {0};

    //  Off a page boundary, so the copies cross pages unevenly.

    uint8_t *out = client_out + 3;
    uint8_t *in = client_in + 5;

    for (uint64_t i = 0; i < length; i++)
    {
        out[i] = (uint8_t)((i * 11) + (i >> 8));
        in[i] = 0;
    }

    ChannelClientCall call = {.request = question, .request_length = sizeof(question), .reply = answer, .reply_capacity = sizeof(answer),
                              .data_out = out, .data_out_length = length, .data_in = in, .data_in_capacity = length,
                              .timeout_microseconds = CLIENT_TIMEOUT_US};

    if ((sc_ChannelCall(channel, &call) != CHANNEL_SUCCESS) || (call.data_in_length != length) || (GetWord(answer) != length))
    {
        return 0;
    }

    for (uint64_t i = 0; i < length; i++)
    {
        if (in[i] != (uint8_t)~out[i])
        {
            return 0;
        }
    }

    return 1;
}

//  A call with one of its addresses replaced: refused, and the channel still works.

static int BadAddressRefused(uint32_t channel, ChannelClientCall call)
{
    return (sc_ChannelCall(channel, &call) == CHANNEL_BAD_ADDRESS) && EchoWorks(channel);
}

static int CallEchoChannel(unsigned long flags)
{
    uint32_t channel = 0xFFFFFFFF;
    uint64_t data_size = 0;
    int failures = 0;

    if (flags & CASE_23_EXPECT_DENIED)
    {
        failures += Check(sc_ChannelConnect(CHANNEL_NAME_TEST_ECHO, &channel, &data_size) == SYS_NOT_PERMITTED,
                          "case 23: FAIL connected without the grant\n");
        failures += Check(channel == 0xFFFFFFFF, "case 23: FAIL a refused connect wrote a handle\n");

        const uint8_t question[1] = {ECHO_OP_ECHO};
        ChannelClientCall call = {.request = question, .request_length = sizeof(question), .timeout_microseconds = 1000};

        failures += Check(sc_ChannelCall(0, &call) == SYS_NOT_PERMITTED, "case 23: FAIL called a channel without the grant\n");
        failures += Check(sc_ServerRestart(0) == SYS_NOT_PERMITTED, "case 23: FAIL restarted a driver without the grant\n");

        return failures;
    }

    failures += Check(sc_ChannelConnect("no-such-channel", &channel, &data_size) == CHANNEL_NOT_FOUND, "case 23: FAIL an unknown channel was not refused\n");
    failures += Check((sc_ChannelConnect(CHANNEL_NAME_CONSOLE, &channel, &data_size) == CHANNEL_NOT_PERMITTED) && (channel == 0xFFFFFFFF),
                      "case 23: FAIL connected to a channel it wasn't given\n");

    const uint8_t early[1] = {ECHO_OP_ECHO};
    ChannelClientCall unconnected = {.request = early, .request_length = sizeof(early), .timeout_microseconds = 1000};

    for (uint32_t handle = 0; handle < 32; handle++)
    {
        failures += Check(sc_ChannelCall(handle, &unconnected) == CHANNEL_INVALID_HANDLE, "case 23: FAIL called before connecting\n");
        failures += Check(sc_ServerRestart(handle) == CHANNEL_INVALID_HANDLE, "case 23: FAIL restarted a driver without connecting\n");
    }

    failures += Check(sc_ChannelConnect(CHANNEL_NAME_TEST_ECHO, (uint32_t *)KERNEL_VA_BASE, &data_size) == CHANNEL_BAD_ADDRESS,
                      "case 23: FAIL a kernel address for the handle was not refused\n");

    if (sc_ChannelConnect(CHANNEL_NAME_TEST_ECHO, &channel, &data_size) != CHANNEL_SUCCESS)
    {
        return failures + Check(0, "case 23: FAIL the test-echo channel did not connect\n");
    }

    uint32_t again = 0xFFFFFFFF;

    failures += Check((sc_ChannelConnect(CHANNEL_NAME_TEST_ECHO, &again, &data_size) == CHANNEL_SUCCESS) && (again == channel),
                      "case 23: FAIL connecting again gave a different answer\n");
    failures += Check(data_size == ECHO_DATA_SIZE, "case 23: FAIL the data area is the wrong size\n");

    uint8_t answer[8] = {0};

    if (flags & CASE_23_EXPECT_UNSERVED)
    {
        const uint8_t question[1] = {ECHO_OP_ECHO};
        ChannelClientCall call = {.request = question, .request_length = sizeof(question), .timeout_microseconds = CLIENT_TIMEOUT_US};

        return failures + Check(sc_ChannelCall(channel, &call) == CHANNEL_NO_SERVER, "case 23: FAIL a call nobody serves was not refused\n");
    }

    if (flags & CASE_23_HOLD)
    {
        const uint8_t slow[5] = {ECHO_OP_SLOW, 0xD0, 0x07, 0, 0};       //  2 s
        ChannelClientCall call = {.request = slow, .request_length = sizeof(slow), .reply = answer, .reply_capacity = sizeof(answer),
                                  .timeout_microseconds = CHANNEL_WAIT_FOREVER};

        UserGaugeSet(&hello_gauge, CASE_23_REPORT + failures);
        sc_ChannelCall(channel, &call);

        return failures + Check(0, "case 23: FAIL NOT KILLED\n");
    }

    if (flags & CASE_23_HUNG_WITHOUT_RIGHT)
    {
        const uint8_t hang[1] = {ECHO_OP_HANG};
        ChannelClientCall call = {.request = hang, .request_length = sizeof(hang), .reply = answer, .reply_capacity = sizeof(answer),
                                  .timeout_microseconds = CHANNEL_HUNG_US};

        failures += Check(sc_ChannelCall(channel, &call) == CHANNEL_TIMED_OUT, "case 23: FAIL a call to a hung driver did not time out\n");
        failures += Check(sc_ServerRestart(channel) == CHANNEL_NOT_PERMITTED, "case 23: FAIL restarted a driver without the right to\n");

        return failures;
    }

    if (flags & CASE_23_HUNG)
    {
        const uint8_t hang[1] = {ECHO_OP_HANG};
        ChannelClientCall call = {.request = hang, .request_length = sizeof(hang), .reply = answer, .reply_capacity = sizeof(answer),
                                  .timeout_microseconds = CHANNEL_HUNG_US};

        failures += Check(sc_ChannelCall(channel, &call) == CHANNEL_TIMED_OUT, "case 23: FAIL a call to a hung driver did not time out\n");
        failures += Check(sc_ServerRestart(channel) == CHANNEL_SUCCESS, "case 23: FAIL a hung driver was not restarted\n");
        failures += Check(sc_ServerRestart(channel) == CHANNEL_NOT_PERMITTED, "case 23: FAIL one call allowed two restarts\n");
        failures += Check(EchoWorks(channel), "case 23: FAIL the hung driver's successor did not answer\n");

        return failures;
    }

    uint64_t page = 0;

    failures += Check(sc_ChannelOpen(CHANNEL_NAME_TEST_ECHO, &again, &page, &data_size) == SYS_NOT_PERMITTED,
                      "case 23: FAIL served a channel it may only call\n");
    failures += Check(sc_ChannelReceive(channel, 1000, 0) == SYS_NOT_PERMITTED, "case 23: FAIL received from a channel it may only call\n");
    failures += Check(sc_ChannelReply(channel, 0, 0) == SYS_NOT_PERMITTED, "case 23: FAIL replied on a channel it may only call\n");

    for (int i = 0; i < 20; i++)
    {
        failures += Check(EchoWorks(channel), "case 23: FAIL an echo came back wrong\n");
    }

    failures += Check(DataWorks(channel, 1) && DataWorks(channel, 4096) && DataWorks(channel, ECHO_DATA_SIZE), "case 23: FAIL data came back wrong\n");

    const uint8_t who[1] = {ECHO_OP_WHO};
    const ChannelClientCall ask = {.request = who, .request_length = sizeof(who), .reply = answer, .reply_capacity = sizeof(answer),
                                   .timeout_microseconds = CLIENT_TIMEOUT_US};
    ChannelClientCall call = ask;

    failures += Check((sc_ChannelCall(channel, &call) == CHANNEL_SUCCESS) && (GetWord(answer) == ProcessId()),
                      "case 23: FAIL the driver was given another sender\n");

    void *const kernel = (void *)KERNEL_VA_BASE;

    failures += Check((sc_ChannelCall(channel, (ChannelClientCall *)kernel) == CHANNEL_BAD_ADDRESS) && EchoWorks(channel),
                      "case 23: FAIL a call in kernel memory was not refused\n");

    call = ask;
    call.request = kernel;
    failures += Check(BadAddressRefused(channel, call), "case 23: FAIL a request in kernel memory was not refused\n");

    call = ask;
    call.reply = kernel;
    failures += Check(BadAddressRefused(channel, call), "case 23: FAIL a reply into kernel memory was not refused\n");

    call = ask;
    call.reply = (void *)CallEchoChannel;
    failures += Check(BadAddressRefused(channel, call), "case 23: FAIL a reply over read-only memory was not refused\n");

    call = ask;
    call.data_out = kernel;
    call.data_out_length = 16;
    failures += Check(BadAddressRefused(channel, call), "case 23: FAIL data from kernel memory was not refused\n");

    const uint8_t data_request[1] = {ECHO_OP_DATA};

    call = ask;
    call.request = data_request;
    call.data_out = client_out;
    call.data_out_length = 16;
    call.data_in = kernel;
    call.data_in_capacity = 16;
    failures += Check(BadAddressRefused(channel, call), "case 23: FAIL data into kernel memory was not refused\n");

    call = ask;
    call.request = client_out;
    call.request_length = CHANNEL_MESSAGE_MAX + 1;
    failures += Check(sc_ChannelCall(channel, &call) == CHANNEL_TOO_LONG, "case 23: FAIL a request too long was not refused\n");

    call = ask;
    call.data_out = client_out;
    call.data_out_length = ECHO_DATA_SIZE + 1;
    failures += Check(sc_ChannelCall(channel, &call) == CHANNEL_TOO_LONG, "case 23: FAIL too much data was not refused\n");

    uint8_t small_answer[8] = {0};
    const uint8_t oversize[2] = {ECHO_OP_OVERSIZE, 1};

    call = ask;
    call.request = oversize;
    call.request_length = sizeof(oversize);
    call.reply = small_answer;
    call.reply_capacity = sizeof(small_answer);
    failures += Check((sc_ChannelCall(channel, &call) == CHANNEL_TOO_LONG) && (call.reply_length == 0) && EchoWorks(channel),
                      "case 23: FAIL a reply too long for its buffer didn't end the call\n");

    //  The driver sleeps 300 ms and this gives up after 50.  The next call waits for the late reply.

    const uint8_t slow[5] = {ECHO_OP_SLOW, 0x2C, 0x01, 0, 0};

    call = ask;
    call.request = slow;
    call.request_length = sizeof(slow);
    call.timeout_microseconds = 50000;
    failures += Check(sc_ChannelCall(channel, &call) == CHANNEL_TIMED_OUT, "case 23: FAIL a slow call did not time out\n");
    failures += Check((sc_ServerRestart(channel) == CHANNEL_NOT_PERMITTED) && EchoWorks(channel), "case 23: FAIL a slow driver could be restarted\n");

    return failures;
}

//  Case 26.

#define CASE_26_REPORT          0x2600LL
#define CASE_26_SERVES          0x1             /* serves the test-echo channel too, and waits for both in one receive */
#define CASE_26_EXPECT_BUSY     0x2             /* forked while another client has the rings */
#define CASE_26_EXPECT_DENIED   0x4             /* may call the channel, but not use its rings */
#define CASE_26_STOP            3               /* what the kernel sets the gauge to */

#define RING_FRAMES             200             /* in a round */
#define RING_IN_FLIGHT          24              /* so an echo always finds room */
#define RING_WAIT_US            100000
#define RING_POLL_US            1               /* 0 waits forever */
#define RING_ROUND_SECONDS      10

typedef struct RingClient
{
    uint32_t nic;
    uint32_t echo;                              /* the channel it serves, with CASE_26_SERVES */
    volatile uint8_t *echo_page;
    uint32_t serves;
    volatile uint8_t *data;
    uint32_t token;
    uint32_t tx_head;
    uint32_t rx_tail;
    uint32_t attached;                          /* how many times */
} RingClient;

static volatile uint32_t *RingIndex(const RingClient *client, uint32_t offset)
{
    return (volatile uint32_t *)(client->data + offset);
}

static uint32_t RingToken(const RingClient *client)
{
    volatile PacketRingStatus *status = (volatile PacketRingStatus *)(client->data + PACKET_RING_STATUS_OFFSET);

    for (;;)
    {
        const uint32_t before = __atomic_load_n(&status->sequence, __ATOMIC_ACQUIRE);
        const uint32_t token = status->token;

        __atomic_thread_fence(__ATOMIC_ACQUIRE);

        if (((before & 1) == 0) && (status->sequence == before))
        {
            return token;
        }

        sc_Yield();
    }
}

static int TryAttach(const RingClient *client, uint32_t token, int32_t *result)
{
    const PacketRingAttachRequest request = {PACKET_RING_REQUEST_ATTACH, token};
    PacketRingAttachReply reply = {0};
    ChannelClientCall call = {.request = &request, .request_length = sizeof(request), .reply = &reply, .reply_capacity = sizeof(reply),
                              .timeout_microseconds = 2 * CLIENT_TIMEOUT_US};
    const int called = sc_ChannelCall(client->nic, &call);

    *result = reply.result;

    return called;
}

//  The driver may be killed while it has the request, so this tries again.

static int AttachRings(RingClient *client)
{
    for (int i = 0; i < 5; i++)
    {
        int32_t result = -1;

        client->token++;

        if ((TryAttach(client, client->token, &result) == CHANNEL_SUCCESS) && (result == 0))
        {
            client->tx_head = 0;
            client->rx_tail = 0;
            client->attached++;
            UserGaugeSet(&hello_public, client->attached);
            return 1;
        }

        sc_Sleep(RING_WAIT_US);
    }

    return 0;
}

//  Returns the events, or 0 at the timeout.  A request that comes meanwhile is answered.

static uint64_t AwaitRingEvent(const RingClient *client, uint64_t timeout_us)
{
    uint64_t events = 0;

    if (!client->serves)
    {
        return (sc_EventWait(timeout_us, &events) == CHANNEL_SUCCESS) ? events : 0;
    }

    const int length = sc_ChannelReceive(client->echo, timeout_us, 0);

    if (length >= 0)
    {
        client->echo_page[CHANNEL_REPLY_OFFSET] = (uint8_t)(client->echo_page[CHANNEL_REQUEST_OFFSET] + 1);
        sc_ChannelReply(client->echo, 1, 0);
        return CHANNEL_EVENT_BIT(client->nic);
    }

    return ((length == CHANNEL_EVENT) && (sc_EventWait(EVENT_NO_WAIT, &events) == CHANNEL_SUCCESS)) ? events : 0;
}

static uint32_t RingFrameLength(uint32_t index)
{
    return 60 + (index * 13) % (PACKET_RING_MAX_FRAME - 60 + 1);
}

static void SendRingFrame(RingClient *client, uint32_t index)
{
    volatile uint8_t *slot = client->data + PACKET_RING_TX_OFFSET + (client->tx_head & (PACKET_RING_SLOTS - 1)) * PACKET_RING_SLOT_SIZE;
    volatile uint8_t *frame = slot + PACKET_RING_FRAME_OFFSET;
    const uint32_t length = RingFrameLength(index);

    *(volatile uint16_t *)slot = (uint16_t)length;

    for (uint32_t i = 0; i < length; i++)
    {
        frame[i] = (uint8_t)((index * 7) + i);
    }

    frame[12] = (uint8_t)(TEST_NIC_ETHERTYPE >> 8);
    frame[13] = (uint8_t)TEST_NIC_ETHERTYPE;

    client->tx_head++;
    __atomic_store_n(RingIndex(client, PACKET_RING_TX_HEAD_OFFSET), client->tx_head, __ATOMIC_RELEASE);
}

//  The echo is the frame with its two addresses swapped.

static int TakeRingFrame(RingClient *client, uint32_t index)
{
    const volatile uint8_t *slot = client->data + PACKET_RING_RX_OFFSET + (client->rx_tail & (PACKET_RING_SLOTS - 1)) * PACKET_RING_SLOT_SIZE;
    const volatile uint8_t *frame = slot + PACKET_RING_FRAME_OFFSET;
    const uint32_t length = RingFrameLength(index);
    int intact = (*(const volatile uint16_t *)slot == length);

    for (uint32_t i = 0; intact && (i < length); i++)
    {
        const uint32_t sent_at = (i < PACKET_RING_MAC_LENGTH) ? (i + PACKET_RING_MAC_LENGTH)
                                                             : (i < 2 * PACKET_RING_MAC_LENGTH) ? (i - PACKET_RING_MAC_LENGTH) : i;

        intact = (i == 12) || (i == 13) || (frame[i] == (uint8_t)((index * 7) + sent_at));
    }

    client->rx_tail++;
    __atomic_store_n(RingIndex(client, PACKET_RING_RX_TAIL_OFFSET), client->rx_tail, __ATOMIC_RELEASE);

    return intact;
}

//  RING_FRAMES frames out and back, started again if a new driver has to be attached to.  Returns how many checks failed.

static int EchoRound(RingClient *client)
{
    const uint64_t deadline = CounterTicks() + (RING_ROUND_SECONDS * CounterFrequency());
    uint32_t sent = 0;
    uint32_t echoed = 0;
    int missed = 0;

    while (echoed < RING_FRAMES)
    {
        if (CounterTicks() > deadline)
        {
            return Check(0, "case 26: FAIL echoes stopped arriving\n");
        }

        if (RingToken(client) != client->token)
        {
            if (!AttachRings(client))
            {
                return Check(0, "case 26: FAIL a new driver could not be attached to\n");
            }

            sent = 0;
            echoed = 0;
        }

        const uint32_t before = sent;

        while ((sent < RING_FRAMES) && (sent - echoed < RING_IN_FLIGHT))
        {
            SendRingFrame(client, sent++);
        }

        if (sent != before)
        {
            const int notified = sc_ChannelNotify(client->nic, CHANNEL_SERVER);

            if ((notified != CHANNEL_SUCCESS) && (notified != CHANNEL_NO_SERVER))
            {
                return Check(0, "case 26: FAIL the driver could not be signalled\n");
            }
        }

        //  Every time, as a driver on the same core can have a frame waiting whenever this looks.  An event it takes is for
        //      frames that the next line sees.

        if (client->serves)
        {
            (void)AwaitRingEvent(client, RING_POLL_US);
        }

        const uint32_t waiting = __atomic_load_n(RingIndex(client, PACKET_RING_RX_HEAD_OFFSET), __ATOMIC_ACQUIRE) - client->rx_tail;

        if (waiting == 0)
        {
            const uint64_t events = AwaitRingEvent(client, RING_WAIT_US);

            if ((events & ~CHANNEL_EVENT_BIT(client->nic)) != 0)
            {
                return Check(0, "case 26: FAIL an event for a channel it is no client of\n");
            }

            //  Once, the frame may have come just as the wait ended.

            missed = ((events == 0) && (__atomic_load_n(RingIndex(client, PACKET_RING_RX_HEAD_OFFSET), __ATOMIC_ACQUIRE) != client->rx_tail)) ? missed + 1 : 0;

            if (missed > 1)
            {
                return Check(0, "case 26: FAIL no event came for a frame\n");
            }

            continue;
        }

        if (RingToken(client) != client->token)
        {
            continue;
        }

        if (waiting > PACKET_RING_SLOTS)
        {
            return Check(0, "case 26: FAIL the receive ring's head was impossible\n");
        }

        for (uint32_t i = 0; i < waiting; i++)
        {
            if (!TakeRingFrame(client, echoed++))
            {
                return Check(0, "case 26: FAIL an echo was not the frame sent\n");
            }
        }
    }

    UserCounterIncrement(&hello_counter, RING_FRAMES);

    return 0;
}

//  Before it is a client of anything.

static int CheckUnconnected(void)
{
    uint64_t result = 0;
    int failures = 0;

    for (uint32_t handle = 0; handle < 32; handle++)
    {
        failures += Check(sc_ChannelMapRings(handle, &result) == CHANNEL_INVALID_HANDLE, "case 26: FAIL mapped rings without connecting\n");
        failures += Check(sc_ChannelNotify(handle, CHANNEL_SERVER) == CHANNEL_INVALID_HANDLE, "case 26: FAIL signalled a driver without connecting\n");
        failures += Check(sc_ChannelNotify(handle, ProcessId()) == CHANNEL_INVALID_HANDLE, "case 26: FAIL notified a client without serving\n");
    }

    failures += Check(sc_EventWait(EVENT_NO_WAIT, &result) == CHANNEL_TIMED_OUT, "case 26: FAIL an event before it was a client\n");
    failures += Check(sc_EventWait(20000, &result) == CHANNEL_TIMED_OUT, "case 26: FAIL a wait for events did not time out\n");
    failures += Check(sc_EventWait(EVENT_NO_WAIT, (uint64_t *)KERNEL_VA_BASE) == CHANNEL_BAD_ADDRESS,
                      "case 26: FAIL a kernel address for the events was not refused\n");

    return failures;
}

static int UseRings(unsigned long flags)
{
    static RingClient client;
    uint64_t data_size = 0;
    uint64_t data = 0;
    uint64_t again = 0;
    int32_t result = 0;
    int failures = CheckUnconnected();

    client.serves = (flags & CASE_26_SERVES) != 0;
    client.token = ProcessId() << 8;

    if (client.serves)
    {
        uint64_t page = 0;

        failures += Check(sc_ChannelOpen(CHANNEL_NAME_TEST_ECHO, &client.echo, &page, &data_size) == CHANNEL_SUCCESS,
                          "case 26: FAIL the test-echo channel did not open\n");
        client.echo_page = (volatile uint8_t *)page;
    }
    else
    {
        failures += Check(sc_ChannelConnect(CHANNEL_NAME_TEST_ECHO, &client.echo, &data_size) == CHANNEL_SUCCESS,
                          "case 26: FAIL the test-echo channel did not connect\n");
        failures += Check(sc_ChannelMapRings(client.echo, &data) == CHANNEL_NOT_PERMITTED, "case 26: FAIL mapped rings a channel doesn't have\n");
        failures += Check(sc_ChannelNotify(client.echo, CHANNEL_SERVER) == CHANNEL_NOT_PERMITTED, "case 26: FAIL signalled a driver without rings\n");
    }

    if ((failures != 0) || (sc_ChannelConnect(CHANNEL_NAME_TEST_NIC, &client.nic, &data_size) != CHANNEL_SUCCESS))
    {
        return failures + Check(0, "case 26: FAIL no test-nic channel\n");
    }

    //  Handles are this program's own: two channels are 0 and 1, whatever others have.

    failures += Check((client.nic < 2) && (client.echo < 2) && (client.nic != client.echo), "case 26: FAIL two channels are not handles 0 and 1\n");
    failures += Check(sc_ChannelMapRings(2, &data) == CHANNEL_INVALID_HANDLE, "case 26: FAIL mapped the rings of a handle it doesn't have\n");

    if (flags & CASE_26_EXPECT_DENIED)
    {
        failures += Check((sc_ChannelMapRings(client.nic, &data) == CHANNEL_NOT_PERMITTED) && (data == 0), "case 26: FAIL mapped rings without the right to\n");
        failures += Check(sc_ChannelNotify(client.nic, CHANNEL_SERVER) == CHANNEL_NOT_PERMITTED, "case 26: FAIL signalled a driver without the right to\n");
        failures += Check(sc_ServerRestart(client.nic) == CHANNEL_NOT_PERMITTED, "case 26: FAIL restarted a driver without the right to\n");
        return failures;
    }

    if (flags & CASE_26_EXPECT_BUSY)
    {
        failures += Check(sc_ChannelMapRings(client.nic, &data) == CHANNEL_BUSY, "case 26: FAIL mapped rings another client has\n");
        failures += Check((TryAttach(&client, 1, &result) == CHANNEL_SUCCESS) && (result == -1), "case 26: FAIL attached to rings another client has\n");
        return failures;
    }

    failures += Check(sc_ChannelNotify(client.nic, ProcessId()) == CHANNEL_INVALID_HANDLE, "case 26: FAIL notified a client as a client\n");
    failures += Check(sc_ChannelMapRings(client.nic, (uint64_t *)KERNEL_VA_BASE) == CHANNEL_BAD_ADDRESS,
                      "case 26: FAIL a kernel address for the rings was not refused\n");

    if ((sc_ChannelMapRings(client.nic, &data) != CHANNEL_SUCCESS) || (data < S_USER_CHANNEL_BASE) || (data + data_size > S_USER_CHANNEL_TOP))
    {
        return failures + Check(0, "case 26: FAIL the rings could not be mapped\n");
    }

    failures += Check((sc_ChannelMapRings(client.nic, &again) == CHANNEL_SUCCESS) && (again == data), "case 26: FAIL mapping again gave a different answer\n");
    client.data = (volatile uint8_t *)data;

    failures += Check((TryAttach(&client, 0, &result) == CHANNEL_SUCCESS) && (result == -1), "case 26: FAIL attached with token 0\n");

    if (!AttachRings(&client))
    {
        return failures + Check(0, "case 26: FAIL could not attach\n");
    }

    const volatile PacketRingStatus *status = (const volatile PacketRingStatus *)(client.data + PACKET_RING_STATUS_OFFSET);

    failures += Check((status->token == client.token) && (status->link_up == 1) && (status->mtu == PACKET_RING_MAX_FRAME - 14) && (status->mac[0] == 0x02),
                      "case 26: FAIL the driver's status was wrong\n");
    failures += EchoRound(&client);

    UserGaugeSet(&hello_gauge, CASE_26_REPORT + failures);

    while ((failures == 0) && (UserStatisticGet(&hello_gauge) != CASE_26_STOP))
    {
        failures += EchoRound(&client);
    }

    return failures;
}

//  Case 27.

#define CASE_27_REPORT          0x2700LL
#define CASE_27_LEAVE_OPEN      0x1             /* exits with its connections open */
#define CASE_27_UNTIL_STOPPED   0x2
#define CASE_27_STOP            3

#define NETWORK_SHARE           4               /* the connections one program may have */
#define NETWORK_WAIT_SECONDS    10
#define NETWORK_EVENT_WAIT_US   100000

static int AskService(uint32_t channel, const NetworkRequest *request, uint64_t out_length, NetworkReply *reply)
{
    ChannelClientCall call = {.request = request, .request_length = sizeof(*request), .reply = reply, .reply_capacity = sizeof(*reply),
                              .data_out = client_out, .data_out_length = out_length, .data_in = client_in, .data_in_capacity = ECHO_DATA_SIZE,
                              .timeout_microseconds = CHANNEL_HUNG_US};

    return (sc_ChannelCall(channel, &call) == CHANNEL_SUCCESS) && (call.reply_length == sizeof(*reply)) && (call.data_in_length == reply->length);
}

//  Asks until it isn't NETWORK_WOULD_BLOCK, waiting for an event each time.

static int32_t AwaitService(uint32_t channel, const NetworkRequest *request, NetworkReply *reply)
{
    const uint64_t deadline = CounterTicks() + (NETWORK_WAIT_SECONDS * CounterFrequency());

    for (;;)
    {
        uint64_t events = 0;

        if (!AskService(channel, request, 0, reply))
        {
            return NETWORK_BAD_REQUEST;
        }

        if ((reply->result != NETWORK_WOULD_BLOCK) || (CounterTicks() > deadline))
        {
            return reply->result;
        }

        sc_EventWait(NETWORK_WAIT_SECONDS * 1000000ULL, &events);
    }
}

static NetworkRequest RequestFor(uint32_t operation, uint64_t handle)
{
    const NetworkRequest request = {.operation = operation, .handle = handle};

    return request;
}

//  64 KB out and back, or as much as goes until the gauge is CASE_27_STOP.

static int StreamEchoes(uint32_t channel, uint64_t connection, int until_stopped)
{
    uint64_t deadline = CounterTicks() + (NETWORK_WAIT_SECONDS * CounterFrequency());
    uint64_t total = until_stopped ? UINT64_MAX : ECHO_DATA_SIZE;
    NetworkRequest request;
    NetworkReply reply;
    uint64_t sent = 0;
    uint64_t received = 0;

    while (CounterTicks() <= deadline)
    {
        uint64_t events = 0;
        int blocked = 1;

        if (sent < total)
        {
            const uint64_t length = (total - sent < 10000) ? total - sent : 10000;

            for (uint64_t i = 0; i < length; i++)
            {
                client_out[i] = (uint8_t)(((sent + i) * 13) + ((sent + i) >> 8));
            }

            request = RequestFor(NETWORK_SEND, connection);

            if (!AskService(channel, &request, length, &reply) || ((reply.result != NETWORK_SUCCESS) && (reply.result != NETWORK_WOULD_BLOCK)))
            {
                return 0;
            }

            blocked = (reply.size == 0);
            sent += reply.size;

            if (until_stopped && (UserStatisticGet(&hello_gauge) == CASE_27_STOP))
            {
                total = sent;
            }

            if (sent == total)
            {
                request = RequestFor(NETWORK_SHUTDOWN, connection);

                if (!AskService(channel, &request, 0, &reply) || (reply.result != NETWORK_SUCCESS))
                {
                    return 0;
                }
            }
        }

        request = RequestFor(NETWORK_RECEIVE, connection);
        request.length = ECHO_DATA_SIZE;

        if (!AskService(channel, &request, 0, &reply))
        {
            return 0;
        }

        if (reply.result == NETWORK_ENDED)
        {
            return received == total;
        }

        if (reply.result == NETWORK_SUCCESS)
        {
            for (uint64_t i = 0; i < reply.length; i++)
            {
                if (client_in[i] != (uint8_t)(((received + i) * 13) + ((received + i) >> 8)))
                {
                    return 0;
                }
            }

            received += reply.length;
            deadline = CounterTicks() + (NETWORK_WAIT_SECONDS * CounterFrequency());
        }
        else if (reply.result != NETWORK_WOULD_BLOCK)
        {
            return 0;
        }
        else if (blocked)
        {
            sc_EventWait(NETWORK_EVENT_WAIT_US, &events);
        }
    }

    return 0;
}

static int UseNetwork(unsigned long flags)
{
    uint64_t connections[NETWORK_SHARE + 1];
    uint32_t channel = 0;
    uint64_t data_size = 0;
    NetworkRequest request = RequestFor(NETWORK_CONFIGURE, 0);
    NetworkReply reply;
    int failures = 0;
    int opened = 0;

    if ((sc_ChannelConnect(CHANNEL_NAME_NETWORK, &channel, &data_size) != CHANNEL_SUCCESS) || (data_size != NETWORK_DATA_SIZE))
    {
        return Check(0, "case 27: FAIL the network channel did not connect\n");
    }

    request.interface = 1;
    failures += Check(AskService(channel, &request, sizeof(NetworkConfiguration), &reply) && (reply.result == NETWORK_NOT_PERMITTED),
                      "case 27: FAIL a program could configure the network\n");

    request = RequestFor(NETWORK_CONNECT, 0);
    request.address.family = NETWORK_IPV4;
    request.address.port = TEST_NIC_TCP_ECHO_PORT;

    for (uint32_t i = 0; i < 4; i++)
    {
        request.address.bytes[i] = (uint8_t)(TEST_NIC_PEER_ADDRESS >> (24 - (8 * i)));
    }

    while ((opened <= NETWORK_SHARE) && AskService(channel, &request, 0, &reply) && (reply.result == NETWORK_SUCCESS))
    {
        connections[opened++] = reply.handle;
    }

    failures += Check((opened == NETWORK_SHARE) && (reply.result == NETWORK_NO_ROOM), "case 27: FAIL it got more connections than its share, or fewer\n");

    for (int i = 0; i < opened; i++)
    {
        request = RequestFor(NETWORK_STATE, connections[i]);
        failures += Check(AwaitService(channel, &request, &reply) == NETWORK_SUCCESS, "case 27: FAIL a connection was not made\n");
    }

    if ((flags & CASE_27_LEAVE_OPEN) || (opened == 0))
    {
        return failures;
    }

    if (flags & CASE_27_UNTIL_STOPPED)
    {
        UserGaugeSet(&hello_gauge, CASE_27_REPORT + failures);
        failures += Check(StreamEchoes(channel, connections[0], 1), "case 27: FAIL a stream's echo was wrong, or stopped, before the kernel stopped it\n");
    }

    failures += Check(StreamEchoes(channel, connections[opened - 1], 0), "case 27: FAIL the stream's echo was wrong, or stopped\n");

    request = RequestFor(NETWORK_EVENTS, 0);
    failures += Check(AskService(channel, &request, 0, &reply) && (reply.result == NETWORK_SUCCESS) && ((reply.length % sizeof(NetworkEvent)) == 0),
                      "case 27: FAIL no list of events\n");

    for (int i = 0; i < opened; i++)
    {
        request = RequestFor(NETWORK_CLOSE, connections[i]);
        failures += Check(AskService(channel, &request, 0, &reply) && (reply.result == NETWORK_SUCCESS), "case 27: FAIL a connection was not closed\n");
    }

    return failures;
}

//  Case 32.

#define CASE_32_REPORT          0x3200LL
#define CASE_32_EXPECT_REFUSED  3               /* the gauge, as the kernel sets it */
#define CASE_32_EXPECT_ALLOWED  4
#define CASE_32_STOP            5
#define CASE_32_WAIT_SECONDS    60

static int AskForScopes(uint32_t channel, uint8_t *reply, uint64_t *length)
{
    const uint8_t question[1] = {ECHO_OP_SCOPES};
    ChannelClientCall call = {.request = question, .request_length = sizeof(question), .reply = reply, .reply_capacity = 8,
                              .data_in = client_in, .data_in_capacity = ECHO_DATA_SIZE, .timeout_microseconds = CLIENT_TIMEOUT_US};

    const int result = sc_ChannelCall(channel, &call);

    *length = call.data_in_length;

    return result;
}

//  A line of this program's record as its server should have it, without the kernel's own attribute.  Returns its length.

static uint32_t PutLine(uint8_t *to, const char *text)
{
    ProgramRecordEntry entry = {.type_ = PROGRAM_ENTRY_CHANNEL, .name_ = CHANNEL_NAME_TEST_ECHO};
    ProgramRecordAttribute attribute = {.name_ = TEST_ECHO_SCOPE, .value_type_ = PROGRAM_VALUE_TEXT};
    uint32_t text_length = 0;

    while (text[text_length] != 0)
    {
        text_length++;
    }

    attribute.value_length_ = (uint16_t)text_length;
    entry.length_ = (uint16_t)(sizeof(entry) + sizeof(attribute) + text_length);

    for (uint32_t i = 0; i < entry.length_; i++)
    {
        to[i] = (i < sizeof(entry))                       ? ((const uint8_t *)&entry)[i]
                : (i < sizeof(entry) + sizeof(attribute)) ? ((const uint8_t *)&attribute)[i - sizeof(entry)]
                                                          : (uint8_t)text[i - sizeof(entry) - sizeof(attribute)];
    }

    return entry.length_;
}

static int ScopesArrive(uint32_t channel)
{
    uint8_t reply[8] = {0};
    uint64_t length = 0;
    uint32_t expected = PutLine(client_out, "first");

    expected += PutLine(client_out + expected, "second");

    if ((AskForScopes(channel, reply, &length) != CHANNEL_SUCCESS) || ((int)GetWord(reply) != CHANNEL_SUCCESS) || (length != expected) || (GetWord(reply + 4) != expected))
    {
        return 0;
    }

    for (uint32_t i = 0; i < expected; i++)
    {
        if (client_in[i] != client_out[i])
        {
            return 0;
        }
    }

    return 1;
}

static int UseScopes(void)
{
    uint32_t channel = 0;
    uint64_t data_size = 0;
    uint8_t reply[8];
    uint64_t length;
    int failures = 0;

    if (sc_ChannelConnect(CHANNEL_NAME_TEST_ECHO, &channel, &data_size) != CHANNEL_SUCCESS)
    {
        return Check(0, "case 32: FAIL the test-echo channel did not connect\n");
    }

    failures += Check(ScopesArrive(channel), "case 32: FAIL its driver was not given its scopes\n");

    for (;;)
    {
        const uint64_t deadline = CounterTicks() + (CASE_32_WAIT_SECONDS * CounterFrequency());

        UserGaugeSet(&hello_gauge, CASE_32_REPORT + failures);

        while ((UserStatisticGet(&hello_gauge) >= CASE_32_REPORT) && (CounterTicks() <= deadline))
        {
            sc_Sleep(1000);
        }

        switch (UserStatisticGet(&hello_gauge))
        {
            case CASE_32_EXPECT_REFUSED:
                failures += Check(AskForScopes(channel, reply, &length) == CHANNEL_NOT_PERMITTED, "case 32: FAIL called a driver that doesn't know its attribute\n");
                break;

            case CASE_32_EXPECT_ALLOWED:
                failures += Check(ScopesArrive(channel), "case 32: FAIL its driver was not given its scopes after a swap\n");
                break;

            case CASE_32_STOP:
                return failures;

            default:
                return failures + Check(0, "case 32: FAIL the kernel said nothing for a minute\n");
        }
    }
}

//  Case 33.

#define CASE_33_REPORT          0x3300LL

typedef struct FileStep
{
    uint32_t operation;
    const char *path;
    const char *new_name;
    uint32_t flags;
    int32_t expected;
    const char *failure;
} FileStep;

static uint64_t last_opened;

static int32_t AskForFile(uint32_t channel, const FileStep *step, uint64_t handle)
{
    static FilesystemRequest request;
    FilesystemReply reply = {.result = FILESYSTEM_BAD_REQUEST};
    uint32_t length = 0;

    request = (FilesystemRequest){.operation = step->operation, .volume = FILESYSTEM_BOOT_VOLUME, .handle = handle, .flags = step->flags};

    for (const char *from = step->path; (from != 0) && (*from != 0); from++)
    {
        request.path[length++] = *from;
        request.path_length++;
    }

    for (const char *from = step->new_name; (from != 0) && (*from != 0); from++)
    {
        request.path[length++] = *from;
        request.new_name_length++;
    }

    ChannelClientCall call = {.request = &request, .request_length = sizeof(request), .reply = &reply, .reply_capacity = sizeof(reply),
                              .data_in = client_in, .data_in_capacity = ECHO_DATA_SIZE, .timeout_microseconds = CHANNEL_HUNG_US};

    if (sc_ChannelCall(channel, &call) != CHANNEL_SUCCESS)
    {
        return FILESYSTEM_BAD_REQUEST;
    }

    last_opened = reply.handle;

    return reply.result;
}

static const FileStep folder_steps[] = {
    {FILESYSTEM_OPEN, "/tests/read-only/a-file.txt", 0, 0, FILESYSTEM_SUCCESS, "case 33: FAIL a file in its folder did not open\n"},
    {FILESYSTEM_OPEN, "/TESTS/Read-Only/A-FILE.TXT", 0, 0, FILESYSTEM_SUCCESS, "case 33: FAIL its folder by another case did not open\n"},
    {FILESYSTEM_LIST, "/tests/read-only", 0, 0, FILESYSTEM_SUCCESS, "case 33: FAIL its folder was not listed\n"},
    {FILESYSTEM_OPEN, "/tests/read-only/a-file.txt", 0, FILESYSTEM_OPEN_WRITE, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL opened for writing what it may only read\n"},
    {FILESYSTEM_CREATE_DIRECTORY, "/tests/read-only/new", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL changed a folder it may only read\n"},
    {FILESYSTEM_DELETE_FILE, "/tests/read-only/a-file.txt", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL deleted what it may only read\n"},

    {FILESYSTEM_OPEN, "/tests/not-for-programs/a-file.txt", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL opened a file outside its folders\n"},
    {FILESYSTEM_OPEN, "/TESTS/NOT-FOR-PROGRAMS/A-FILE.TXT", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL opened a file outside by another case\n"},
    {FILESYSTEM_OPEN, "/tests/NOT-FO~1/a-file.txt", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL opened a file outside by a short name\n"},
    {FILESYSTEM_OPEN, "/tests/read-only/../not-for-programs/a-file.txt", 0, 0, FILESYSTEM_BAD_PATH, "case 33: FAIL left its folder by '..'\n"},
    {FILESYSTEM_LIST, "/tests/read-only/..", 0, 0, FILESYSTEM_BAD_PATH, "case 33: FAIL listed its folder's parent by '..'\n"},
    {FILESYSTEM_OPEN, "/tests/no-such-folder/a-file.txt", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL learned that a folder outside doesn't exist\n"},
    {FILESYSTEM_OPEN, "/tests/no-such-file.txt", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL learned that a file outside doesn't exist\n"},
    {FILESYSTEM_LIST, "/tests", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL listed its folders' parent\n"},
    {FILESYSTEM_LIST, "/", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL listed the root\n"},
    {FILESYSTEM_OPEN, "/kernel8.img", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL opened the kernel\n"},

    {FILESYSTEM_OPEN, "/tests/scoped-files/new.txt", 0, FILESYSTEM_OPEN_WRITE | FILESYSTEM_OPEN_CREATE, FILESYSTEM_SUCCESS, "case 33: FAIL did not create a file where it may write\n"},
    {FILESYSTEM_RENAME_FILE, "/tests/scoped-files/new.txt", "newer.txt", 0, FILESYSTEM_SUCCESS, "case 33: FAIL did not rename its file\n"},
    {FILESYSTEM_DELETE_FILE, "/tests/scoped-files/newer.txt", 0, 0, FILESYSTEM_SUCCESS, "case 33: FAIL did not delete its file\n"},
    {FILESYSTEM_CREATE_DIRECTORY, "/tests/scoped-files/folder", 0, 0, FILESYSTEM_SUCCESS, "case 33: FAIL did not create a folder where it may write\n"},
    {FILESYSTEM_DELETE_DIRECTORY, "/tests/scoped-files/folder", 0, 0, FILESYSTEM_SUCCESS, "case 33: FAIL did not delete its folder\n"},
    {FILESYSTEM_RENAME_DIRECTORY, "/tests/scoped-files", "mine", 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL renamed the folder its rights are for\n"},
    {FILESYSTEM_CREATE_DIRECTORY, "/tests/folder", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL created a folder outside its own\n"},
};

static const FileStep root_steps[] = {
    {FILESYSTEM_OPEN, "/tests/not-for-programs/a-file.txt", 0, FILESYSTEM_OPEN_WRITE, FILESYSTEM_SUCCESS, "case 33: FAIL a file did not open with rights to the root\n"},
    {FILESYSTEM_LIST, "/", 0, 0, FILESYSTEM_SUCCESS, "case 33: FAIL the root was not listed\n"},
    {FILESYSTEM_OPEN, "/kernel8.img", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL opened the kernel without the right to the system's files\n"},
    {FILESYSTEM_OPEN, "/KERNEL8.IMG", 0, FILESYSTEM_OPEN_WRITE, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL opened the kernel by another case\n"},
    {FILESYSTEM_OPEN, "/BOOT_B~1.BIN", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL opened the boot bundle by a short name\n"},
    {FILESYSTEM_OPEN, "/new.txt", 0, FILESYSTEM_OPEN_WRITE | FILESYSTEM_OPEN_CREATE, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL created a file where the board boots from\n"},
    {FILESYSTEM_CREATE_DIRECTORY, "/overlays", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL created a folder where the board boots from\n"},
    {FILESYSTEM_RENAME_DIRECTORY, "/drivers", "mine", 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL renamed the drivers' folder\n"},
    {FILESYSTEM_OPEN, "/drivers/usb.drv", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL opened a driver's file\n"},
    {FILESYSTEM_OPEN, "/DRIVERS/USB.DRV", 0, FILESYSTEM_OPEN_WRITE, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL opened a driver's file by another case\n"},
    {FILESYSTEM_OPEN, "/services/network.svc", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL opened a service's file\n"},
    {FILESYSTEM_LIST, "/drivers", 0, 0, FILESYSTEM_NOT_PERMITTED, "case 33: FAIL listed the drivers\n"},
};

static int UseFiles(unsigned long root)
{
    static const FileStep close = {.operation = FILESYSTEM_CLOSE};

    const FileStep *const steps = root ? root_steps : folder_steps;
    const uint32_t count = root ? sizeof(root_steps) / sizeof(root_steps[0]) : sizeof(folder_steps) / sizeof(folder_steps[0]);
    uint32_t channel = 0;
    uint64_t data_size = 0;
    int failures = 0;

    if (sc_ChannelConnect(CHANNEL_NAME_FILESYSTEM, &channel, &data_size) != CHANNEL_SUCCESS)
    {
        return Check(0, "case 33: FAIL the filesystem channel did not connect\n");
    }

    for (uint32_t i = 0; i < count; i++)
    {
        const int32_t result = AskForFile(channel, &steps[i], 0);

        failures += Check(result == steps[i].expected, steps[i].failure);

        if ((steps[i].operation == FILESYSTEM_OPEN) && (result == FILESYSTEM_SUCCESS))
        {
            failures += Check(AskForFile(channel, &close, last_opened) == FILESYSTEM_SUCCESS, "case 33: FAIL a file was not closed\n");
        }
    }

    if (!root)
    {
        //  Two files at most on the line of the folder it may read, and no limit on the other's.

        const FileStep *const first = &folder_steps[0];
        const FileStep other = {.operation = FILESYSTEM_OPEN, .path = "/tests/scoped-files/a-file.txt"};

        failures += Check((AskForFile(channel, first, 0) == FILESYSTEM_SUCCESS) && (AskForFile(channel, first, 0) == FILESYSTEM_SUCCESS) &&
                              (AskForFile(channel, first, 0) == FILESYSTEM_TOO_MANY_FILES),
                          "case 33: FAIL it got more open files than it may have, or fewer\n");
        failures += Check(AskForFile(channel, &other, 0) == FILESYSTEM_SUCCESS, "case 33: FAIL the limit of one folder held for another\n");
    }

    return failures;
}

//  Case 34.

#define CASE_34_REPORT          0x3400LL
#define CASE_34_PORT            7001            /* in the program's record */

static int UseOnePort(void)
{
    static const struct
    {
        uint32_t operation;
        uint32_t port;
    } refused[] = {{NETWORK_LISTEN, CASE_34_PORT + 1}, {NETWORK_LISTEN, 0}, {NETWORK_CONNECT, CASE_34_PORT}, {NETWORK_OPEN_UDP, CASE_34_PORT},
                   {NETWORK_LOOKUP, 0}, {NETWORK_PING, 0}, {NETWORK_CONFIGURE, 0}, {NETWORK_TRACE, 0}, {NETWORK_TRACED, 0}};

    uint32_t channel = 0;
    uint64_t data_size = 0;
    NetworkRequest request;
    NetworkReply reply;
    int failures = 0;

    if (sc_ChannelConnect(CHANNEL_NAME_NETWORK, &channel, &data_size) != CHANNEL_SUCCESS)
    {
        return Check(0, "case 34: FAIL the network channel did not connect\n");
    }

    for (uint32_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++)
    {
        request = RequestFor(refused[i].operation, 0);
        request.address.family = NETWORK_IPV4;
        request.address.port = refused[i].port;

        failures += Check(AskService(channel, &request, 0, &reply) && (reply.result == NETWORK_NOT_PERMITTED), "case 34: FAIL the service did what its record doesn't allow\n");
    }

    request = RequestFor(NETWORK_COUNTERS, 0);
    failures += Check(AskService(channel, &request, 0, &reply) && (reply.result == NETWORK_SUCCESS), "case 34: FAIL the status was refused\n");

    request = RequestFor(NETWORK_LISTEN, 0);
    request.address.port = CASE_34_PORT;
    failures += Check(AskService(channel, &request, 0, &reply) && (reply.result == NETWORK_SUCCESS), "case 34: FAIL its own port was refused\n");

    request = RequestFor(NETWORK_ACCEPT, reply.handle);
    failures += Check(AskService(channel, &request, 0, &reply) && (reply.result == NETWORK_WOULD_BLOCK), "case 34: FAIL it could not accept on its own port\n");

    return failures;
}

//  1MB of stack, touched one page at a time from the top down: 256 demand faults.

static __attribute__((noinline)) int TouchDeepStack(void)
{
    volatile unsigned char frame[1024 * 1024];

    for (unsigned long i = 0; i < 256; i++)
    {
        frame[sizeof(frame) - 1 - (i * 4096)] = (unsigned char)i;
    }

    for (unsigned long i = 0; i < 256; i++)
    {
        if (frame[sizeof(frame) - 1 - (i * 4096)] != (unsigned char)i)
        {
            return 0;
        }
    }

    return 1;
}


//  Case 20: the FP/SIMD registers, as a task holds them.

#define CASE_20_REPORT          0x2000LL
#define CASE_20_MAX_FAILURES    0xFF
#define CASE_20_RUN_SECONDS     2

typedef struct __attribute__((aligned(16))) FPImage
{
    uint64_t vectors[64];
    uint64_t fpcr;
    uint64_t fpsr;
} FPImage;

static FPImage fp_expected;
static FPImage fp_seen;

static void ReadFPRegisters(FPImage *image)
{
    __asm__ volatile("stp q0, q1, [%0, #0]\n"
                     "stp q2, q3, [%0, #32]\n"
                     "stp q4, q5, [%0, #64]\n"
                     "stp q6, q7, [%0, #96]\n"
                     "stp q8, q9, [%0, #128]\n"
                     "stp q10, q11, [%0, #160]\n"
                     "stp q12, q13, [%0, #192]\n"
                     "stp q14, q15, [%0, #224]\n"
                     "stp q16, q17, [%0, #256]\n"
                     "stp q18, q19, [%0, #288]\n"
                     "stp q20, q21, [%0, #320]\n"
                     "stp q22, q23, [%0, #352]\n"
                     "stp q24, q25, [%0, #384]\n"
                     "stp q26, q27, [%0, #416]\n"
                     "stp q28, q29, [%0, #448]\n"
                     "stp q30, q31, [%0, #480]\n"
                     "mrs x9, fpcr\n"
                     "mrs x10, fpsr\n"
                     "add x11, %0, #512\n"
                     "stp x9, x10, [x11]\n"
                     : : "r"(image) : "x9", "x10", "x11", "memory");
}

//  Assembly at file scope: a compiled function would restore d8-d15 on its way out, undoing what this writes.

void WriteFPRegisters(const FPImage *image);

__asm__(".pushsection .text\n"
        ".type WriteFPRegisters, %function\n"
        "WriteFPRegisters:\n"
        "    add x11, x0, #512\n"
        "    ldp x9, x10, [x11]\n"
        "    msr fpcr, x9\n"
        "    msr fpsr, x10\n"
        "    ldp q0, q1, [x0, #0]\n"
        "    ldp q2, q3, [x0, #32]\n"
        "    ldp q4, q5, [x0, #64]\n"
        "    ldp q6, q7, [x0, #96]\n"
        "    ldp q8, q9, [x0, #128]\n"
        "    ldp q10, q11, [x0, #160]\n"
        "    ldp q12, q13, [x0, #192]\n"
        "    ldp q14, q15, [x0, #224]\n"
        "    ldp q16, q17, [x0, #256]\n"
        "    ldp q18, q19, [x0, #288]\n"
        "    ldp q20, q21, [x0, #320]\n"
        "    ldp q22, q23, [x0, #352]\n"
        "    ldp q24, q25, [x0, #384]\n"
        "    ldp q26, q27, [x0, #416]\n"
        "    ldp q28, q29, [x0, #448]\n"
        "    ldp q30, q31, [x0, #480]\n"
        "    ret\n"
        ".size WriteFPRegisters, . - WriteFPRegisters\n"
        ".popsection\n");

static int SameFPImage(const FPImage *a, const FPImage *b)
{
    for (uint32_t i = 0; i < 64; i++)
    {
        if (a->vectors[i] != b->vectors[i])
        {
            return 0;
        }
    }

    return (a->fpcr == b->fpcr) && (a->fpsr == b->fpsr);
}

//  A new task's registers are all zero, whatever ran on this core before.  Then its own values must survive every
//      switch, interrupt and syscall for CASE_20_RUN_SECONDS.  Returns how many checks failed.

static long long TestFPRegisters(uint64_t seed)
{
    long long failures = 0;

    ReadFPRegisters(&fp_seen);

    for (uint32_t i = 0; i < 64; i++)
    {
        fp_expected.vectors[i] = 0;
    }

    fp_expected.fpcr = 0;
    fp_expected.fpsr = 0;

    if (!SameFPImage(&fp_expected, &fp_seen))
    {
        sc_Write("case 20: FAIL a new task's FP/SIMD registers weren't zero\n");
        failures++;
    }

    for (uint32_t i = 0; i < 64; i++)
    {
        fp_expected.vectors[i] = (seed * ((2ULL * i) + 1)) ^ (0x9E3779B97F4A7C15ULL << (i % 8));
    }

    fp_expected.fpcr = (seed & 3) << 22;
    fp_expected.fpsr = (seed & 0x1F) | (1ULL << 27);

    WriteFPRegisters(&fp_expected);

    const uint64_t end = CounterTicks() + (CASE_20_RUN_SECONDS * CounterFrequency());
    uint32_t round = 0;

    while (CounterTicks() < end)
    {
        for (volatile uint32_t spin = 0; spin < 2000; spin++)
        {
        }

        if ((round & 0x3F) == 0)
        {
            sc_Sleep(500);
        }
        else
        {
            sc_Yield();
        }

        round++;

        ReadFPRegisters(&fp_seen);

        if (!SameFPImage(&fp_expected, &fp_seen))
        {
            if (failures == 0)
            {
                sc_Write("case 20: FAIL the task's FP/SIMD registers changed\n");
            }

            failures++;
            WriteFPRegisters(&fp_expected);
        }
    }

    return (failures < CASE_20_MAX_FAILURES) ? failures : CASE_20_MAX_FAILURES;
}

static long SystemCall(uint64_t number)
{
    register uint64_t x0 __asm__("x0") = 0;
    register uint64_t x1 __asm__("x1") = 0;
    register uint64_t x2 __asm__("x2") = 0;
    register uint64_t x3 __asm__("x3") = 0;
    register uint64_t x8 __asm__("x8") = number;

    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x8) : "memory", "cc");

    return (long)x0;
}

static void TestUnsignedProgram(void)
{
    int failures = 0;

    for (uint64_t number = 0; number < NUMBER_OF_SYSTEM_CALLS; number++)
    {
        switch (number)
        {
            case SYS_WRITE_NUMBER:
            case SYS_MALLOC_NUMBER:
            case SYS_EXIT_NUMBER:
            case SYS_YIELD_NUMBER:
            case SYS_SLEEP_NUMBER:
            case SYS_FIND_STATISTIC_NUMBER:
            case SYS_READ_STATISTIC_NUMBER:
                break;

            default:
                failures += Check(SystemCall(number) == SYS_NOT_PERMITTED, "case 30: FAIL a system call was not refused\n");
                break;
        }
    }

    failures += Check((long)sc_Malloc(S_USER_UNSIGNED_HEAP_SIZE + 1) == -1, "case 30: FAIL got more heap than it may have\n");
    failures += Check(sc_Malloc(S_USER_UNSIGNED_HEAP_SIZE) == S_USER_HEAP_BASE, "case 30: FAIL did not get the heap it may have\n");
    failures += Check((long)sc_Malloc(1) == -1, "case 30: FAIL got more heap than is left\n");

    sc_Write("case 30: \033[2J" "control\b\007 characters\302\233 dropped\r\n");
    sc_Write((failures == 0) ? "case 30: only the safe calls OK\n" : "case 30: unsigned program WRONG\n");
}

//  payload: the board type to expect.

static int TestStartInformation(const StartInformation *start, uint32_t board_type)
{
    uint64_t first = 0;
    uint8_t all = 0;
    int failures = 0;

    for (int i = 0; i < START_RANDOM_SIZE; i++)
    {
        all |= start->random_[i];
        first = (i < 8) ? ((first << 8) | start->random_[i]) : first;
    }

    failures += Check((uint64_t)start == S_USER_START_BASE, "case 24: FAIL the page is elsewhere\n");
    failures += Check(start->size_ == sizeof(StartInformation), "case 24: FAIL wrong size\n");
    failures += Check(start->abi_version_ == USER_ABI_VERSION, "case 24: FAIL wrong ABI version\n");
    failures += Check(start->board_type_ == board_type, "case 24: FAIL wrong board type\n");
    failures += Check(all != 0, "case 24: FAIL no random numbers\n");
    failures += Check(start->heap_limit_ == S_USER_UNSIGNED_HEAP_SIZE, "case 24: FAIL wrong heap limit\n");
    failures += Check(start->stack_limit_ == S_USER_UNSIGNED_STACK_SIZE, "case 24: FAIL wrong stack limit\n");

    //  The kernel fills in no more than it says, and leaves nothing of what the page held before.

    const uint8_t *page = (const uint8_t *)start;
    uint8_t rest = 0;

    for (uint32_t i = start->size_; i < 4096; i++)
    {
        rest |= page[i];
    }

    failures += Check(rest == 0, "case 24: FAIL the rest of the page isn't zero\n");

    UserGaugeSet(&hello_public, (long long)first);

    return failures;
}

int main(const StartInformation *start)
{
    const unsigned long test_case = start->argument_ & 0xFF;
    const unsigned long payload = start->argument_ >> 8;

    switch (test_case)
    {
        case 0:
            sc_Write("hello from EL0\n");
            break;

        case 1:
        {
            //  TCR_EL1.EPD1 is 0, so the walk really happens and finds a descriptor -- but
            //      its S2AP is EL1_READ_WRITE, so EL0 takes a permission fault.

            sc_Write("case 1: reading the kernel linear map\n");
            volatile uint64_t *kernel = (volatile uint64_t *)KERNEL_VA_BASE;
            uint64_t value = *kernel;
            (void)value;
            sc_Write("case 1: NOT KILLED\n");
            break;
        }

        case 2:
        {
            sc_Write("case 1b: reading 0x80000\n");
            volatile uint64_t *kernel_image = (volatile uint64_t *)0x80000UL;
            uint64_t value = *kernel_image;
            (void)value;
            sc_Write("case 1b: NOT KILLED\n");
            break;
        }

        case 3:
        {
            sc_Write("case 2: writing to user text\n");
            volatile uint32_t *text = (volatile uint32_t *)S_USER_IMAGE_BASE;
            *text = 0;
            sc_Write("case 2: NOT KILLED\n");
            break;
        }

        case 4:
        {
            //  Copy a `ret` onto the stack and branch to it.  The stack is mapped UXN, so
            //      the fetch faults.

            sc_Write("case 3: executing from the stack\n");
            volatile uint32_t code[2];
            code[0] = 0xD65F03C0;                   //  ret
            code[1] = 0xD65F03C0;
            void (*fn)(void) = (void (*)(void))(void *)code;
            fn();
            sc_Write("case 3: NOT KILLED\n");
            break;
        }

        case 5:
        {
            //  Two tasks run this concurrently with different payloads.  Both must print
            //      "isolated": the heap page each one gets must be its own.  This is what
            //      proves the spaces are DISTINCT rather than merely permission-protected.

            unsigned long address = sc_Malloc(4096);

            if (address == (unsigned long)-1)
            {
                sc_Write("case 4: MALLOC FAILED\n");
                break;
            }

            volatile uint64_t *page = (volatile uint64_t *)address;

            *page = payload;
            sc_Yield();

            sc_Write(*page == payload ? "case 4: isolated\n" : "case 4: ALIASED\n");
            break;
        }

        case 6:
        {
            //  Issue an out-of-range syscall number.  EL0_SyscallIndexOutOfRange routes
            //      this to HandleUserTaskFault, so the task must die here.

            sc_Write("case 5: invalid syscall (w8=99)\n");
            __asm__ volatile("mov w8, #99\n\t"
                         "svc #0"
                         :
                         :
                         : "x8", "memory");
            sc_Write("case 5: NOT KILLED\n");
            break;
        }

        case 7:
        {
            //  Demand paging at scale.  Allocate 64 heap pages and touch each one for the
            //      first time (a translation fault), then read it back.  If any page-in failed
            //      the store would fault fatally and the OK line would never print.

            sc_Write("case 7: demand paging\n");

            int ok = 1;

            for (unsigned long i = 0; i < 64; i++)
            {
                unsigned long p = sc_Malloc(4096);

                if (p == (unsigned long)-1)
                {
                    ok = 0;
                    break;
                }

                volatile uint64_t *q = (volatile uint64_t *)p;

                if (*q != 0)                        //  first touch is a READ: must be a zeroed frame
                {
                    ok = 0;
                    break;
                }

                *q = 0x1000UL + i;

                if (*q != (0x1000UL + i))
                {
                    ok = 0;
                    break;
                }
            }

            sc_Write(ok ? "case 7: demand paging OK\n" : "case 7: demand paging FAILED\n");
            break;
        }

        case 8:
        {
            //  One page past the heap break is a wild pointer, not a page-in.

            sc_Write("case 8: writing above the heap break\n");
            unsigned long p = sc_Malloc(4096);

            if (p == (unsigned long)-1)
            {
                sc_Write("case 8: MALLOC FAILED\n");    //  otherwise *(-1) would "pass" by dying
                break;
            }

            *(volatile uint64_t *)p = 1;            //  inside the break: faults in, survives
            *(volatile uint64_t *)(p + 4096) = 1;   //  at the break: must be killed
            sc_Write("case 8: NOT KILLED\n");
            break;
        }

        case 9:
        {
            sc_Write("case 9: writing into the guard gap\n");
            *(volatile uint64_t *)S_USER_GUARD_BOTTOM = 1;
            sc_Write("case 9: NOT KILLED\n");
            break;
        }

        case 10:
        {
            sc_Write(TouchDeepStack() ? "case 10: deep stack OK\n" : "case 10: deep stack FAILED\n");
            break;
        }

        case 11:
        {
            //  The KERNEL is the first to touch a page.  The message sits at the very end of
            //      page one and its terminator is the first byte of page two, which nothing has
            //      touched.  sc_Write's string copy must fault page two in (zero-filled) to
            //      find the '\0'; otherwise the copy fails and the line silently never prints.

            static const char message[] = "case 11: kernel first touch OK\n";
            const unsigned long length = sizeof(message) - 1;

            unsigned long p = sc_Malloc(8192);

            if (p == (unsigned long)-1)
            {
                sc_Write("case 11: MALLOC FAILED\n");
                break;
            }

            char *s = (char *)(p + 4096 - length);

            for (unsigned long i = 0; i < length; i++)
            {
                s[i] = message[i];
            }

            sc_Write(s);
            break;
        }

        case 12:
        {
            //  The kernel test reads these through its own mapping of the same page, then zeroes
            //      the gauge to say it has seen them -- which this process must see too.

            UserGaugeSet(&hello_gauge, (int64_t)payload);

            for (uint32_t i = 0; i < 1000; i++)
            {
                UserCounterIncrement(&hello_counter, 1);
            }

            UserTimestampStamp(&hello_stamp);
            UserGaugeSet(&hello_public, HELLO_PUBLIC_VALUE);

            sc_Write("case 12: statistics set\n");

            const uint64_t deadline = CounterTicks() + (10 * CounterFrequency());

            while (UserStatisticGet(&hello_gauge) == (int64_t)payload)
            {
                if (CounterTicks() > deadline)
                {
                    sc_Write("case 12: TIMED OUT waiting for the kernel\n");
                    return 0;
                }

                sc_Yield();
            }

            sc_Write("case 12: kernel write seen\n");
            break;
        }

        case 13:
        {
            //  payload is the process id of a case 12 process that is still running: it has the same four
            //      statistics as this one, and its public one holds HELLO_PUBLIC_VALUE.

            const uint32_t self = ProcessId();
            const uint32_t other = (uint32_t)payload;

            UserStatisticRecord record;

            //  Its own private statistic: found by name, then read again by its fixed id.

            UserGaugeSet(&hello_gauge, CASE_13_OWN_VALUE);

            if ((sc_FindStatistic(USER_STATISTIC_SELF, "hello", "gauge", &record) != USER_STATISTIC_SUCCESS) ||
                (record.process_id_ != self) || (record.id_ != HELLO_GAUGE_ID) || (record.value_ != CASE_13_OWN_VALUE) ||
                (record.kind_ != USER_STATISTIC_GAUGE) || (record.flags_ != USER_STATISTIC_PRIVATE) ||
                !SameString(record.name_, "gauge"))
            {
                sc_Write("case 13: FAIL own statistic not found by name\n");
                return 0;
            }

            UserGaugeSet(&hello_gauge, CASE_13_OWN_VALUE + 1);

            if ((sc_ReadStatistic(USER_STATISTIC_SELF, HELLO_GAUGE_ID, &record) != USER_STATISTIC_SUCCESS) ||
                (record.process_id_ != self) || (record.id_ != HELLO_GAUGE_ID) || (record.value_ != CASE_13_OWN_VALUE + 1) ||
                (sc_ReadStatistic(self, HELLO_GAUGE_ID, &record) != USER_STATISTIC_SUCCESS) ||
                (sc_ReadStatistic(USER_STATISTIC_SELF, HELLO_PUBLIC_ID + 1, &record) != USER_STATISTIC_NOT_FOUND))
            {
                sc_Write("case 13: FAIL own statistic not read by id\n");
                return 0;
            }

            sc_Write("case 13: own statistic readable\n");

            //  Which other processes there are is not for an unsigned program to know.

            uint32_t process = 0;

            if ((sc_FindProcess(HELLO_BINARY_PATH, 0, &process) != SYS_NOT_PERMITTED) || (process != 0))
            {
                sc_Write("case 13: FAIL another process was found\n");
                return 0;
            }

            sc_Write("case 13: other processes hidden\n");

            //  The other process's statistics do not exist as far as this process can tell, the public one included: not by
            //      name and not by id.

            if ((sc_FindStatistic(other, "hello", "gauge", &record) != USER_STATISTIC_NOT_FOUND) ||
                (sc_FindStatistic(other, "hello", "counter", &record) != USER_STATISTIC_NOT_FOUND) ||
                (sc_FindStatistic(other, "hello", "public", &record) != USER_STATISTIC_NOT_FOUND) ||
                (sc_ReadStatistic(other, HELLO_GAUGE_ID, &record) != USER_STATISTIC_NOT_FOUND) ||
                (sc_ReadStatistic(other, HELLO_PUBLIC_ID, &record) != USER_STATISTIC_NOT_FOUND))
            {
                sc_Write("case 13: FAIL another process's statistic was returned\n");
                return 0;
            }

            sc_Write("case 13: other process statistics hidden\n");

            //  Kernel addresses: refused, not dereferenced.

            if ((sc_ReadStatistic(USER_STATISTIC_SELF, HELLO_GAUGE_ID, (UserStatisticRecord *)KERNEL_VA_BASE) != USER_STATISTIC_BAD_ADDRESS) ||
                (sc_FindStatistic(USER_STATISTIC_SELF, (const char *)KERNEL_VA_BASE, "gauge", &record) != USER_STATISTIC_INVALID_ARGUMENT) ||
                (sc_FindStatistic(USER_STATISTIC_SELF, "hello", "a name longer than any statistic can have", &record) != USER_STATISTIC_INVALID_ARGUMENT))
            {
                sc_Write("case 13: FAIL a bad argument was not refused\n");
                return 0;
            }

            sc_Write("case 13: bad arguments refused\n");
            break;
        }

        case 14:
        {
            //  Not a service: the statistics work as this process's own memory, and nothing outside it knows of
            //      them -- not even this process through the system calls.

            UserStatisticRecord record;

            UserGaugeSet(&hello_gauge, CASE_14_VALUE);
            UserCounterIncrement(&hello_counter, 1);

            if ((UserStatisticGet(&hello_gauge) != CASE_14_VALUE) || (UserStatisticGet(&hello_counter) != 1) ||
                (sc_FindStatistic(USER_STATISTIC_SELF, "hello", "gauge", &record) != USER_STATISTIC_NOT_FOUND) ||
                (sc_ReadStatistic(USER_STATISTIC_SELF, HELLO_GAUGE_ID, &record) != USER_STATISTIC_NOT_FOUND))
            {
                sc_Write("case 14: FAIL statistics of an ordinary process\n");
                break;
            }

            sc_Write("case 14: statistics private to an ordinary process\n");
            break;
        }

        case 15:
        {
            const uint64_t requested_ticks = (CounterFrequency() * payload) / 1000;
            const uint64_t start = CounterTicks();

            sc_Sleep(payload * 1000);

            const uint64_t elapsed = CounterTicks() - start;

            sc_Write(elapsed >= requested_ticks ? "case 15: sleep OK\n" : "case 15: sleep returned early\n");
            break;
        }

        case 16:
        {
            if (!WaitForTheKernel("case 16: TIMED OUT waiting for the kernel\n"))
            {
                return 0;
            }

            sc_Write("case 16: writing to a page stage-2 blocks\n");
            sc_Sleep(20000);    //  for the line to go out, as EL2's report of the write doesn't wait for it
            *(volatile uint64_t *)payload = 0x16;
            sc_Write("case 16: NOT KILLED\n");
            break;
        }

        case 17:
        {
            if (!WaitForTheKernel("case 17: TIMED OUT waiting for the kernel\n"))
            {
                return 0;
            }

            volatile uint32_t *test_register = (volatile uint32_t *)(payload + 0x20);

            *test_register = 0x17171717;
            sc_Write((*test_register == 0x17171717) ? "case 17: mediated echo OK\n" : "case 17: mediated echo WRONG\n");
            break;
        }

        case 18:
        {
            const int failures = TestDeviceCalls(payload);

            if (payload & (CASE_18_EXPECT_DENIED | CASE_18_EXPECT_BUSY))
            {
                sc_Write(failures == 0 ? "case 18: device refused OK\n" : "case 18: device refusal WRONG\n");
            }

            ReportToTheKernel(CASE_18_REPORT + failures);
            break;
        }

        case 19:
        {
            if (payload & (CASE_19_EXPECT_DENIED | CASE_19_EXPECT_BUSY | CASE_19_EXPECT_CYCLE))
            {
                const int failures = TestChannelRefused(payload);

                sc_Write(failures == 0 ? "case 19: channel refused OK\n" : "case 19: channel refusal WRONG\n");
                ReportToTheKernel(CASE_19_REPORT + failures);
                break;
            }

            ServeEchoChannel(payload);
            break;
        }

        case 20:
            ReportToTheKernel(CASE_20_REPORT + TestFPRegisters(payload));
            break;

        case 21:
        {
            //  No stub in the runtime: the user ABI doesn't offer it.

            static const char name[] = "clone";
            uint64_t results[3] = {0x21212121, 0x21212121, 0x21212121};

            register uint64_t x0 __asm__("x0") = (uint64_t)name;
            register uint64_t x1 __asm__("x1") = 0;
            register uint64_t x2 __asm__("x2") = (uint64_t)&results[0];
            register uint64_t x3 __asm__("x3") = (uint64_t)&results[1];
            register uint64_t x8 __asm__("x8") = SYS_CLONE_NUMBER;

            __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x8) : "memory", "cc");

            const int refused = ((int)x0 == SYS_NOT_PERMITTED) && (results[0] == 0x21212121) && (results[1] == 0x21212121) &&
                                (results[2] == 0x21212121);

            sc_Write(refused ? "case 21: clone refused OK\n" : "case 21: FAIL clone was not refused\n");
            break;
        }

        case 22:
        {
            sc_Write("case 22: calling a kernel function\n");
            ((void (*)(void))(KERNEL_VA_BASE + payload))();
            sc_Write("case 22: NOT KILLED\n");
            break;
        }

        case 23:
        {
            const int failures = CallEchoChannel(payload);

            sc_Write(failures == 0 ? "case 23: channel client OK\n" : "case 23: channel client WRONG\n");
            ReportToTheKernel(CASE_23_REPORT + failures);
            break;
        }

        case 24:
        {
            const int failures = TestStartInformation(start, (uint32_t)payload);

            sc_Write(failures == 0 ? "case 24: start information OK\n" : "case 24: start information WRONG\n");
            ReportToTheKernel(CASE_24_REPORT + failures);
            break;
        }

        case 25:
        {
            sc_Write("case 25: writing the start information\n");
            *(volatile uint64_t *)&start->argument_ = 0;
            sc_Write("case 25: NOT KILLED\n");
            break;
        }

        case 26:
            ReportToTheKernel(CASE_26_REPORT + UseRings(payload));
            break;

        case 27:
            ReportToTheKernel(CASE_27_REPORT + UseNetwork(payload));
            break;

        case 28:
        {
            static const char command[] = "list tasks";
            char typed[8];
            ProgramInformation driver;

            const int refused = (sc_ConsoleRead(typed, sizeof(typed)) == SYS_NOT_PERMITTED) &&
                                (sc_Manage(MANAGEMENT_HALT, 0, 0) == SYS_NOT_PERMITTED) &&
                                (sc_Inspect(INSPECT_PROGRAMS, 0, &driver, sizeof(driver)) == SYS_NOT_PERMITTED) &&
                                (sc_Manage(MANAGEMENT_START_COMMAND, command, sizeof(command) - 1) == SYS_NOT_PERMITTED);

            sc_Write(refused ? "case 28: management refused OK\n" : "case 28: FAIL management was not refused\n");
            break;
        }

        case 29:
        {
            uint64_t status;

            sc_Write("case 29: reading a debug register\n");
            sc_Sleep(20000);    //  for the line to go out, as EL2's report doesn't wait for it
            __asm__ volatile("mrs %0, mdccsr_el0" : "=r"(status));

            sc_Write("case 29: NOT KILLED\n");
            break;
        }

        case 30:
            TestUnsignedProgram();
            break;

        case 31:
        {
            volatile uint8_t *const stack_bottom = (volatile uint8_t *)(S_USER_STACK_TOP - S_USER_UNSIGNED_STACK_SIZE);

            *stack_bottom = 1;
            sc_Write("case 31: last page of the stack OK, writing below it\n");

            //  Had the kernel's own copy mapped the page, the write after it would survive.

            sc_Write((const char *)(stack_bottom - 1));
            *(stack_bottom - 1) = 1;
            sc_Write("case 31: NOT KILLED\n");
            break;
        }

        case 32:
            ReportToTheKernel(CASE_32_REPORT + UseScopes());
            break;

        case 33:
            ReportToTheKernel(CASE_33_REPORT + UseFiles(payload));
            break;

        case 34:
            ReportToTheKernel(CASE_34_REPORT + UseOnePort());
            break;

        default:
            sc_Write("unknown case\n");
            break;
    }

    return 0;
}
