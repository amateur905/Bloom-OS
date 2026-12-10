#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <strings.h>
#include <sys/stat.h>
#include <errno.h>
#include <ctype.h>
#include "fat32.h"
#include "blockdev.h"
#include "pmm.h"
#include "rtc.h"

static FILE *Img;
static uint64_t Writes;
static uint64_t FailAfter = ~0ULL;

int BlockReadFrom(int D, uint64_t Lba, uint32_t N, void *B) { (void)D; if (fseeko(Img, (off_t)Lba * 512, SEEK_SET)) return 0; return fread(B, 512, N, Img) == N; }
int BlockWriteTo(int D, uint64_t Lba, uint32_t N, const void *B) { (void)D; if (Writes >= FailAfter) return 0; Writes++; if (fseeko(Img, (off_t)Lba * 512, SEEK_SET)) return 0; return fwrite(B, 512, N, Img) == N; }
int BlockSync(int D) { (void)D; fflush(Img); return 1; }
void *AllocPage(void) { return aligned_alloc(4096, 4096); }
void FreePage(void *P) { free(P); }
void RtcNow(RTC_TIME *T) { T->Year = 2026; T->Month = 10; T->Day = 27; T->Hour = 12; T->Minute = 30; T->Second = 44; }

typedef struct Node {
    char Name[256];
    int IsDir;
    uint8_t *Data;
    size_t Size;
    struct Node **Kids;
    int NKids;
    struct Node *Parent;
} Node;

static Node *Root;
static uint64_t Rng = 88172645463325252ULL;
static uint32_t Rand(void) { Rng ^= Rng << 13; Rng ^= Rng >> 7; Rng ^= Rng << 17; return (uint32_t)(Rng >> 11); }
static uint32_t RandN(uint32_t N) { return N ? Rand() % N : 0; }

static FAT_VOLUME Vol;
static FAT_ENTRY RootEntry;
static int Failures;

#define CHECK(c, ...) do { if (!(c)) { Failures++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); if (Failures > 20) exit(1); } } while (0)

static Node *NewNode(const char *Name, int IsDir, Node *Parent)
{
    Node *N = calloc(1, sizeof(Node));
    strcpy(N->Name, Name);
    N->IsDir = IsDir;
    N->Parent = Parent;
    if (Parent) {
        Parent->Kids = realloc(Parent->Kids, sizeof(Node *) * (Parent->NKids + 1));
        Parent->Kids[Parent->NKids++] = N;
    }
    return N;
}

static void Detach(Node *N)
{
    Node *P = N->Parent;
    for (int i = 0; i < P->NKids; i++) {
        if (P->Kids[i] == N) {
            memmove(&P->Kids[i], &P->Kids[i + 1], sizeof(Node *) * (P->NKids - i - 1));
            P->NKids--;
            return;
        }
    }
}

static Node *FindKid(Node *D, const char *Name)
{
    for (int i = 0; i < D->NKids; i++) {
        if (strcasecmp(D->Kids[i]->Name, Name) == 0) return D->Kids[i];
    }
    return NULL;
}

static void PathOf(Node *N, char *Out)
{
    if (!N->Parent) { strcpy(Out, ""); return; }
    PathOf(N->Parent, Out);
    strcat(Out, "/");
    strcat(Out, N->Name);
}

static int Resolve(FAT_VOLUME *V, Node *N, FAT_ENTRY *Out)
{
    if (!N->Parent) { *Out = RootEntry; return 1; }
    FAT_ENTRY Dir;
    if (!Resolve(V, N->Parent, &Dir)) return 0;
    return FatLookup(V, Dir.Cluster, N->Name, Out);
}

static const char *Pieces[] = {"report", "Report", "REPORT", "data", "Data", "notes", "My Documents", "photo", "IMG_0001", "readme", "README", "archive", "backup", "Long File Name", "a", "b", "x1", "tmp", "build", "src", "test", "Hello World", "file.with.dots", ".hidden", "UPPER", "lower", "MiXeD", "$weird", "a b c", "name~1", "PROGRA~1"};
static const char *Exts[] = {"", ".txt", ".TXT", ".Txt", ".bin", ".c", ".md", ".jpeg", ".tar.gz", ".dat", ".h"};

