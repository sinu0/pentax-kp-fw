/* The firmware's debug shell and the filter every command of ours must pass (AGENT.KPHB `shell`, the menu's Scripts tab).
 * The host tools keep their own copy of the lists: tools/kp_usb.py, studio/server/src/ptp.rs. */
#ifndef KPHB_SHELL_H
#define KPHB_SHELL_H

#include <stdint.h>

#define FW_SHELL_EXEC       0x4073E4E4u   /* int Shell_ExecuteLine(const char *line) */

static char to_upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

static int starts_with_ci(const char *s, const char *pre) {
    while (*pre) {
        if (to_upper(*s++) != to_upper(*pre++)) return 0;
    }
    return 1;
}

static int contains_ci(const char *s, const char *sub) {
    for (; *s; s++) {
        const char *a = s, *b = sub;
        while (*b && to_upper(*a) == to_upper(*b)) a++, b++;
        if (!*b) return 1;
    }
    return 0;
}

static int shell_cmd_safe(const char *line) {
    /* Defense in depth: block shell commands that could touch NAND, flash, EEPROM, calibration, or erase all media,
     * and those that reach any address or register (SYS_RCF: SYS_rcf, SYS_rcftb) or create files on any drive */
    static const char *const blocked_pre[] = {
        "MED_NF", "MED_MW", "MED_MRW", "MED_MINIT", "MED_DEL", "MED_FW", "MED_FP",
        "MED_RM", "MED_COPY", "MED_UTEST", "MED_DMTEST",
        "SYS_WRITE", "SYS_VENDOR", "SYS_CC", "SYS_CRASH",
        "SYS_RCF", "SYS_SCRIPT", "SYS_REG", "SYS_DMACOPY", "SYS_DMAFILL", "SYS_GPIO", "SYS_CHIPSEL",
        "SYS_COPYINFO", "MED_MKDIR", "MED_FOPEN",
    };
    static const char *const blocked_sub[] = {
        "FORMAT", "FWUP", "NAND", "EEPROM", "FLASH",
    };
    while (*line == ' ' || *line == '\t') line++;
    /* The shell's tokenizer (FUN_4073e36c) unquotes a word and reads \xNN in it: "MED_mwrite" would pass as a name below */
    if (*line == '"' || *line == '\'') return 0;
    for (uint32_t i = 0; i < sizeof(blocked_pre) / sizeof(blocked_pre[0]); i++) {
        if (starts_with_ci(line, blocked_pre[i])) return 0;
    }
    /* Check only the command token (first word) for dangerous substrings */
    char tok[48];
    uint32_t n = 0;
    while (line[n] && line[n] != ' ' && line[n] != '\t' && n < sizeof(tok) - 1u) {
        tok[n] = line[n];
        n++;
    }
    tok[n] = 0;
    for (uint32_t i = 0; i < sizeof(blocked_sub) / sizeof(blocked_sub[0]); i++) {
        if (contains_ci(tok, blocked_sub[i])) return 0;
    }
    return 1;
}

#endif /* KPHB_SHELL_H */
