// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Replacing a running driver or service without failing a call.  Part of the user ABI (include/uapi): plain C, also included by the
//      kernel.
//
//  The new process starts while the old one serves.  A program that takes part does what needs no hardware, then calls
//      sc_ProgramTakeOver() before it opens its device and channel: that returns once they are its to open, at once when
//      it isn't replacing anything.  Its first receive lets the waiting callers in.
//
//  The old one's receive returns CHANNEL_QUIESCE once it has replied to its last request.  It finishes its own work,
//      leaves the device quiet and calls sc_ProgramHandOver().  That unmaps its device and channel and doesn't return,
//      unless the swap was called off first: then nothing has changed, and it receives again.
//
//      if (sc_ProgramTakeOver() != PROGRAM_SUCCESS) { return 1; }
//      ...sc_DeviceOpen(), sc_ChannelOpen()...
//      for (;;) { length = sc_ChannelReceive(...); if (length == CHANNEL_QUIESCE) { sc_ProgramHandOver(); continue; } ... }
//
//  A program that serves no channel is told by EVENT_HAND_OVER (management.h) in its event word instead.
//
//  A program whose clients would lose something passes it on: once told to quiesce and before it hands over, it calls
//      sc_ProgramPassState(state, length).  Its successor, once it has opened its channel and before its first receive, calls
//      sc_ProgramTakeState(state, capacity, &length), which gives a length of 0 when there is nothing: at any start but a
//      swap's, or if the old program passed nothing on.  Only the two of them know the layout, so it starts with a number
//      for it.  The old one may be another version, or faulty: check everything, and be ready to start without it.
//
//  State longer than PROGRAM_STATE_MAX goes in pieces: sc_ProgramPassMoreState() adds one after those passed already, and each
//      sc_ProgramTakeState() gives the next.  Fill each but the last: a program has 4, and one more for each PROGRAM_STATE_MAX of
//      its record's max_heap_.
//
//  sc_ProgramPassState() replaces all that was passed, and a swap called off discards it.

#define PROGRAM_SUCCESS             0
#define PROGRAM_NO_SWAP             -1      /* no swap to hand over for: carry on serving */
#define PROGRAM_REPLY_PENDING       -2      /* it holds a request */
#define PROGRAM_NO_MEMORY           -3
#define PROGRAM_INTERRUPTED         -4      /* the process is being killed, so never sees it */
#define PROGRAM_BAD_ADDRESS         -5
#define PROGRAM_STATE_TOO_LONG      -6      /* over PROGRAM_STATE_MAX, too many pieces, or over the capacity: then length says what it needs */

#define PROGRAM_STATE_MAX           0x10000
