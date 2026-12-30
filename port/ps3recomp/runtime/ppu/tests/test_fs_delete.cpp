/* cellFsRmdir / cellFsUnlink may only delete inside the port's own folders.
 * Every refusal is tried on a real object that must still be there afterwards.
 * CMake: fs_delete. Usage: test_fs_delete <empty scratch folder> */
#include "ppu_fs.cpp"
#include <filesystem>
#include <fstream>
namespace fs = std::filesystem;

extern "C" {
uint8_t* vm_base;
uint32_t ppu_vm_size;
const char* edat_resolve(const char*, char*, size_t) { abort(); }
const char* edat_resolve_plain(const char*, char*, size_t) { abort(); }
uint64_t vm_read64(uint64_t) { abort(); }
void vm_write32(uint64_t, uint32_t) { abort(); }
void vm_write64(uint64_t, uint64_t) { abort(); }
void ppu_guest_caller(char*, size_t) { abort(); }
void ydkj_host_bt(const char*) { abort(); }
void ps3_vfs_ps3game_fallback(char*, size_t) {}
ps3_guest_caller_fn g_ps3_guest_caller;
void ps3_hle_register_ctx(uint32_t, const char*, void (*)(ppu_context*)) {}
}

static int failures;
#define CHECK(e) do { if (!(e)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #e); failures++; } } while (0)

static uint32_t call(void (*fn)(ppu_context*), const std::string& path)
{
    ppu_context ctx{};
    strcpy((char*)vm_base + 256, path.c_str());
    ctx.gpr[3] = 256; fn(&ctx);
    return (uint32_t)ctx.gpr[3];
}
static void put(const fs::path& p) { fs::create_directories(p.parent_path()); std::ofstream(p) << "keep"; }
static void env(const char* n, const std::string& v)
{
#ifdef _WIN32
    _putenv_s(n, v.c_str());
#else
    setenv(n, v.c_str(), 1);
#endif
}
/* A folder link. On Windows a junction, which needs no privilege. */
static bool link_dir(const fs::path& target, const fs::path& link)
{
#ifdef _WIN32
    const std::string c = "mklink /J \"" + link.string() + "\" \"" + target.string() + "\" >nul 2>&1";
    return system(c.c_str()) == 0;
#else
    return symlink(target.c_str(), link.c_str()) == 0;
#endif
}

