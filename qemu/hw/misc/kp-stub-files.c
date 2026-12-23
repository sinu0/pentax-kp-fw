/*
 * Files: FatFileSystemWrapper serves host files instead of FAT volumes on the NAND
 * (port of emu/soc/stubs/files.py; the firmware side is described there).
 *
 * Host directories:
 *   A:, B:, E:  <root>/res/A, B, E (root: the directory of -kernel main.bin). The first write to a
 *               drive copies it to a temporary directory and continues there: the resources never change.
 *   others      an empty temporary directory (C: as an inserted card without files).
 * Names are matched without regard to case; file times are fixed: the day kp-rtc starts at (2026-01-01).
 * Log lines on stderr: `files: open B:\LogData.bin (read) -> 0, 256 bytes`, failed opens, changes.
 * C: is the machine property `sdcard=DIR`, served in place (as `--set sdcard=DIR` in the Python emulator).
 * Free space on C: 512 MB that never run out, until QOM /machine/kp-files free-kb is set: then writes use it up, deleting a file gives it back; a write that does not fit
 * fails and writes nothing (error FAILED: [G], the KP's code for a full card is not known).
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "system/reset.h"
#include "kp-hook.h"

/* FatFileSystemWrapper methods: (this, ...) -> 1 ok / 0 failed, error code in this+8 */
#define OPEN 0x4041EC34        /* (path, mode, &handle) */
#define CLOSE 0x4041ED18       /* (handle) */
#define READ 0x4041ED68        /* (handle, buf, size); a short read at the end of the file is ok */
#define WRITE 0x4041EDF4       /* (handle, buf, size) */
#define SEEK 0x4041EE78        /* (handle, offset, whence) */
#define TELL 0x4041FDC8        /* (handle, &position) */
#define DELETE 0x4041EF00      /* (path) */
#define MKDIR 0x4041EF7C       /* (path); an existing directory is ok */
#define GET_ATTR 0x4041F0CC    /* (path, &attributes) */
#define CAPACITY 0x4041F49C    /* (drive, &cluster bytes, &clusters, &free clusters) */
#define CAPACITY_2 0x4041F568  /* the same method through the second base class: this is 4 higher */
#define STAT_PATH 0x4041F1D0   /* (path, record) */
#define STAT_HANDLE 0x4041F334 /* (handle, record) */
#define FIND_FIRST 0x4041F6E4  /* (record, "dir\pattern", search) */
#define FIND_NEXT 0x4041F644   /* (record, search) */
#define FIND_CLOSE 0x4041FAF4  /* (search) */
#define SD_OPEN 0x404DA208     /* SdMemoryDriver open (driver): +0x31 initialized, +0x36 card kind (1 SD) */
#define MOVIE_READ 0x40320DC4  /* H264ContentsReadService::EventStreamDataRead: one GOP and its sound, in the file task */
#define SLEEP 0x4074036C       /* (ms): the calling task sleeps */
#define MOVIE_READ_MS 100      /* [G] a GOP is up to 1.5 MB */
#define MEDIA_SERVICE 0x41002704  /* MediaConnectionService*: +0xc drive table (24 bytes, letter at +4), +0x18 count */

enum { OK = 0, BAD_HANDLE = 2, FAILED = 4, NOT_FOUND = 5 };
#define ATTR_DIR 0x10
#define ATTR_FILE 0x20
/* The clock's day (kp-rtc does not run): a date-named folder is reused only when its FAT date is the clock's day
 * (DcfDirectoryNameService::GetDirectoryType 0x4048022c); 2017 made every shot open a new folder. */
#define FAT_DATE ((2026 - 1980) << 9 | 1 << 5 | 1)
/* shortcut: the drives other than C: are a fixed 1 GB volume, half free. */
#define CLUSTER_BYTES 0x8000
#define CLUSTERS 0x8000
#define FREE_CLUSTERS 0x4000
#define HANDLES 64
#define PATH 260

static const int modes[] = {  /* FileSystemService open mode -> host flags */
    O_WRONLY | O_CREAT, O_RDONLY, O_RDWR, O_RDWR | O_APPEND, O_WRONLY | O_TRUNC,
};
static const char *const mode_names[] = { "create", "read", "read/write", "append", "truncate" };

typedef struct Find {
    char letter;
    char *dir;
    GPtrArray *names;  /* still to report */
} Find;

