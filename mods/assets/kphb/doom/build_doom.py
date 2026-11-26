#!/usr/bin/env python3
"""Build real doomgeneric for Pentax KP (KPHB API v1 -> mods/assets/kphb/doom.kphb)."""
import concurrent.futures
import struct
import subprocess
import sys
from pathlib import Path

DOOM_DIR = Path(__file__).resolve().parent
KPHB_DIR = DOOM_DIR.parent
ROOT = KPHB_DIR.parents[2]
DG_SRC = ROOT / "ext/doomgeneric/doomgeneric"
INC_DIR = DOOM_DIR / "include"
BUILD_DIR = DOOM_DIR / "build"

KPHB_MAGIC = 0x4248504B
KPHB_API_VER = 1
LOAD_ADDR = 0x48000000
STACK_SIZE = 256 * 1024  # 256 KB task stack for Doom

DG_FILES = [
    "dummy.c", "am_map.c", "doomdef.c", "doomstat.c", "dstrings.c", "d_event.c",
    "d_items.c", "d_iwad.c", "d_loop.c", "d_main.c", "d_mode.c", "d_net.c",
    "f_finale.c", "f_wipe.c", "g_game.c", "hu_lib.c", "hu_stuff.c", "info.c",
    "i_cdmus.c", "i_endoom.c", "i_joystick.c", "i_scale.c", "i_sound.c",
    "i_system.c", "i_timer.c", "memio.c", "m_argv.c", "m_bbox.c", "m_cheat.c",
    "m_config.c", "m_controls.c", "m_fixed.c", "m_menu.c", "m_misc.c",
    "m_random.c", "p_ceilng.c", "p_doors.c", "p_enemy.c", "p_floor.c",
    "p_inter.c", "p_lights.c", "p_map.c", "p_maputl.c", "p_mobj.c", "p_plats.c",
    "p_pspr.c", "p_saveg.c", "p_setup.c", "p_sight.c", "p_spec.c", "p_switch.c",
    "p_telept.c", "p_tick.c", "p_user.c", "r_bsp.c", "r_data.c", "r_draw.c",
    "r_main.c", "r_plane.c", "r_segs.c", "r_sky.c", "r_things.c", "sha1.c",
    "sounds.c", "statdump.c", "st_lib.c", "st_stuff.c", "s_sound.c", "tables.c",
    "v_video.c", "wi_stuff.c", "w_checksum.c", "w_file.c", "w_main.c", "w_wad.c",
    "z_zone.c", "w_file_stdc.c", "i_input.c", "i_video.c", "doomgeneric.c",
]

