/* SPDX-License-Identifier: MIT */
#include "../include/QcomSm8750Phy.h"

QCOM_SM8750_PHY_RESULT
QcomSm8750UsbPhyWake(const QCOM_SM8750_PHY_PLATFORM *platform, QCOM_SM8750_PHY_DIAG *diag)
{
    (void)platform;
    if (diag) {
        diag->stage = QSM8750_PHY_ERR_ARG;
        diag->suberror = 0;
    }
    return QSM8750_PHY_ERR_ARG;
}

int
QcomSm8750UsbSsReady(const QCOM_SM8750_PHY_DIAG *diag)
{
    (void)diag;
    return 0;
}
