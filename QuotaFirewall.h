#pragma once
#include <windows.h>
#include "AppQuota.h"

// Filters live only for the lifetime of this collector. A failed transaction
// leaves every previous filter in place.
class QuotaFirewall {
public:
    ~QuotaFirewall();
    DWORD update(const wchar_t *user, const AppQuota &app, bool block, UINT64 (&ids)[4]);
    void reset();

private:
    HANDLE engine = nullptr;
};