HEADERS = {
    "SDL_mixer.h": "#pragma once\n",   # i_sound.c includes it under FEATURE_SOUND; nothing of SDL is used
    "stddef.h": """#pragma once
typedef unsigned int size_t;
typedef int ptrdiff_t;
#define NULL ((void *)0)
#define offsetof(t, m) __builtin_offsetof(t, m)
""",
    "stdint.h": """#pragma once
typedef signed char int8_t;
typedef unsigned char uint8_t;
typedef short int16_t;
typedef unsigned short uint16_t;
typedef int int32_t;
typedef unsigned int uint32_t;
typedef long long int64_t;
typedef unsigned long long uint64_t;
typedef int32_t intptr_t;
typedef uint32_t uintptr_t;
#define INT8_MIN (-128)
#define INT8_MAX 127
#define UINT8_MAX 255
#define INT16_MIN (-32768)
#define INT16_MAX 32767
#define UINT16_MAX 65535
#define INT32_MIN (-2147483647 - 1)
#define INT32_MAX 2147483647
#define UINT32_MAX 0xFFFFFFFFu
""",
    "stdbool.h": """#pragma once
#define bool _Bool
#define true 1
#define false 0
#define __bool_true_false_are_defined 1
""",
    "stdarg.h": """#pragma once
typedef __builtin_va_list va_list;
#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_arg(ap, type)   __builtin_va_arg(ap, type)
#define va_end(ap)         __builtin_va_end(ap)
#define va_copy(d, s)      __builtin_va_copy(d, s)
""",
    "inttypes.h": """#pragma once
#include <stdint.h>
#define PRId32 "d"
#define PRIu32 "u"
#define PRIx32 "x"
""",
    "limits.h": """#pragma once
#define CHAR_BIT 8
#define SCHAR_MIN (-128)
#define SCHAR_MAX 127
#define UCHAR_MAX 255
#define SHRT_MIN (-32768)
#define SHRT_MAX 32767
#define USHRT_MAX 65535
#define INT_MIN (-2147483647 - 1)
#define INT_MAX 2147483647
#define UINT_MAX 0xFFFFFFFFu
#define LONG_MIN INT_MIN
#define LONG_MAX INT_MAX
#define ULONG_MAX UINT_MAX
#define PATH_MAX 256
""",
    "ctype.h": """#pragma once
int tolower(int c);
int toupper(int c);
int isspace(int c);
int isdigit(int c);
int isxdigit(int c);
int isalpha(int c);
int isalnum(int c);
int isprint(int c);
int isupper(int c);
int islower(int c);
""",
    "string.h": """#pragma once
#include <stddef.h>
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
char *strcpy(char *d, const char *s);
char *strncpy(char *d, const char *s, size_t n);
char *strcat(char *d, const char *s);
char *strncat(char *d, const char *s, size_t n);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
int strcasecmp(const char *a, const char *b);
int strncasecmp(const char *a, const char *b, size_t n);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *strstr(const char *h, const char *n);
char *strdup(const char *s);
""",
    "strings.h": "#pragma once\n#include <string.h>\n",
    "stdlib.h": """#pragma once
#include <stddef.h>
void *malloc(size_t size);
void *calloc(size_t nmemb, size_t size);
void *realloc(void *ptr, size_t size);
void free(void *ptr);
int abs(int x);
int atoi(const char *s);
double atof(const char *s);
long strtol(const char *nptr, char **endptr, int base);
char *getenv(const char *name);
int system(const char *cmd);
void exit(int code);
void abort(void);
""",
    "stdio.h": """#pragma once
#include <stddef.h>
#include <stdarg.h>
#define EOF (-1)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define FILENAME_MAX 256
typedef struct kp_file FILE;
extern FILE *stdin;
extern FILE *stdout;
extern FILE *stderr;
FILE *fopen(const char *path, const char *mode);
int fclose(FILE *f);
size_t fread(void *ptr, size_t size, size_t nmemb, FILE *f);
size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *f);
int fseek(FILE *f, long offset, int whence);
long ftell(FILE *f);
int feof(FILE *f);
int ferror(FILE *f);
int fflush(FILE *f);
int fgetc(FILE *f);
int fputc(int c, FILE *f);
int putchar(int c);
int puts(const char *s);
char *fgets(char *s, int size, FILE *f);
int printf(const char *fmt, ...);
int vprintf(const char *fmt, va_list ap);
int fprintf(FILE *f, const char *fmt, ...);
int vfprintf(FILE *f, const char *fmt, va_list ap);
int sprintf(char *buf, const char *fmt, ...);
int vsprintf(char *buf, const char *fmt, va_list ap);
int snprintf(char *buf, size_t max, const char *fmt, ...);
int vsnprintf(char *buf, size_t max, const char *fmt, va_list ap);
int sscanf(const char *str, const char *fmt, ...);
int remove(const char *path);
int rename(const char *oldpath, const char *newpath);
""",
    "errno.h": """#pragma once
extern int errno;
#define ENOENT 2
#define EEXIST 17
#define EISDIR 21
""",
    "fcntl.h": """#pragma once
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR   2
#define O_CREAT  0x40
#define O_TRUNC  0x200
int open(const char *path, int flags, ...);
""",
    "unistd.h": """#pragma once
#include <stddef.h>
#define F_OK 0
#define R_OK 4
int access(const char *path, int mode);
int isatty(int fd);
int chdir(const char *path);
int close(int fd);
int read(int fd, void *buf, size_t count);
int write(int fd, const void *buf, size_t count);
""",
    "math.h": """#pragma once
double fabs(double x);
""",
    "signal.h": """#pragma once
#define SIGINT 2
#define SIGTERM 15
typedef void (*sighandler_t)(int);
static inline sighandler_t signal(int s, sighandler_t h) { (void)s; return h; }
""",
    "assert.h": "#pragma once\n#define assert(x) ((void)0)\n",
    "sys/types.h": """#pragma once
#include <stdint.h>
typedef int32_t off_t;
typedef int32_t ssize_t;
typedef uint32_t mode_t;
""",
    "sys/stat.h": """#pragma once
#include <sys/types.h>
struct stat { uint32_t st_size; uint32_t st_mode; };
int mkdir(const char *path, uint32_t mode);
""",
}

