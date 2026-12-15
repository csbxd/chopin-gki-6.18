// SPDX-License-Identifier: Apache-2.0
#pragma once
struct native_handle_t {
    int version, numFds, numInts;
    int data[0];
};