static struct {
    char *res;          /* <root>/res */
    char *tmp;
    char *sdcard;       /* host directory served as C: (in place); NULL: an empty temporary one */
    char *roots[26];    /* drive -> host directory; NULL: not looked up yet */
    bool none[26];      /* the drive has no directory */
    bool copied[26];
    int fd[HANDLES];    /* -1: free */
    char fd_letter[HANDLES];
    GHashTable *finds;  /* search address -> Find */
    bool limited;       /* free_kb was set */
    uint32_t free_kb;   /* of C: */
    int64_t spent;      /* bytes C: grew by since free_kb was set */
} fs;

static bool is_resource(char l)
{
    return l == 'A' || l == 'B' || l == 'E';
}

static const char *root(char letter, bool write)
{
    int i = letter - 'A';

    if (i < 0 || i >= 26) {
        return NULL;
    }
    if (!fs.roots[i] && !fs.none[i]) {
        if (is_resource(letter)) {
            fs.roots[i] = g_strdup_printf("%s/%c", fs.res, letter);
            fs.none[i] = !g_file_test(fs.roots[i], G_FILE_TEST_IS_DIR);
        } else if (letter == 'C' && fs.sdcard) {
            fs.roots[i] = g_strdup(fs.sdcard);
        } else {
            fs.roots[i] = g_strdup_printf("%s/%c", fs.tmp, letter);
            g_mkdir(fs.roots[i], 0755);
        }
    }
    if (fs.none[i]) {
        return NULL;
    }
    if (write && is_resource(letter) && !fs.copied[i]) {
        char *copy = g_strdup_printf("%s/%c", fs.tmp, letter);
        const char *argv[] = { "cp", "-r", fs.roots[i], copy, NULL };

        if (!g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL)) {
            error_report("kp files: cannot copy %s", fs.roots[i]);
        }
        g_free(fs.roots[i]);
        fs.roots[i] = copy;
        fs.copied[i] = true;
    }
    return fs.roots[i];
}

/* The entry of dir that is `part` without regard to case (g_free), or NULL. */
static char *find_name(const char *dir, const char *part)
{
    GDir *d = g_dir_open(dir, 0, NULL);
    const char *name;
    char *found = NULL;

    while (d && !found && (name = g_dir_read_name(d))) {
        found = g_ascii_strcasecmp(name, part) ? NULL : g_strdup(name);
    }
    if (d) {
        g_dir_close(d);
    }
    return found;
}

/* `E:\Dir\Name.bin` -> host path (g_free) or NULL; *letter = drive. The last part need not exist. */
static char *host(const char *path, bool write, char *letter)
{
    g_auto(GStrv) parts = NULL;
    g_autoptr(GPtrArray) names = g_ptr_array_new();
    const char *top;
    char *here;

    *letter = g_ascii_toupper(path[0]);
    if (!path[0] || path[1] != ':' || !(top = root(*letter, write))) {
        return NULL;
    }
    parts = g_strsplit_set(path + 2, "\\/", -1);
    for (char **p = parts; *p; p++) {
        if (!strcmp(*p, "..")) {  /* a guest path must not leave its drive directory */
            return NULL;
        }
        if (**p && strcmp(*p, ".")) {
            g_ptr_array_add(names, *p);
        }
    }
    here = g_strdup(top);
    for (guint i = 0; i < names->len; i++) {
        const char *part = g_ptr_array_index(names, i);
        g_autofree char *exact = g_build_filename(here, part, NULL);
        bool exists = g_file_test(exact, G_FILE_TEST_EXISTS);
        g_autofree char *match = exists ? NULL : find_name(here, part);
        char *next;

        if (!exists && !match && i < names->len - 1) {
            g_free(here);
            return NULL;
        }
        next = match ? g_build_filename(here, match, NULL) : g_steal_pointer(&exact);
        g_free(here);
        here = next;
    }
    return here;
}

/* Store the error as the wrapper does: in this+8 and in its per-drive table. Returns the method's result. */
static bool done(ARMCPU *cpu, char letter, uint32_t error, uint32_t this)
{
    uint32_t service = kp_r32(cpu, MEDIA_SERVICE), table = kp_r32(cpu, service + 0xC);
    uint32_t count = kp_r32(cpu, service + 0x18);

    kp_w32(cpu, this + 8, error);
    for (uint32_t i = 0; i < count && i < 32; i++) {
        uint8_t l;

        kp_read(cpu, table + 24 * i + 4, &l, 1);
        if (letter && l == letter) {
            kp_w32(cpu, kp_r32(cpu, this + 0xC) + 4 * i, error);
        }
    }
    return kp_return(cpu, error == OK);
}