static void RandName(char *Out)
{
    int Style = RandN(10);
    const char *P = Pieces[RandN(sizeof(Pieces) / sizeof(Pieces[0]))];
    const char *E = Exts[RandN(sizeof(Exts) / sizeof(Exts[0]))];
    if (Style < 5) {
        snprintf(Out, 256, "%s%s", P, E);
    } else if (Style < 8) {
        snprintf(Out, 256, "%s %u%s", P, RandN(50), E);
    } else if (Style == 8) {
        snprintf(Out, 256, "%s_%s_%s_%u%s", P, Pieces[RandN(10)], Pieces[RandN(10)], RandN(1000), E);
    } else {
        int L = 1 + RandN(200);
        for (int i = 0; i < L; i++) Out[i] = 'a' + RandN(26);
        Out[L] = 0;
        strcat(Out, E);
    }
    int L = strlen(Out);
    while (L > 0 && (Out[L - 1] == ' ' || Out[L - 1] == '.')) Out[--L] = 0;
    if (L == 0) strcpy(Out, "z");
}

static Node *RandDir(void)
{
    Node *Stack[4096]; int N = 0;
    Stack[N++] = Root;
    for (int i = 0; i < N && N < 4000; i++) {
        for (int k = 0; k < Stack[i]->NKids; k++) if (Stack[i]->Kids[k]->IsDir) Stack[N++] = Stack[i]->Kids[k];
    }
    return Stack[RandN(N)];
}

static Node *RandFile(void)
{
    Node *Stack[4096]; int N = 0; Node *Files[4096]; int F = 0;
    Stack[N++] = Root;
    for (int i = 0; i < N && N < 4000; i++) {
        for (int k = 0; k < Stack[i]->NKids; k++) {
            Node *K = Stack[i]->Kids[k];
            if (K->IsDir) Stack[N++] = K; else if (F < 4000) Files[F++] = K;
        }
    }
    return F ? Files[RandN(F)] : NULL;
}

static int IsAncestor(Node *A, Node *B)
{
    for (; B; B = B->Parent) if (B == A) return 1;
    return 0;
}

static void ModelWrite(Node *F, size_t Off, const uint8_t *Buf, size_t Len)
{
    if (Off + Len > F->Size) {
        F->Data = realloc(F->Data, Off + Len);
        if (Off > F->Size) memset(F->Data + F->Size, 0, Off - F->Size);
        F->Size = Off + Len;
    }
    memcpy(F->Data + Off, Buf, Len);
}

static uint32_t SizeChoice(void)
{
    if (getenv("BIG")) return 200000 + RandN(2500000);
    uint32_t R = RandN(100);
    if (R < 20) return RandN(100);
    if (R < 50) return RandN(5000);
    if (R < 80) return RandN(70000);
    if (R < 95) return RandN(400000);
    return RandN(2000000);
}

static void VerifyTree(FAT_VOLUME *V, Node *N, FAT_ENTRY *E, const char *Tag);

typedef struct { Node *Dir; FAT_ENTRY Seen[2000]; int Count; } LIST;

static int ListCb(const FAT_ENTRY *E, void *C)
{
    LIST *L = C;
    if (L->Count < 2000) L->Seen[L->Count++] = *E;
    return 0;
}

