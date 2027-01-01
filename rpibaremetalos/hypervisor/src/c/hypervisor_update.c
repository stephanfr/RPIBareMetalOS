// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

//  Live update.  PREPARE stages a new image and checks it and its signature, every other core parks in JOIN,
//      and COMMIT, once they have all arrived, sends every core through the trampoline, which installs the new image.
//
//  EL2 reads the kernel's buffer uncached, so the kernel cleans it to the point of coherency before PREPARE.  Code
//      written here is cleaned and invalidated before anything executes it.

#include "hypervisor_internal.h"

#include "hypervisor_image.h"
#include "hypervisor_mmu.h"
#include "hypervisor_update.h"
#include "stage2.h"

extern const uint8_t HypervisorTrampoline[];
extern const uint8_t HypervisorTrampolineEnd[];

static void Publish(void)
{
    __asm__ volatile("dsb sy\n sev" : : : "memory");
}

static void WaitForEvent(void)
{
    __asm__ volatile("wfe" : : : "memory");
}

//  PREPARE and COMMIT exclude each other and themselves across cores, or one core could restage while another checks or
//      installs what is staged.  Element n is written only by core n; two cores that try at once may both fail.  It is in
//      .data, not the state, so a COMMIT that succeeds never lets go: the new image comes with it clear.

static volatile uint32_t updating[MAX_CORES] __attribute__((section(".data"))) = {0};

static void EndUpdateCall(uint32_t core)
{
    DSB_SY();
    updating[core] = 0;
    DSB_SY();
}

static int BeginUpdateCall(uint32_t core)
{
    if (core >= MAX_CORES)
    {
        return 0;
    }

    updating[core] = 1;
    DSB_SY();

    for (uint32_t other = 0; other < MAX_CORES; other++)
    {
        if ((other != core) && updating[other])
        {
            EndUpdateCall(core);
            return 0;
        }
    }

    return 1;
}

static uint64_t CounterTicks(void)
{
    ISB();
    return READ_SYSREG(CNTPCT_EL0);
}

//  8-byte words, then any tail bytes.  Both addresses are 8-byte aligned.

static void CopyPhysical(uint64_t destination, uint64_t source, uint64_t size)
{
    volatile uint64_t *to = (volatile uint64_t *)destination;
    const volatile uint64_t *from = (const volatile uint64_t *)source;
    const uint64_t words = size / 8;

    for (uint64_t i = 0; i < words; i++)
    {
        to[i] = from[i];
    }

    for (uint64_t i = words * 8; i < size; i++)
    {
        ((volatile uint8_t *)destination)[i] = ((const volatile uint8_t *)source)[i];
    }
}

static void InstallTrampoline(void)
{
    const uint64_t size = (uint64_t)(HypervisorTrampolineEnd - HypervisorTrampoline);

    CopyPhysical(HYPERVISOR_TRAMPOLINE_ADDRESS, (uint64_t)HypervisorTrampoline, size);
    HypCleanInvalidateToPoC(HYPERVISOR_TRAMPOLINE_ADDRESS, size);

    __asm__ volatile("ic ialluis\n dsb ish\n isb" : : : "memory");
}

//  Releases any core waiting in JOIN and discards the staged image.

static void Abort(volatile HypervisorState *state)
{
    state->update_abort = 1;
    state->update_staged_image_size = 0;
    Publish();
}

static int AllArrived(volatile HypervisorState *state, uint64_t mask)
{
    for (uint32_t core = 0; core < MAX_CORES; core++)
    {
        if ((mask & (1ull << core)) && (state->update_arrived[core] != 1))
        {
            return 0;
        }
    }

    return 1;
}

//  Once stage-2 is on, the source must be VM 1's own RAM.

static int64_t Stage2SourceCheck(volatile HypervisorState *state, uint64_t source, uint64_t size)
{
    if (!state->stage2_built || Stage2RangeIsIdentity(&state->stage2, source, size, STAGE2_ATTRIBUTES_NORMAL))
    {
        return HVC_SUCCESS;
    }

    return HVC_INVALID_PARAMETER;
}

//  The trampoline copies the image over EL2's tables while every core walks them, so the image must carry the same.
//      Checked at COMMIT, not PREPARE, so the ABI tests can stage a small image to exercise COMMIT's refusals.

static int64_t SameTables(uint32_t image_size)
{
    const uint64_t offset = HYPERVISOR_EL2_TABLES_ADDRESS - HYPERVISOR_LOAD_ADDRESS;
    const volatile uint64_t *running = (const volatile uint64_t *)HYPERVISOR_EL2_TABLES_ADDRESS;
    const volatile uint64_t *staged = (const volatile uint64_t *)(HYPERVISOR_STAGING_ADDRESS + offset);

    if (image_size < offset + HYPERVISOR_EL2_TABLES_SIZE)
    {
        return HVC_IMAGE_REJECTED;
    }

    for (uint64_t i = 0; i < HYPERVISOR_EL2_TABLES_SIZE / 8; i++)
    {
        if (staged[i] != running[i])
        {
            return HVC_IMAGE_REJECTED;
        }
    }

    return HVC_SUCCESS;
}