static bool fail(ARMCPU *cpu, char letter, uint32_t error)
{
    return done(cpu, letter, error, kp_arg(cpu, 0));
}

static void record(ARMCPU *cpu, uint32_t addr, const char *path)
{
    uint8_t rec[24] = { 0 };  /* name[13], attributes, date, time, 2 pad, size */
    g_autofree char *name = g_path_get_basename(path);
    struct stat st;
    bool dir = !stat(path, &st) && S_ISDIR(st.st_mode);

    strncpy((char *)rec, name, 12);
    rec[13] = dir ? ATTR_DIR : ATTR_FILE;
    stw_le_p(rec + 14, FAT_DATE);
    stl_le_p(rec + 20, dir ? 0 : st.st_size);
    kp_write(cpu, addr, rec, sizeof(rec));
}

static void guest_path(ARMCPU *cpu, int arg, char *buf)
{
    kp_cstr(cpu, kp_arg(cpu, arg), buf, PATH);
}

static int64_t card_left(void)
{
    return fs.limited ? fs.free_kb * 1024LL - fs.spent : (int64_t)FREE_CLUSTERS * CLUSTER_BYTES;
}

static void free_kb_get(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    uint32_t kb = MAX(card_left(), 0) / 1024;

    visit_type_uint32(v, name, &kb, errp);
}

static void free_kb_set(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    if (visit_type_uint32(v, name, &fs.free_kb, errp)) {
        fs.spent = 0;
        fs.limited = true;
    }
}

static bool op_open(ARMCPU *cpu, void *opaque)
{
    uint32_t mode = kp_arg(cpu, 2), out = kp_arg(cpu, 3);
    char name[PATH], letter;
    g_autofree char *path = NULL;
    struct stat st;
    int fd = -1, h;

    guest_path(cpu, 1, name);
    kp_w32(cpu, out, 0xFFFFFFFF);
    path = host(name, mode != 1, &letter);
    if (path && mode < ARRAY_SIZE(modes) && !(stat(path, &st) == 0 && S_ISDIR(st.st_mode))) {
        int64_t size = !stat(path, &st) && (modes[mode] & O_TRUNC) ? st.st_size : 0;

        fd = open(path, modes[mode], 0644);
        fs.spent -= fd >= 0 && letter == 'C' ? size : 0;
    }
    for (h = 0; h < HANDLES && fs.fd[h] >= 0; h++) {
    }
    if (fd < 0 || h == HANDLES) {
        kp_log("files: open %s (%s) failed: not found\n", name, mode < ARRAY_SIZE(modes) ? mode_names[mode] : "?");
        if (fd >= 0) {
            close(fd);
        }
        return fail(cpu, letter, NOT_FOUND);
    }
    fs.fd[h] = fd;
    fs.fd_letter[h] = letter;
    kp_w32(cpu, out, h);
    fstat(fd, &st);
    kp_log("files: open %s (%s) -> %d, %lld bytes\n", name, mode_names[mode], h, (long long)st.st_size);
    return fail(cpu, letter, OK);
}

/* The file of the handle in the second argument, or -1 (and the error is stored). */
static int handle_fd(ARMCPU *cpu, char *letter)
{
    uint32_t h = kp_arg(cpu, 1);

    *letter = h < HANDLES && fs.fd[h] >= 0 ? fs.fd_letter[h] : 0;
    return h < HANDLES ? fs.fd[h] : -1;
}

static bool op_close(ARMCPU *cpu, void *opaque)
{
    char letter;
    int fd = handle_fd(cpu, &letter);

    if (fd < 0) {
        return fail(cpu, letter, BAD_HANDLE);
    }
    close(fd);
    fs.fd[kp_arg(cpu, 1)] = -1;
    return fail(cpu, letter, OK);
}