int main(int argc, char** argv)
{
    if (argc != 2) return 90;
    const fs::path top = fs::absolute(argv[1]), disc = top / "disc", hdd0 = top / "run/dev_hdd0", hdd1 = top / "run/dev_hdd1",
                   other = top / "other";
    static uint8_t memory[8192];
    vm_base = memory; ppu_vm_size = sizeof memory;
    put(disc / "PS3_DISC.SFB"); put(disc / "PS3_GAME/USRDIR/data.bin"); fs::create_directories(disc / "PS3_GAME/EMPTY");
    put(other / "file"); fs::create_directories(other / "empty");
    put(hdd0 / "game/X/file"); fs::create_directories(hdd0 / "game/X/empty"); put(hdd1 / "cache/file");
    static std::string root = disc.string();
    ppu_vfs_root = root.c_str();
    env("PS3_VFS_ROOT", root); env("PS3_HDD0_ROOT", hdd0.string()); env("PS3_HDD1_ROOT", hdd1.string()); env("PS3_GAMEDATA_ROOT", (top / "run").string());

    /* what must work */
    CHECK(call(cellFsRmdir, "/dev_hdd0/game/X") == (uint32_t)CELL_ENOTEMPTY && fs::exists(hdd0 / "game/X/file"));
    CHECK(call(cellFsRmdir, "/dev_hdd0/game/X/file") == (uint32_t)CELL_ENOTDIR && fs::exists(hdd0 / "game/X/file"));
    CHECK(call(cellFsUnlink, "/dev_hdd0/game/X/empty") == (uint32_t)CELL_EISDIR && fs::exists(hdd0 / "game/X/empty"));
    CHECK(call(cellFsRmdir, "/dev_hdd0/game/X/nothing") == (uint32_t)CELL_ENOENT);
    CHECK(call(cellFsRmdir, "/dev_hdd0/game/X/empty/") == CELL_OK && !fs::exists(hdd0 / "game/X/empty"));
    CHECK(call(cellFsUnlink, "/dev_hdd1/cache/file") == CELL_OK && !fs::exists(hdd1 / "cache/file"));

    /* the disc, through every mount that leads to it */
    const char* const mounts[] = { "/dev_bdvd/", "/app_home/", "/dev_usb000/", "/host_root/", "/", "" };
    for (const char* m : mounts) {
        CHECK(call(cellFsUnlink, std::string(m) + "PS3_GAME/USRDIR/data.bin") == (uint32_t)CELL_EPERM);
        CHECK(call(cellFsRmdir, std::string(m) + "PS3_GAME/EMPTY") == (uint32_t)CELL_EPERM);
        CHECK(call(cellFsUnlink, std::string(m) + "PS3_DISC.SFB") == (uint32_t)CELL_EPERM);
    }
    /* "..", in every spelling, and absolute host paths */
    const std::string bad_f[] = { "/dev_hdd0/../../other/file", "/dev_hdd0/game/X/../../../../other/file", "/dev_hdd0/..\\..\\other\\file",
        "/dev_hdd0/game\\..\\..\\..\\other/file", (other / "file").string(), (other / "file").generic_string(), "\\\\?\\" + (other / "file").string(),
        "/dev_hdd0/" + (other / "file").generic_string(), "/dev_hdd0/../../disc/PS3_GAME/USRDIR/data.bin", "/dev_hdd0/game/X/file:stream", "" };
    for (const auto& p : bad_f) CHECK(call(cellFsUnlink, p) == (uint32_t)CELL_EPERM);
    const std::string bad_d[] = { "/dev_hdd0/../../other/empty", "/dev_hdd0/..", "/dev_hdd0/..\\..\\other\\empty", (other / "empty").string(),
        "/dev_hdd0/../../disc/PS3_GAME/EMPTY" };
    for (const auto& p : bad_d) CHECK(call(cellFsRmdir, p) == (uint32_t)CELL_EPERM);
    /* the roots themselves, although dev_hdd0 and dev_hdd1 lie in the third; hdd1 is empty by now */
    fs::remove(hdd1 / "cache");
    CHECK(call(cellFsRmdir, "/dev_hdd0/") == (uint32_t)CELL_EPERM);
    CHECK(call(cellFsRmdir, "/dev_hdd1/") == (uint32_t)CELL_EPERM && fs::exists(hdd1));
    call(cellFsUnlink, "/dev_hdd0/.. /.. /other/file"); call(cellFsUnlink, "/dev_hdd0/.../.../other/file");

    /* links: out of the folder, into the disc, and the link object itself */
    const bool l1 = link_dir(other, hdd0 / "game/out"), l2 = link_dir(disc, hdd0 / "game/disc"), l3 = link_dir(other / "empty", hdd0 / "game/toempty");
    CHECK(l1 && l2 && l3);
    CHECK(call(cellFsUnlink, "/dev_hdd0/game/out/file") == (uint32_t)CELL_EPERM);
    CHECK(call(cellFsRmdir, "/dev_hdd0/game/out/empty") == (uint32_t)CELL_EPERM);
    CHECK(call(cellFsUnlink, "/dev_hdd0/game/disc/PS3_GAME/USRDIR/data.bin") == (uint32_t)CELL_EPERM);
    CHECK(call(cellFsRmdir, "/dev_hdd0/game/disc/PS3_GAME/EMPTY") == (uint32_t)CELL_EPERM);
    CHECK(call(cellFsRmdir, "/dev_hdd0/game/toempty") == (uint32_t)CELL_EPERM && fs::exists(hdd0 / "game/toempty"));

    /* whole trees: one link inside, and nothing of it goes */
    put(hdd0 / "game/TREE/a/file"); CHECK(link_dir(other, hdd0 / "game/TREE/z"));
    const std::string game = (hdd0 / "game").string();
    CHECK(ps3_delete_tree(game.c_str(), "TREE", 31) == PS3_DELETE_REFUSED && fs::exists(hdd0 / "game/TREE/a/file"));
    CHECK(ps3_delete_tree(game.c_str(), "out", 31) == PS3_DELETE_REFUSED);
    CHECK(ps3_delete_tree(game.c_str(), "..", 31) == PS3_DELETE_REFUSED);
    CHECK(ps3_delete_tree((disc / "PS3_GAME").string().c_str(), "USRDIR", 31) == PS3_DELETE_REFUSED);
    CHECK(ps3_delete_tree(game.c_str(), "X", 31) == PS3_DELETE_OK && !fs::exists(hdd0 / "game/X"));

    /* a root that points at the disc, and no roots at all */
    env("PS3_GAMEDATA_ROOT", root);
    CHECK(call(cellFsUnlink, "/dev_bdvd/PS3_GAME/USRDIR/data.bin") == (uint32_t)CELL_EPERM);
    env("PS3_GAMEDATA_ROOT", ""); env("PS3_HDD0_ROOT", ""); env("PS3_HDD1_ROOT", "");
    CHECK(ps3_delete_file((other / "file").string().c_str()) == PS3_DELETE_REFUSED);

    CHECK(fs::exists(other / "file") && fs::exists(other / "empty") && fs::exists(hdd0) && fs::exists(disc / "PS3_DISC.SFB") &&
          fs::exists(disc / "PS3_GAME/USRDIR/data.bin") && fs::exists(disc / "PS3_GAME/EMPTY"));
    /* take the links away again, so that cleaning up the scratch folder cannot follow them */
    for (const char* l : { "game/out", "game/disc", "game/toempty", "game/TREE/z" }) fs::remove(hdd0 / l);
    if (failures) return 1;
    puts("PASS: deletes work in the port's folders; the disc, '..', absolute paths and links are refused");
    return 0;
}
