/* sceNpTrophy reads the title's set from TROPHY.TRP and writes what the title
 * reads big-endian. Makes a small pack of its own; with a path as argument it
 * prints and checks a real one instead: test_trophy_set <TROPHY.TRP> */
#include "../sceNpTrophy.c"

uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}

static const char* s_pack = "trophy_test.trp";
int cellfs_translate_path(const char* p, char* b, size_t n)
{
    if (strncmp(p, "/dev_bdvd/PS3_GAME/TROPDIR/", 27) != 0) return -1;
    snprintf(b, n, "%s", s_pack);
    return 0;
}

static u64 s_seen[8], s_nseen, s_partial;
static void on_status(u32 opd, u64 ctx, u64 status, u64 done, u64 total, u64 arg, u64 a, u64 b, u64 c)
{
    (void)a; (void)b; (void)c;
    if (opd != 0x300 || ctx != 1 || arg != 0xCAFE || done != total) s_partial++;
    if (s_nseen < 8) s_seen[s_nseen++] = status;
}
ps3_guest_caller_fn g_ps3_guest_caller = on_status;
s32 cellSysutilQueueGuestCallbackArgs(u32 opd, const u64 a[8])
{
    on_status(opd, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
    return 0;
}

static int fails;
#define CHECK(c, ...) do { const int ok_ = (c); printf(ok_ ? "[PASS] " : "[FAIL] "); \
    printf(__VA_ARGS__); putchar('\n'); fails += !ok_; } while (0)
#define ERR(e) ((s32)SCE_NP_TROPHY_ERROR_##e)
#define P(ea) ((void*)(uintptr_t)(ea))
enum { CTX = 0x200, HND = 0x204, SPACE = 0x208, PLAT = 0x210, SIZE = 0x214, DET = 0x1000, DAT = 0x2000, BUF = 0x10000 };

static void put(u8* p, u64 v, int n) { while (n--) { p[n] = (u8)v; v >>= 8; } }

static void make_pack(void)
{
    static const char xml[] =
        "<trophyconf version=\"1.1\">\r\n <title-name>Set &amp; Co</title-name>\r\n"
        " <title-detail>All of it</title-detail>\r\n"
        " <trophy id=\"000\" hidden=\"yes\" ttype=\"P\" pid=\"-1\">\r\n  <name>Top</name>\r\n  <detail>D0</detail>\r\n </trophy>\r\n"
        " <trophy id=\"001\" hidden=\"no\" ttype=\"G\" pid=\"000\">\r\n  <name>One</name>\r\n  <detail>D1</detail>\r\n </trophy>\r\n"
        " <trophy id=\"002\" hidden=\"yes\" ttype=\"B\" pid=\"000\">\r\n  <name>Two</name>\r\n  <detail>D2</detail>\r\n </trophy>\r\n"
        " <trophy id=\"003\" hidden=\"no\" ttype=\"S\" pid=\"-1\"/>\r\n</trophyconf>\r\n";
    static const struct { const char *name, *data; u32 size; } file[] = {
        { "TROP.SFM", xml, sizeof(xml) - 1 }, { "ICON0.PNG", "game icon", 9 }, { "TROP001.PNG", "one", 3 } };
    u8 h[64 * 4] = {0};
    u32 off = sizeof(h);
    put(h, 0xDCA24D00u, 4); put(h + 4, 1, 4); put(h + 16, 3, 4); put(h + 20, 64, 4);
    for (int i = 0; i < 3; i++) {
        u8* e = h + 64 + 64 * i;
        strcpy((char*)e, file[i].name);
        put(e + 32, off, 8); put(e + 40, file[i].size, 8);
        off += file[i].size;
    }
    put(h + 8, off, 8);
    FILE* f = fopen(s_pack, "wb");
    if (!f) { perror(s_pack); exit(1); }
    fwrite(h, 1, sizeof(h), f);
    for (int i = 0; i < 3; i++) fwrite(file[i].data, 1, file[i].size, f);
    fclose(f);
}

static void start(void)
{
    s_nseen = s_partial = 0;
    sceNpTrophyInit(NULL, 0, 0, 0);
    sceNpTrophyCreateContext(P(CTX), P(0x100), NULL, 0);
    sceNpTrophyCreateHandle(P(HND));
}