static bool op_rw(ARMCPU *cpu, void *write)
{
    char letter;
    int fd = handle_fd(cpu, &letter);
    uint32_t size = kp_arg(cpu, 3);
    g_autofree uint8_t *buf = g_malloc(MAX(size, 1));
    ssize_t n;

    if (fd < 0) {
        return fail(cpu, letter, BAD_HANDLE);
    }
    if (write) {
        struct stat st;
        int64_t end = lseek(fd, 0, SEEK_CUR), grow;

        fstat(fd, &st);
        end = fcntl(fd, F_GETFL) & O_APPEND ? st.st_size : end;
        grow = MAX(end + size - st.st_size, 0);
        if (fs.limited && letter == 'C' && grow > card_left()) {
            kp_log("files: the card is full: %u bytes not written\n", size);
            return fail(cpu, letter, FAILED);
        }
        kp_read(cpu, kp_arg(cpu, 2), buf, size);
        n = qemu_write_full(fd, buf, size) == size ? (ssize_t)size : -1;   /* unsigned: -1 would read as success */
        fs.spent += letter == 'C' ? grow : 0;
    } else {
        n = read(fd, buf, size);
        if (n > 0) {
            kp_write(cpu, kp_arg(cpu, 2), buf, n);
        }
    }
    return fail(cpu, letter, n < 0 ? FAILED : OK);
}

static bool op_seek(ARMCPU *cpu, void *opaque)
{
    static const int whence[] = { SEEK_SET, SEEK_CUR, SEEK_END };
    char letter;
    int fd = handle_fd(cpu, &letter);
    uint32_t w = kp_arg(cpu, 3);

    if (fd < 0) {
        return fail(cpu, letter, BAD_HANDLE);
    }
    if (w >= ARRAY_SIZE(whence) || lseek(fd, (int32_t)kp_arg(cpu, 2), whence[w]) < 0) {
        return fail(cpu, letter, FAILED);
    }
    return fail(cpu, letter, OK);
}

static bool op_tell(ARMCPU *cpu, void *opaque)
{
    char letter;
    int fd = handle_fd(cpu, &letter);

    kp_w32(cpu, kp_arg(cpu, 2), 0);
    if (fd < 0) {
        return fail(cpu, letter, BAD_HANDLE);
    }
    kp_w32(cpu, kp_arg(cpu, 2), lseek(fd, 0, SEEK_CUR));
    return fail(cpu, letter, OK);
}

static bool op_delete(ARMCPU *cpu, void *opaque)
{
    char name[PATH], letter;
    g_autofree char *path = NULL;
    struct stat st;

    guest_path(cpu, 1, name);
    path = host(name, true, &letter);
    if (!path || stat(path, &st) || !S_ISREG(st.st_mode)) {
        return fail(cpu, letter, NOT_FOUND);
    }
    if (!unlink(path) && letter == 'C') {
        fs.spent -= st.st_size;
    }
    kp_log("files: delete %s\n", name);
    return fail(cpu, letter, OK);
}

static bool op_mkdir(ARMCPU *cpu, void *opaque)
{
    char name[PATH], letter;
    g_autofree char *path = NULL;

    guest_path(cpu, 1, name);
    path = host(name, true, &letter);
    if (!path || g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
        return fail(cpu, letter, NOT_FOUND);
    }
    if (!g_file_test(path, G_FILE_TEST_IS_DIR)) {
        g_mkdir(path, 0755);
        kp_log("files: mkdir %s\n", name);
    }
    return fail(cpu, letter, OK);
}

static bool op_get_attr(ARMCPU *cpu, void *opaque)
{
    char name[PATH], letter;
    g_autofree char *path = NULL;

    guest_path(cpu, 1, name);
    path = host(name, false, &letter);
    if (!path || !g_file_test(path, G_FILE_TEST_EXISTS)) {
        return fail(cpu, letter, NOT_FOUND);
    }
    kp_w32(cpu, kp_arg(cpu, 2), g_file_test(path, G_FILE_TEST_IS_DIR) ? ATTR_DIR : ATTR_FILE);
    return fail(cpu, letter, OK);
}

