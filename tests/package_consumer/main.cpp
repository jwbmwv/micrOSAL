// SPDX-FileCopyrightText: 2026 James Baldwin
// SPDX-License-Identifier: Apache-2.0

#include <microsal/mutex.hpp>

int main()
{
    microsal::mutex mutex;
    return mutex.valid() ? 0 : 1;
}
