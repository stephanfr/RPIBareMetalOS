// Copyright 2027 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "services/system_program.h"

#include "devices/user_device_setup.h"

unsigned long SystemProgram::Argument() const
{
    unsigned long argument = 0;

    if (definition_.argument_ != nullptr)
    {
        return definition_.argument_();
    }

    Devices().ForEach([&argument](UserDeviceId device)
                      {
                          argument = UserDeviceArgument(device);
                          return false;
                      });

    return argument;
}

bool SystemProgram::DevicesPresent() const
{
    return Devices().ForEach([](UserDeviceId device) { return UserDevicePresent(device); });
}

bool SystemProgram::HasReset() const
{
    return !Devices().ForEach([](UserDeviceId device) { return !HasUserDeviceReset(device); });
}

void SystemProgram::Reset() const
{
    Devices().ForEach([](UserDeviceId device)
                      {
                          ResetUserDevice(device);
                          return true;
                      });
}
