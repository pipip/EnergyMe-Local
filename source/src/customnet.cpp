// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jibril Sharafi

#include "customnet.h"

namespace CustomNet
{
    bool isFullyConnected()
    {
        return CustomEth::isServiceable() || CustomWifi::isFullyConnected();
    }

    bool isNetworkServiceable()
    {
        return isFullyConnected() || CustomWifi::isApServing();
    }
}
