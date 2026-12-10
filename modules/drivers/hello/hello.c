#include "kernel_api.h"

typedef struct {
    const char *Text;
    void (*Show)(const KERNEL_API *Api, const char *Text);
} LINE;

static void
ShowLine(const KERNEL_API *Api, const char *Text)
{
    Api->Print("  ");
    Api->Print(Text);
    Api->PrintChar('\n');
}

static const LINE Lines[] = {
    { "hello driver: relocated string table works", ShowLine },
    { "hello driver: function pointer table works", ShowLine },
};

static int Counter = 41;
static const LINE *volatile Cursor = Lines;

int
module_init(const KERNEL_API *Api)
{
    Api->Log("hello driver: module_init reached\n");

    for (unsigned i = 0; i < sizeof(Lines) / sizeof(Lines[0]); i++) {
        Cursor[i].Show(Api, Cursor[i].Text);
    }

    char *Buffer = (char *)Api->AllocZero(64);

    if (!Buffer) {
        return 1;
    }

    Counter++;
    Api->Print("  hello driver: counter ");
    Api->PrintUInt((uint64_t)Counter);
    Api->Print(", crc32 of 'bloom' ");
    Api->PrintHex(Api->Crc32("bloom", 5), 8);
    Api->PrintChar('\n');

    Api->Free(Buffer);
    return 0;
}