static void VerifyTree(FAT_VOLUME *V, Node *N, FAT_ENTRY *E, const char *Tag)
{
    static LIST Lists[64];
    static int Depth;
    LIST *L = &Lists[Depth++];
    L->Dir = N;
    L->Count = 0;
    FatListDir(V, E->Cluster, ListCb, L);
    CHECK(L->Count == N->NKids, "%s: dir has %d entries, model %d", Tag, L->Count, N->NKids);
    for (int i = 0; i < L->Count; i++) {
        FAT_ENTRY *S = &L->Seen[i];
        Node *K = FindKid(N, S->Name);
        CHECK(K != NULL, "%s: unexpected entry '%s'", Tag, S->Name);
        if (!K) continue;
        CHECK(strcmp(K->Name, S->Name) == 0, "%s: name case mismatch disk '%s' model '%s'", Tag, S->Name, K->Name);
        CHECK(((S->Attr & FAT_ATTR_DIRECTORY) != 0) == K->IsDir, "%s: type mismatch '%s'", Tag, S->Name);
        if (K->IsDir) {
            if (Depth < 60) VerifyTree(V, K, S, Tag);
        } else {
            CHECK(S->Size == K->Size, "%s: size mismatch '%s' disk %u model %zu", Tag, S->Name, S->Size, K->Size);
            if (S->Size == K->Size && K->Size > 0) {
                uint8_t *Buf = malloc(K->Size);
                uint32_t Got = 0;
                while (Got < K->Size) {
                    uint32_t R = FatReadAt(V, S, Got, Buf + Got, K->Size - Got > 70000 ? 70000 : (uint32_t)(K->Size - Got));
                    if (R == 0) break;
                    Got += R;
                }
                CHECK(Got == K->Size && memcmp(Buf, K->Data, K->Size) == 0, "%s: content mismatch '%s' (got %u of %zu)", Tag, S->Name, Got, K->Size);
                free(Buf);
            }
        }
    }
    Depth--;
}

static void DumpModel(Node *N, const char *Dir)
{
    mkdir(Dir, 0755);
    for (int i = 0; i < N->NKids; i++) {
        Node *K = N->Kids[i];
        char P[4096];
        snprintf(P, sizeof(P), "%s/%s", Dir, K->Name);
        if (K->IsDir) {
            DumpModel(K, P);
        } else {
            FILE *F = fopen(P, "wb");
            if (F) { if (K->Size) fwrite(K->Data, 1, K->Size, F); fclose(F); }
        }
    }
}

static int Mount(FAT_VOLUME *V, uint64_t Start)
{
    if (!FatMount(V, 0, Start)) return 0;
    memset(&RootEntry, 0, sizeof(RootEntry));
    RootEntry.Attr = FAT_ATTR_DIRECTORY;
    RootEntry.Cluster = V->RootCluster;
    return 1;
}

