#include <stdint.h>
#include "rtc.h"
#include "io.h"

static uint8_t
CmosRead(uint8_t Reg)
{
    OutB(0x70, (uint8_t)(Reg | 0x80));
    return InB(0x71);
}

static int
UpdateInProgress(void)
{
    return (CmosRead(0x0A) & 0x80) != 0;
}

static uint8_t
FromBcd(uint8_t V)
{
    return (uint8_t)((V & 0x0F) + (V >> 4) * 10);
}

static void
ReadRaw(uint8_t *Raw)
{
    int Guard = 0;

    while (UpdateInProgress() && Guard++ < 1000000) {
    }

    Raw[0] = CmosRead(0x00);
    Raw[1] = CmosRead(0x02);
    Raw[2] = CmosRead(0x04);
    Raw[3] = CmosRead(0x07);
    Raw[4] = CmosRead(0x08);
    Raw[5] = CmosRead(0x09);
    Raw[6] = CmosRead(0x32);
}

void
RtcNow(RTC_TIME *Out)
{
    uint8_t A[7];
    uint8_t B[7];

    ReadRaw(A);

    for (int Try = 0; Try < 4; Try++) {
        ReadRaw(B);

        int Same = 1;

        for (int i = 0; i < 7; i++) {
            if (A[i] != B[i]) {
                Same = 0;
            }
            A[i] = B[i];
        }

        if (Same) {
            break;
        }
    }

    uint8_t RegB = CmosRead(0x0B);
    int Binary = (RegB & 0x04) != 0;
    int Hour24 = (RegB & 0x02) != 0;

    uint8_t Second = A[0];
    uint8_t Minute = A[1];
    uint8_t Hour = A[2];
    uint8_t Day = A[3];
    uint8_t Month = A[4];
    uint8_t Year = A[5];
    uint8_t Century = A[6];
    int Pm = (Hour & 0x80) != 0;

    Hour &= 0x7F;

    if (!Binary) {
        Second = FromBcd(Second);
        Minute = FromBcd(Minute);
        Hour = FromBcd(Hour);
        Day = FromBcd(Day);
        Month = FromBcd(Month);
        Year = FromBcd(Year);
        Century = FromBcd(Century);
    }

    if (!Hour24) {
        if (Hour == 12) {
            Hour = 0;
        }
        if (Pm) {
            Hour = (uint8_t)(Hour + 12);
        }
    }

    uint16_t Full = (Century >= 19 && Century <= 30) ? (uint16_t)(Century * 100 + Year) : (uint16_t)(2000 + Year);

    if (Full < 1980 || Month < 1 || Month > 12 || Day < 1 || Day > 31 || Hour > 23 || Minute > 59 || Second > 59) {
        Full = 2026;
        Month = 1;
        Day = 1;
        Hour = 0;
        Minute = 0;
        Second = 0;
    }

    Out->Year = Full;
    Out->Month = Month;
    Out->Day = Day;
    Out->Hour = Hour;
    Out->Minute = Minute;
    Out->Second = Second;
}
