#pragma once

#include "kenv.h"

static inline void
RtcNow(RTC_TIME *Out)
{
    K->RtcNow(Out);
}