int main(int argc, char **argv)
{
    if (argc < 5) { fprintf(stderr, "usage: img seed ops dumpdir [startlba] [failafter]\n"); return 2; }
    Img = fopen(argv[1], "r+b");
    if (!Img) { perror("open"); return 2; }
    Rng ^= (uint64_t)atoll(argv[2]) * 0x9E3779B97F4A7C15ULL;
    for (int i = 0; i < 8; i++) Rand();
    int Ops = atoi(argv[3]);
    uint64_t Start = argc > 5 ? strtoull(argv[5], 0, 10) : 0;
    if (argc > 6) FailAfter = strtoull(argv[6], 0, 10);

    setvbuf(Img, NULL, _IONBF, 0);
    if (!Mount(&Vol, Start)) { printf("mount failed\n"); return 2; }
    printf("mounted: spc=%u clusters=%u free=%u\n", Vol.SectorsPerCluster, Vol.TotalClusters, Vol.FreeCount);

    Root = NewNode("", 1, NULL);
    int Cnt[16] = {0};

    for (int Op = 0; Op < Ops; Op++) {
        int Kind = RandN(100);
        char Name[300];
        if (getenv("KEEP") && Kind >= 52 && Kind < 80 && RandN(4) != 0) Kind = 0;

        if (Kind < 14) {
            Node *D = RandDir();
            RandName(Name);
            FAT_ENTRY DE; char P[4096]; PathOf(D, P);
            if (!Resolve(&Vol, D, &DE)) { CHECK(0, "resolve dir %s", P); continue; }
            int Exists = FindKid(D, Name) != NULL;
            FAT_ENTRY Out;
            int R = FatCreate(&Vol, &DE, Name, 0, &Out);
            if (R == FAT_W_NOSPACE) { Cnt[9]++; continue; }
            if (Exists) CHECK(R == FAT_W_EXISTS, "create existing '%s' -> %d", Name, R);
            else {
                int AliasClash = 0;
                if (R == FAT_W_EXISTS && strchr(Name, '~')) { for (int q = 0; q < D->NKids; q++) if (strncasecmp(D->Kids[q]->Name, Name, 6) == 0) AliasClash = 1; }
                if (AliasClash) { Cnt[7]++; } else {
                    CHECK(R == FAT_W_OK, "create '%s' in '%s' -> %d", Name, P, R); if (R == FAT_W_OK) NewNode(Name, 0, D);
                }
            }
            Cnt[0]++;
        } else if (Kind < 22) {
            Node *D = RandDir();
            if (D->NKids > 60) continue;
            RandName(Name);
            FAT_ENTRY DE;
            if (!Resolve(&Vol, D, &DE)) { CHECK(0, "resolve dir"); continue; }
            int Exists = FindKid(D, Name) != NULL;
            FAT_ENTRY Out;
            int R = FatCreate(&Vol, &DE, Name, 1, &Out);
            if (R == FAT_W_NOSPACE) { Cnt[9]++; continue; }
            if (R == FAT_W_EXISTS && !Exists && strchr(Name, '~')) { Cnt[7]++; continue; }
            if (Exists) CHECK(R == FAT_W_EXISTS, "mkdir existing '%s' -> %d", Name, R);
            else { CHECK(R == FAT_W_OK, "mkdir '%s' -> %d", Name, R); if (R == FAT_W_OK) NewNode(Name, 1, D); }
            Cnt[1]++;
        } else if (Kind < 52) {
            Node *F = RandFile();
            if (!F) continue;
            FAT_ENTRY FE;
            if (!Resolve(&Vol, F, &FE)) { CHECK(0, "resolve file '%s'", F->Name); continue; }
            int Mode = RandN(4);
            uint32_t Len = SizeChoice();
            uint32_t Off = Mode == 0 ? 0 : (Mode == 1 ? (uint32_t)F->Size : (Mode == 2 ? RandN(F->Size + 1) : (uint32_t)F->Size + RandN(30000)));
            if (Off >= 3000000) continue;
            if ((uint64_t)Off + Len > 3000000) Len = 3000000 - Off;
            if (Len == 0) continue;
            uint8_t *Buf = malloc(Len);
            for (uint32_t i = 0; i < Len; i++) Buf[i] = (uint8_t)Rand();
            uint32_t Done = 0;
            int Chunked = RandN(3) == 0;
            while (Done < Len) {
                uint32_t C = Chunked ? 1 + RandN(20000) : Len - Done;
                if (C > Len - Done) C = Len - Done;
                uint32_t W = FatWriteAt(&Vol, &FE, Off + Done, Buf + Done, C);
                if (W != C) {
                    printf("write short: %u of %u (err %d)\n", W, C, FatLastError(&Vol));
                    if (FE.Size > F->Size) { F->Data = realloc(F->Data, FE.Size ? FE.Size : 1); memset(F->Data + F->Size, 0, FE.Size - F->Size); F->Size = FE.Size; }
                    if (W > 0) ModelWrite(F, Off + Done, Buf + Done, W);
                    Done += W;
                    break;
                }
                ModelWrite(F, Off + Done, Buf + Done, W);
                Done += W;
            }
            free(Buf);
            Cnt[2]++;
        } else if (Kind < 62) {
            Node *F = RandFile();
            if (!F) continue;
            FAT_ENTRY FE;
            if (!Resolve(&Vol, F, &FE)) { CHECK(0, "resolve file"); continue; }
            uint32_t NewSize = RandN(4) == 0 ? 0 : RandN((uint32_t)F->Size + 1000);
            int R = FatTruncate(&Vol, &FE, NewSize);
            if ((R == FAT_W_NOSPACE || R == FAT_W_IO) && NewSize > F->Size) {
                FAT_ENTRY Now;
                if (Resolve(&Vol, F, &Now) && Now.Size >= F->Size) {
                    F->Data = realloc(F->Data, Now.Size ? Now.Size : 1);
                    memset(F->Data + F->Size, 0, Now.Size - F->Size);
                    F->Size = Now.Size;
                }
                Cnt[8]++;
                continue;
            }
            CHECK(R == FAT_W_OK, "truncate '%s' %zu -> %u r=%d", F->Name, F->Size, NewSize, R);
            if (R == FAT_W_OK) {
                if (NewSize < F->Size) { F->Size = NewSize; }
                else if (NewSize > F->Size) { F->Data = realloc(F->Data, NewSize); memset(F->Data + F->Size, 0, NewSize - F->Size); F->Size = NewSize; }
            }
            Cnt[3]++;
        } else if (Kind < 74) {
            Node *F = RandFile();
            if (!F) continue;
            FAT_ENTRY FE;
            if (!Resolve(&Vol, F, &FE)) { CHECK(0, "resolve file"); continue; }
            int R = FatRemove(&Vol, &FE);
            CHECK(R == FAT_W_OK, "remove '%s' -> %d", F->Name, R);
            if (R == FAT_W_OK) { Detach(F); free(F->Data); free(F); }
            Cnt[4]++;
        } else if (Kind < 80) {
            Node *D = RandDir();
            if (!D->Parent) continue;
            FAT_ENTRY DE;
            if (!Resolve(&Vol, D, &DE)) { CHECK(0, "resolve dir"); continue; }
            int R = FatRemove(&Vol, &DE);
            if (D->NKids > 0) CHECK(R == FAT_W_NOTEMPTY, "rmdir nonempty '%s' -> %d", D->Name, R);
            else { CHECK(R == FAT_W_OK, "rmdir '%s' -> %d", D->Name, R); if (R == FAT_W_OK) { Detach(D); free(D); } }
            Cnt[5]++;
        } else {
            Node *Src = RandN(3) == 0 ? RandDir() : RandFile();
            if (!Src || !Src->Parent) continue;
            Node *Dst = RandDir();
            int NameKind = RandN(6);
            if (NameKind < 3) {
                RandName(Name);
            } else if (NameKind < 5) {
                strcpy(Name, Src->Name);
            } else {
                strcpy(Name, Src->Name);
                for (char *p = Name; *p; p++) *p = RandN(2) ? toupper((unsigned char)*p) : tolower((unsigned char)*p);
            }
            if (Src->IsDir && IsAncestor(Src, Dst)) continue;
            FAT_ENTRY SE, DE, Out;
            if (!Resolve(&Vol, Src, &SE) || !Resolve(&Vol, Dst, &DE)) { CHECK(0, "resolve rename"); continue; }
            Node *Ex = FindKid(Dst, Name);
            int R = FatRename(&Vol, &SE, &DE, Name, &Out);
            if (R == FAT_W_NOSPACE) { Cnt[9]++; continue; }
            if (Ex && Ex != Src) CHECK(R == FAT_W_EXISTS, "rename onto existing '%s' -> %d", Name, R);
            else {
                CHECK(R == FAT_W_OK, "rename '%s' -> '%s' r=%d", Src->Name, Name, R);
                if (R == FAT_W_OK) { Detach(Src); Src->Parent = Dst; strcpy(Src->Name, Name); Dst->Kids = realloc(Dst->Kids, sizeof(Node *) * (Dst->NKids + 1)); Dst->Kids[Dst->NKids++] = Src; }
            }
            Cnt[6]++;
        }

        if (getenv("FAULT") && Writes >= FailAfter) { printf("fault reached at op %d\n", Op); return 0; }
        if (Op % 40 == 39) VerifyTree(&Vol, Root, &RootEntry, "periodic");
    }

    FatSync(&Vol);
    VerifyTree(&Vol, Root, &RootEntry, "final");

    FAT_VOLUME V2;
    fflush(Img);
    if (!Mount(&V2, Start)) { printf("remount failed\n"); return 1; }
    printf("remount: free=%u (cached %u)\n", V2.FreeCount, Vol.FreeCount);
    CHECK(V2.FreeCount == Vol.FreeCount, "free count differs after remount");
    VerifyTree(&V2, Root, &RootEntry, "remount");

    DumpModel(Root, argv[4]);
    printf("nospace events: trunc=%d create=%d\n", Cnt[8], Cnt[9]);
    printf("ops: create=%d mkdir=%d write=%d trunc=%d rm=%d rmdir=%d rename=%d failures=%d\n", Cnt[0], Cnt[1], Cnt[2], Cnt[3], Cnt[4], Cnt[5], Cnt[6], Failures);
    fclose(Img);
    return Failures ? 1 : 0;
}