//  Copies first and checks the copy, so the kernel can't change the image after the check.

static int64_t Prepare(volatile HypervisorState *state, uint64_t source, uint64_t size)
{
    uint32_t image_size = 0;

    state->update_staged_image_size = 0;
    DSB_SY();

    int64_t result = HypervisorUpdateSourceCheck(source, size);

    if (result == HVC_SUCCESS)
    {
        result = Stage2SourceCheck(state, source, size);
    }

    if (result == HVC_SUCCESS)
    {
        CopyPhysical(HYPERVISOR_STAGING_ADDRESS, source, size);

        result = HypervisorImageValidate((const volatile uint8_t *)HYPERVISOR_STAGING_ADDRESS, size,
                                         state->layout_version, &image_size);
    }

    if (result == HVC_SUCCESS)
    {
        DSB_SY();
        result = HypervisorImageAuthenticate((const uint8_t *)HYPERVISOR_STAGING_ADDRESS, image_size);
    }

    if (result == HVC_SUCCESS)
    {
        state->update_join_mask = 0;
        state->update_release = 0;
        state->update_abort = 0;
        state->update_copy_done = 0;
        state->update_import_done = 0;
        DSB_SY();

        state->update_staged_image_size = image_size;
        DSB_SY();
    }

    return result;
}

uint64_t HypervisorUpdatePrepare(HypervisorFrame *frame, uint32_t core)
{
    int64_t result = HVC_BUSY;

    if (BeginUpdateCall(core))
    {
        result = Prepare(HYP_STATE, frame->x[1], frame->x[2]);
        EndUpdateCall(core);
    }

    frame->x[0] = (uint64_t)result;

    return HYP_EXIT_ERET;
}

//  Waits, interrupts masked, until COMMIT releases or aborts the update.

uint64_t HypervisorUpdateJoin(HypervisorFrame *frame, uint32_t board, uint32_t core)
{
    volatile HypervisorState *state = HYP_STATE;

    if ((core >= MAX_CORES) || (state->update_staged_image_size == 0) || state->update_release || state->update_abort)
    {
        frame->x[0] = (uint64_t)(int64_t)HVC_UPDATE_ABORTED;
        return HYP_EXIT_ERET;
    }

    state->update_arrived[core] = 1;
    Publish();

    for (;;)
    {
        if (state->update_release)
        {
            return HYP_EXIT_TRAMPOLINE(HYP_UPDATE_ROLE_JOINER, board, core);
        }

        if (state->update_abort)
        {
            state->update_arrived[core] = 0;
            DSB_SY();

            frame->x[0] = (uint64_t)(int64_t)HVC_UPDATE_ABORTED;
            return HYP_EXIT_ERET;
        }

        WaitForEvent();
    }
}

//  Stage-2 is on for every core that runs the kernel.

static uint64_t RunningCores(volatile HypervisorState *state)
{
    uint64_t running = 0;

    for (uint32_t core = 0; core < MAX_CORES; core++)
    {
        running |= state->stage2_enabled[core] ? (1ull << core) : 0;
    }

    return running;
}

//  Any failure aborts the staged update, so no joiner is left waiting.  On success every core is on its way into the
//      trampoline.

static int64_t Commit(volatile HypervisorState *state, uint64_t mask, uint32_t core)
{
    if ((state->update_staged_image_size == 0) || state->update_release || state->update_abort)
    {
        return HVC_INVALID_PARAMETER;
    }

    if (HypervisorUpdateMaskCheck(mask, core, RunningCores(state)) != HVC_SUCCESS)
    {
        Abort(state);
        return HVC_INVALID_PARAMETER;
    }

    //  Polled rather than WFE: a core that never arrives sends no event to end the wait.

    const uint64_t start = CounterTicks();
    const uint64_t timeout = (READ_SYSREG(CNTFRQ_EL0) * HVC_UPDATE_JOIN_TIMEOUT_MS) / 1000;

    while (!AllArrived(state, mask))
    {
        if (CounterTicks() - start > timeout)
        {
            Abort(state);
            return HVC_UPDATE_ABORTED;
        }
    }

    if (SameTables(state->update_staged_image_size) != HVC_SUCCESS)
    {
        Abort(state);
        return HVC_IMAGE_REJECTED;
    }

    InstallTrampoline();

    state->update_join_mask = (uint32_t)mask;
    state->update_release = 1;
    Publish();

    return HVC_SUCCESS;
}

uint64_t HypervisorUpdateCommit(HypervisorFrame *frame, uint32_t board, uint32_t core)
{
    int64_t result = HVC_BUSY;

    if (BeginUpdateCall(core))
    {
        result = Commit(HYP_STATE, frame->x[1], core);

        if (result == HVC_SUCCESS)
        {
            return HYP_EXIT_TRAMPOLINE(HYP_UPDATE_ROLE_COMMITTER, board, core);
        }

        EndUpdateCall(core);
    }

    frame->x[0] = (uint64_t)result;

    return HYP_EXIT_ERET;
}