static bool op_capacity(ARMCPU *cpu, void *second_base)
{
    uint32_t this = kp_arg(cpu, 0) - (second_base ? 4 : 0), left = MAX(card_left(), 0) / CLUSTER_BYTES;
    char name[PATH], letter;

    guest_path(cpu, 1, name);
    letter = g_ascii_toupper(name[0]);
    if (!root(letter, false)) {
        return done(cpu, letter, NOT_FOUND, this);
    }
    kp_log("files: capacity of %c: asked, %u KB free\n", letter, (letter == 'C' ? left : FREE_CLUSTERS) * (CLUSTER_BYTES / 1024));
    kp_w32(cpu, kp_arg(cpu, 2), CLUSTER_BYTES);
    kp_w32(cpu, kp_arg(cpu, 3), letter == 'C' ? MAX(CLUSTERS, 2 * left) : CLUSTERS);
    kp_w32(cpu, kp_arg(cpu, 4), letter == 'C' ? left : FREE_CLUSTERS);
    return done(cpu, letter, OK, this);
}

static bool op_stat_path(ARMCPU *cpu, void *opaque)
{
    char name[PATH], letter;
    g_autofree char *path = NULL;

    guest_path(cpu, 1, name);
    path = host(name, false, &letter);
    if (!path || !g_file_test(path, G_FILE_TEST_EXISTS)) {
        return fail(cpu, letter, NOT_FOUND);
    }
    record(cpu, kp_arg(cpu, 2), path);
    return fail(cpu, letter, OK);
}

static bool op_stat_handle(ARMCPU *cpu, void *opaque)
{
    uint8_t rec[24] = { 0 };
    char letter;
    int fd = handle_fd(cpu, &letter);
    struct stat st;

    if (fd < 0) {
        return fail(cpu, letter, BAD_HANDLE);
    }
    fstat(fd, &st);
    rec[13] = ATTR_FILE;
    stw_le_p(rec + 14, FAT_DATE);
    stl_le_p(rec + 20, st.st_size);
    kp_write(cpu, kp_arg(cpu, 2), rec, sizeof(rec));
    return fail(cpu, letter, OK);
}

static void find_free(gpointer p)
{
    Find *f = p;

    g_free(f->dir);
    g_ptr_array_unref(f->names);
    g_free(f);
}

static gint by_name(gconstpointer a, gconstpointer b)
{
    return strcmp(*(char **)a, *(char **)b);
}

static bool next_found(ARMCPU *cpu, uint32_t search)
{
    Find *f = g_hash_table_lookup(fs.finds, GUINT_TO_POINTER(search));
    g_autofree char *path = NULL;

    if (!f || !f->names->len) {
        return fail(cpu, f ? f->letter : 0, NOT_FOUND);
    }
    path = g_build_filename(f->dir, g_ptr_array_index(f->names, 0), NULL);
    g_ptr_array_remove_index(f->names, 0);
    record(cpu, kp_arg(cpu, 1), path);
    return fail(cpu, f->letter, OK);
}

static bool op_find_first(ARMCPU *cpu, void *opaque)
{
    char arg[PATH + 1], letter, *pattern;
    g_autofree char *dir = NULL;
    g_autofree char *upper = NULL;
    Find *f;
    GDir *d;
    const char *name;

    guest_path(cpu, 2, arg);
    g_strdelimit(arg, "/", '\\');
    pattern = strrchr(arg, '\\');
    if (!pattern) {
        return fail(cpu, 0, NOT_FOUND);
    }
    *pattern++ = 0;
    upper = g_ascii_strup(strcmp(pattern, "*.*") ? pattern : "*", -1);
    strcat(arg, "\\");
    dir = host(arg, false, &letter);
    if (!dir || !g_file_test(dir, G_FILE_TEST_IS_DIR) || !(d = g_dir_open(dir, 0, NULL))) {
        return fail(cpu, letter, NOT_FOUND);
    }
    f = g_new0(Find, 1);
    f->letter = letter;
    f->dir = g_steal_pointer(&dir);
    f->names = g_ptr_array_new_with_free_func(g_free);
    /* shortcut: names longer than 8.3 are left out (the record has 12 characters). Make short names if a card needs them. */
    while ((name = g_dir_read_name(d))) {
        g_autofree char *u = g_ascii_strup(name, -1);

        if (strlen(name) <= 12 && g_pattern_match_simple(upper, u)) {
            g_ptr_array_add(f->names, g_strdup(name));
        }
    }
    g_dir_close(d);
    g_ptr_array_sort(f->names, by_name);
    g_hash_table_replace(fs.finds, GUINT_TO_POINTER(kp_arg(cpu, 3)), f);
    return next_found(cpu, kp_arg(cpu, 3));
}

