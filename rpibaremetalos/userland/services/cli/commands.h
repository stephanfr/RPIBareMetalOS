// Copyright 2026 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#pragma once

#include "cli/command_parser.h"
#include "session.h"

//  Runs the command whose first word is the parser's current token, or says that there is none.

void RunCommand(cli::CommandParser &parser, Session &session);

//  Each takes its arguments from the parser.

void ChangeDirectory(cli::CommandParser &parser, Session &session);
void ChangeFilesystem(cli::CommandParser &parser, Session &session);
void CreateDirectory(cli::CommandParser &parser, Session &session);
void CreateFile(cli::CommandParser &parser, Session &session);
void DeleteDirectory(cli::CommandParser &parser, Session &session);
void DeleteFile(cli::CommandParser &parser, Session &session);
void RenameDirectory(cli::CommandParser &parser, Session &session);
void RenameFile(cli::CommandParser &parser, Session &session);
void ListDirectory(cli::CommandParser &parser, Session &session);
void ListFilesystems(cli::CommandParser &parser, Session &session);

void ListTasks(cli::CommandParser &parser, Session &session);
void ListStatistics(cli::CommandParser &parser, Session &session);
void ShowDiagnostics(cli::CommandParser &parser, Session &session);
void ShowDeviceTree(cli::CommandParser &parser, Session &session);

void ListDrivers(cli::CommandParser &parser, Session &session);
void ListServices(cli::CommandParser &parser, Session &session);
void ListGrants(cli::CommandParser &parser, Session &session);
void LoadDriver(cli::CommandParser &parser, Session &session);
void LoadService(cli::CommandParser &parser, Session &session);
void SwapDriver(cli::CommandParser &parser, Session &session);
void SwapService(cli::CommandParser &parser, Session &session);

void HypervisorVersion(cli::CommandParser &parser, Session &session);
void UpdateHypervisor(cli::CommandParser &parser, Session &session);

//  net                                             interfaces, leases, neighbours and counters
//  net up INTERFACE ADDRESS/PREFIX [GATEWAY [DNS]]
//  net dhcp INTERFACE
//  net down INTERFACE                              releases a DHCP lease, and turns IPv6 off
//  net ipv6 INTERFACE [ADDRESS/PREFIX [GATEWAY]] [dns ADDRESS]
//  net ipv6 INTERFACE off
//  and trace, blast, rate, tcp, tcpblast and tcpsink, whose usage `net help` gives

void Net(cli::CommandParser &parser, Session &session);

//  ping ADDRESS[%INTERFACE]|NAME [COUNT]

void PingHost(cli::CommandParser &parser, Session &session);

//  nslookup NAME

void Nslookup(cli::CommandParser &parser, Session &session);

//  usb list                            the devices the USB driver has enumerated
//  usb capacity                        the first mass-storage device's size
//  usb read <lba> <count>              reads its blocks and says whether every byte is the same
//  usb write <lba> <count> <pattern>   fills its blocks with one byte, given in hex

void Usb(cli::CommandParser &parser, Session &session);

void WiFi(cli::CommandParser &parser, Session &session);

//  Tests of the services, through their channels.  Each ends with "PASS: ..." or "FAIL: ...".

void TestFilesystem(cli::CommandParser &parser, Session &session);
void TestLoad(cli::CommandParser &parser, Session &session);
void TestNet(cli::CommandParser &parser, Session &session);
void TestNetService(cli::CommandParser &parser, Session &session);
void TestRights(cli::CommandParser &parser, Session &session);

//  test wifi [PEER] [NAME]             PEER an address that answers pings, the gateway by default

void TestWiFi(cli::CommandParser &parser, Session &session);

//  Passes a test on to the kernel, which has those that need it from inside (management.h).

void RunKernelTest(cli::CommandParser &parser, Session &session);

//  Until there is none, as the last command line may have started one.

void AwaitKernelTest();
