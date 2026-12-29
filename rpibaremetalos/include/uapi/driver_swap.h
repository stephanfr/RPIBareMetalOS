// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

//  Replacing a running driver without failing a call.  Part of the user ABI (include/uapi): plain C, also included by the
//      kernel.
//
//  The new process starts while the old one serves.  A driver that takes part does what needs no hardware, then calls
//      sc_DriverTakeOver() before it opens its device and channel: that returns once they are its to open, at once when
//      it isn't replacing anything.  Its first receive lets the waiting callers in.
//
//  The old one's receive returns CHANNEL_QUIESCE once it has replied to its last request.  It finishes its own work,
//      leaves the device quiet and calls sc_DriverHandOver().  That unmaps its device and channel and doesn't return,
//      unless the swap was called off first: then nothing has changed, and it receives again.
//
//      if (sc_DriverTakeOver() != DRIVER_SUCCESS) { return 1; }
//      ...sc_DeviceOpen(), sc_ChannelOpen()...
//      for (;;) { length = sc_ChannelReceive(...); if (length == CHANNEL_QUIESCE) { sc_DriverHandOver(); continue; } ... }
//
//  A program that serves no channel is told by EVENT_HAND_OVER (management.h) in its event word instead.
//
//  A driver whose clients would lose something passes it on: once told to quiesce and before it hands over, it calls
//      sc_DriverPassState(state, length).  Its successor, once it has opened its channel and before its first receive, calls
//      sc_DriverTakeState(state, capacity, &length), which gives a length of 0 when there is nothing: at any start but a
//      swap's, or if the old driver passed nothing on.  Only the two drivers know the layout, so it starts with a number
//      for it.  The old one may be another version, or faulty: check everything, and be ready to start without it.
//
//  State longer than DRIVER_STATE_MAX goes in pieces: sc_DriverPassMoreState() adds one after those passed already, and each
//      sc_DriverTakeState() gives the next.  Fill each but the last: a driver has 4, and one more for each DRIVER_STATE_MAX of
//      its record's max_heap_.
//
//  sc_DriverPassState() replaces all that was passed, and a swap called off discards it.

#define DRIVER_SUCCESS              0
#define DRIVER_NO_SWAP              -1      /* no swap to hand over for: carry on serving */
#define DRIVER_REPLY_PENDING        -2      /* it holds a request */
#define DRIVER_NO_MEMORY            -3
#define DRIVER_INTERRUPTED          -4      /* the process is being killed, so never sees it */
#define DRIVER_BAD_ADDRESS          -5
#define DRIVER_STATE_TOO_LONG       -6      /* over DRIVER_STATE_MAX, too many pieces, or over the capacity: then length says what it needs */

#define DRIVER_STATE_MAX            0x10000