static bool op_find_next(ARMCPU *cpu, void *opaque)
{
    return next_found(cpu, kp_arg(cpu, 2));
}

static bool op_find_close(ARMCPU *cpu, void *opaque)
{
    g_hash_table_remove(fs.finds, GUINT_TO_POINTER(kp_arg(cpu, 1)));
    return kp_return(cpu, 1);
}

static bool sd_open(ARMCPU *cpu, void *opaque)
{
    kp_w8(cpu, kp_arg(cpu, 0) + 0x31, 1);
    kp_w8(cpu, kp_arg(cpu, 0) + 0x36, 1);
    return false;
}

/*
 * The card takes a while to read a movie: the file task sleeps before each GOP. With no delay the third GOP arrives while the
 * first one's sound plays and before AudioService has queued the second one's, and the firmware then plays the third in
 * its place (FUN_406E494C sets the driver's next buffer whenever that is empty).
 */
static struct { bool asleep; uint32_t regs[4], lr; } movie_wait;

static bool movie_read(ARMCPU *cpu, void *opaque)
{
    CPUARMState *env = &cpu->env;

    movie_wait.asleep = !movie_wait.asleep;
    if (!movie_wait.asleep) {              /* back from SLEEP: run the function with its own arguments */
        memcpy(env->regs, movie_wait.regs, sizeof(movie_wait.regs));
        env->regs[14] = movie_wait.lr;
        return false;
    }
    memcpy(movie_wait.regs, env->regs, sizeof(movie_wait.regs));
    movie_wait.lr = env->regs[14];
    env->regs[0] = MOVIE_READ_MS;
    env->regs[14] = MOVIE_READ;
    return kp_jump(cpu, SLEEP);
}

static void movie_reset(void *opaque)
{
    movie_wait.asleep = false;
}

static bool unsupported(ARMCPU *cpu, void *what)
{
    char name[PATH];

    guest_path(cpu, 1, name);
    kp_log("files: %s is not implemented (%s): failed\n", (const char *)what, name);
    return fail(cpu, g_ascii_toupper(name[0]), FAILED);
}

static void remove_tmp(void)
{
    const char *argv[] = { "rm", "-rf", fs.tmp, NULL };

    g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
}

void kp_stub_files_init(const char *firmware_dir, const char *sdcard)
{
    static const struct { uint32_t addr; KpHookFn *fn; void *opaque; } hooks[] = {
        { OPEN, op_open }, { CLOSE, op_close }, { READ, op_rw }, { WRITE, op_rw, (void *)1 },
        { SEEK, op_seek }, { TELL, op_tell }, { DELETE, op_delete }, { MKDIR, op_mkdir },
        { GET_ATTR, op_get_attr }, { CAPACITY, op_capacity }, { CAPACITY_2, op_capacity, (void *)1 },
        { STAT_PATH, op_stat_path }, { STAT_HANDLE, op_stat_handle }, { FIND_FIRST, op_find_first },
        { FIND_NEXT, op_find_next }, { FIND_CLOSE, op_find_close }, { SD_OPEN, sd_open }, { MOVIE_READ, movie_read },
        { 0x4041F004, unsupported, (void *)"remove directory" }, { 0x4041F080, unsupported, (void *)"rename" },
        { 0x4041F14C, unsupported, (void *)"set attributes" }, { 0x4041FD68, unsupported, (void *)"set file time" },
    };

    Object *files;

    fs.sdcard = g_strdup(sdcard);
    fs.res = g_build_filename(firmware_dir, "res", NULL);
    fs.tmp = g_dir_make_tmp("kpemu-files-XXXXXX", NULL);
    if (!fs.tmp) {
        error_report("kp files: no temporary directory");
        exit(1);
    }
    atexit(remove_tmp);
    memset(fs.fd, -1, sizeof(fs.fd));
    fs.finds = g_hash_table_new_full(NULL, NULL, NULL, find_free);
    files = object_new("container");
    object_property_add_child(qdev_get_machine(), "kp-files", files);
    object_property_add(files, "free-kb", "uint32", free_kb_get, free_kb_set, NULL, NULL);
    qemu_register_reset(movie_reset, NULL);
    for (int i = 0; i < ARRAY_SIZE(hooks); i++) {
        kp_hook(hooks[i].addr, KP_DC, hooks[i].fn, hooks[i].opaque);
    }
}