CFLAGS = [
    "--target=armv7a-none-eabi",
    "-std=gnu99",
    "-mcpu=cortex-a9",
    "-mthumb",
    "-mfloat-abi=soft",
    "-Os",
    "-ffreestanding",
    "-nostdlib",
    "-nostdinc",
    "-fno-builtin",
    "-fno-stack-protector",
    "-fno-asynchronous-unwind-tables",
    "-ffunction-sections",
    "-fdata-sections",
    "-DDOOMGENERIC_RESX=320",
    "-DDOOMGENERIC_RESY=200",
    "-DNORMALUNIX",
    "-DFEATURE_SOUND",   # kp_sound.c: DG_sound_module through the camera speaker
    "-D_DEFAULT_SOURCE",
    "-Wno-unused-variable",
    "-Wno-unused-function",
    "-Wno-sign-compare",
    "-Wno-pointer-sign",
    "-Wno-char-subscripts",
    "-Wno-missing-braces",
    "-Wno-parentheses",
    "-Wno-implicit-const-int-float-conversion",
    f"-I{INC_DIR}",
    f"-I{KPHB_DIR}",
    f"-I{DG_SRC}",
]


def write_headers():
    for rel, text in HEADERS.items():
        p = INC_DIR / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        if not p.exists() or p.read_text() != text:
            p.write_text(text)


def compile_one(src: Path, obj: Path):
    r = subprocess.run(["clang", *CFLAGS, "-c", str(src), "-o", str(obj)], capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"compile failed for {src.name}:\n{r.stderr}")
    return obj


def main():
    assert DG_SRC.is_dir(), f"missing {DG_SRC}; clone ozkl/doomgeneric into ext/doomgeneric"
    write_headers()
    BUILD_DIR.mkdir(parents=True, exist_ok=True)

    sources = [DOOM_DIR / "kp_libc.c", DOOM_DIR / "doomgeneric_kp.c", DOOM_DIR / "kp_sound.c"] + [DG_SRC / f for f in DG_FILES]
    jobs = [(s, BUILD_DIR / (s.stem + ".o")) for s in sources]

    print(f"Compiling {len(jobs)} C files for ARMv7-A Thumb-2 ...", flush=True)
    with concurrent.futures.ThreadPoolExecutor() as ex:
        futs = [ex.submit(compile_one, s, o) for s, o in jobs]
        objs = [f.result() for f in futs]

    ld = BUILD_DIR / "doom.ld"
    ld.write_text(f"""ENTRY(app_main)
SECTIONS {{
    . = 0x{LOAD_ADDR:08x};
    .text : {{ *(.text.entry) *(.text*) }}
    .rodata : ALIGN(4) {{ *(.rodata*) }}
    .data : ALIGN(4) {{ *(.data*) }}
    __bss_start = ALIGN(4);
    .bss : ALIGN(4) {{ *(.bss*) *(COMMON) }}
    __bss_end = ALIGN(4);
    /DISCARD/ : {{ *(.ARM.exidx*) *(.ARM.extab*) *(.comment*) *(.note*) }}
}}
""")
    elf = BUILD_DIR / "doom.elf"
    raw = BUILD_DIR / "doom.raw"
    out = KPHB_DIR / "doom.kphb"

    r = subprocess.run(["ld.lld", "--gc-sections", "-T", str(ld), *map(str, objs), "-o", str(elf)],
                       capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"link failed:\n{r.stderr}")

    subprocess.run(["llvm-objcopy", "-O", "binary", str(elf), str(raw)], check=True)
    nm = subprocess.run(["llvm-nm", str(elf)], capture_output=True, text=True, check=True).stdout.splitlines()
    syms = {parts[2]: int(parts[0], 16) for line in nm if len(parts := line.split()) == 3}
    entry = syms["app_main"] | 1
    bss_size = syms["__bss_end"] - syms["__bss_start"]
    raw_bytes = raw.read_bytes()
    hdr = struct.pack("<8I", KPHB_MAGIC, KPHB_API_VER, LOAD_ADDR, len(raw_bytes), bss_size, entry, 0, STACK_SIZE)
    out.write_bytes(hdr + raw_bytes)
    print(f"built {out}: {len(hdr) + len(raw_bytes)} bytes (image={len(raw_bytes)}, bss={bss_size}, entry=0x{entry:08x})")


if __name__ == "__main__":
    main()