int main(int argc, char** argv)
{
    const int real = argc > 1;
    vm_base = calloc(1, 0x100000);
    strcpy((char*)vm_base + 0x400, "trophy_test_data");
    sceNpTrophySetStoragePath(P(0x400));
    memcpy(vm_base + 0x100, "NPWR01565", 9);
    remove("trophy_test_data/NPWR01565.json");
    if (real) s_pack = argv[1]; else make_pack();

    start();
    TrophyContext* c = &s_contexts[1];
    CHECK(c->set != NULL, "the pack is found");
    if (!c->set) return 1;
    CHECK(sceNpTrophyGetRequiredDiskSpace(1, 1, P(SPACE), 0) == 0 && vm_read64(SPACE) == c->set->space,
          "space 0x%llx", (unsigned long long)vm_read64(SPACE));
    CHECK(sceNpTrophyGetGameInfo(1, 1, P(DET), P(DAT)) == ERR(CONTEXT_NOT_REGISTERED), "nothing before registration");
    CHECK(sceNpTrophyRegisterContext(1, 1, 0x300, 0xCAFE, 1) == 0 && s_nseen == 5 && !s_partial &&
          s_seen[0] == 1 && s_seen[1] == 5 && s_seen[2] == 6 && s_seen[3] == 7 && s_seen[4] == 8,
          "first boot: not installed, then setup, progress, finalize, complete");
    CHECK(sceNpTrophyGetGameInfo(1, 1, P(DET), P(DAT)) == 0, "game info");
    printf("    %u trophies: %u P, %u G, %u S, %u B; \"%s\" / \"%s\"\n", vm_read32(DET), vm_read32(DET + 4),
           vm_read32(DET + 8), vm_read32(DET + 12), vm_read32(DET + 16), vm_base + DET + 20, vm_base + DET + 148);

    if (real) {
        for (s32 i = 0; i < (s32)c->total_trophies; i++) {
            const TrophyDef* d = &c->set->def[i];
            printf("    %02d grade %u hidden %d pid %d \"%s\" / \"%s\"\n", i, d->grade, d->hidden, d->platinum, d->name, d->detail);
        }
    } else {
        CHECK(vm_read32(DET) == 4 && vm_read32(DET + 4) == 1 && vm_read32(DET + 8) == 1 && vm_read32(DET + 12) == 1 &&
              vm_read32(DET + 16) == 1 && !strcmp((char*)vm_base + DET + 20, "Set & Co"), "counts by grade, big-endian, and the title");
        CHECK(sceNpTrophyGetTrophyInfo(1, 1, 1, P(DET), P(DAT)) == 0 && vm_read32(DET) == 1 && vm_read32(DET + 4) == 2 &&
              !strcmp((char*)vm_base + DET + 8, "One") && !strcmp((char*)vm_base + DET + 136, "D1") && !vm_base[DET + 1160] &&
              vm_read64(DAT) == 0 && vm_read32(DAT + 8) == 1 && !vm_base[DAT + 12], "a locked trophy");
        CHECK(sceNpTrophyGetTrophyInfo(1, 1, 2, P(DET), NULL) == ERR(HIDDEN), "a hidden one stays hidden");
        CHECK(sceNpTrophyGetTrophyInfo(1, 1, 4, P(DET), NULL) == ERR(INVALID_TROPHY_ID), "no fifth one");
        CHECK(sceNpTrophyGetTrophyIcon(1, 1, 1, NULL, P(SIZE)) == ERR(LOCKED), "no icon while locked");
        CHECK(sceNpTrophyUnlockTrophy(1, 1, 0, P(PLAT)) == ERR(CANNOT_UNLOCK_PLATINUM), "platinum cannot be asked for");
        CHECK(sceNpTrophyUnlockTrophy(1, 1, 1, P(PLAT)) == 0 && vm_read32(PLAT) == 0xFFFFFFFFu, "unlock, no platinum yet");
        CHECK(sceNpTrophyUnlockTrophy(1, 1, 1, P(PLAT)) == ERR(ALREADY_UNLOCKED), "once only");
        vm_write32(SIZE, 0);
        CHECK(sceNpTrophyGetTrophyIcon(1, 1, 1, NULL, P(SIZE)) == 0 && vm_read32(SIZE) == 3, "icon size");
        CHECK(sceNpTrophyGetTrophyIcon(1, 1, 1, P(BUF), P(SIZE)) == 0 && !memcmp(vm_base + BUF, "one", 4), "icon");
        CHECK(sceNpTrophyUnlockTrophy(1, 1, 2, P(PLAT)) == 0 && vm_read32(PLAT) == 0, "the last one brings the platinum");
        CHECK(sceNpTrophyGetTrophyInfo(1, 1, 2, P(DET), P(DAT)) == 0 && vm_base[DET + 1160] == 1 && vm_base[DAT + 12] == 1 &&
              vm_read64(DAT) > UNIX_EPOCH_TICK, "the hidden one shows after its unlock");
    }
    vm_write32(SIZE, 0x80000);
    CHECK(sceNpTrophyGetGameIcon(1, 1, P(BUF), P(SIZE)) == 0 && vm_base[BUF] && vm_read32(SIZE) > 8, "game icon, %u bytes", vm_read32(SIZE));
    CHECK(sceNpTrophyAbortHandle(1) == 0 && sceNpTrophyGetGameInfo(1, 1, P(DET), NULL) == ERR(ABORT), "aborted handle");
    CHECK(sceNpTrophyDestroyHandle(1) == 0 && sceNpTrophyDestroyContext(1) == 0 && sceNpTrophyTerm() == 0, "end");

    start();
    CHECK(sceNpTrophyGetRequiredDiskSpace(1, 1, P(SPACE), 0) == 0 && vm_read64(SPACE) == 0, "second boot: no space needed");
    CHECK(sceNpTrophyRegisterContext(1, 1, 0x300, 0xCAFE, 1) == 0 && s_seen[0] == 3, "second boot: installed");
    sceNpTrophyGetGameInfo(1, 1, NULL, P(DAT));
    CHECK(vm_read32(DAT) == (real ? 0u : 3u), "%u still unlocked", vm_read32(DAT));
    sceNpTrophyTerm();
    remove("trophy_test_data/NPWR01565.json");
#ifdef _WIN32
    _rmdir("trophy_test_data");
#else
    rmdir("trophy_test_data");
#endif
    if (!real) remove(s_pack);
    printf(fails ? "FAIL: %d\n" : "PASS\n", fails);
    return fails != 0;
}
