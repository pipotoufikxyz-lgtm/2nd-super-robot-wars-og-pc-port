/* cellGameDeleteGameData on real folders. CMake: game_delete.
 * Usage: test_game_delete <empty scratch folder> */
#include "../cellGame.c"
uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
const char* ppu_vfs_root = ".";
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
ps3_guest_caller_fn g_ps3_guest_caller;

static int failures;
#define CHECK(e) do { if (!(e)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #e); failures++; } } while (0)

static char s_game[1024];
static void put(const char* rel, const void* data, size_t n)
{
    char p[1200]; snprintf(p, sizeof p, "%s/%s", s_game, rel);
    char d[1200]; strcpy(d, p); *strrchr(d, '/') = 0; ensure_dirs(d);
    FILE* f = fopen(p, "wb"); fwrite(data, 1, n, f); fclose(f);
}
static int exists(const char* rel) { char p[1200]; struct stat st; snprintf(p, sizeof p, "%s/%s", s_game, rel); return stat(p, &st) == 0; }
static s32 del(const char* name) { strcpy((char*)vm_base + 0x100, name); return cellGameDeleteGameData((void*)0x100); }
/* a PARAM.SFO that holds only CATEGORY */
static void sfo(const char* dir, const char* cat)
{
    uint8_t b[52] = { 0, 'P', 'S', 'F', 1, 1, 0, 0, 36, 0, 0, 0, 48, 0, 0, 0, 1, 0, 0, 0,
                      0, 0, 4, 2, 3, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0 };
    char p[200];
    memcpy(b + 36, "CATEGORY", 9); memcpy(b + 48, cat, strlen(cat) + 1);
    snprintf(p, sizeof p, "%s/PARAM.SFO", dir); put(p, b, sizeof b);
}

int main(int argc, char** argv)
{
    if (argc != 2) return 90;
    vm_base = calloc(1, 65536);
    snprintf(s_game, sizeof s_game, "%s/dev_hdd0/game", argv[1]);
    cellGame_set_content_path(s_game);
    put("../outside/keep", "x", 1);
    sfo("DATA00000", "GD"); put("DATA00000/USRDIR/a/b.bin", "x", 1);
    sfo("GAME00000", "HG"); put("NOSFO0000/x", "x", 1);
    sfo("DISC00000", "GD"); put("DISC00000/in/PS3_DISC.SFB", "x", 1);

    CHECK(cellGameDeleteGameData(NULL) == CELL_GAME_ERROR_PARAM);
    static const char* const bad[] = { "", ".", "..", "../outside", "..\\outside", "DATA00000/..", "/etc", "C:", "C:\\Windows",
                                       "DATA00000/USRDIR", "DATA00000.", "DATA00000 ", "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) CHECK(del(bad[i]) == CELL_GAME_ERROR_PARAM);
    CHECK(del("NOTHERE00") == CELL_GAME_ERROR_NOTFOUND);
    CHECK(del("GAME00000") == CELL_GAME_ERROR_NOTSUPPORTED && exists("GAME00000/PARAM.SFO"));
    CHECK(del("NOSFO0000") == CELL_GAME_ERROR_NOTSUPPORTED && exists("NOSFO0000/x"));
    CHECK(del("DISC00000") == CELL_GAME_ERROR_ACCESS_ERROR && exists("DISC00000/PARAM.SFO") && exists("DISC00000/in/PS3_DISC.SFB"));
    CHECK(exists("DATA00000/USRDIR/a/b.bin"));
    CHECK(del("DATA00000") == CELL_OK && !exists("DATA00000"));
    CHECK(del("DATA00000") == CELL_GAME_ERROR_NOTFOUND);
    CHECK(exists("../outside/keep"));
    if (failures) return 1;
    puts("PASS: only game data is deleted, whole; bad names, games and disc trees are refused");
    return 0;
}
