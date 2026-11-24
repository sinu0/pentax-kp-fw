"""µITRON 4.0 service stubs for the DC image (opt-in): `itron.install(emu)`.

The kernel never runs in the level-1 emulator, so its control blocks are empty
and the real services fail with E_ID or E_CTX. These stubs make every service
succeed at once: waits are satisfied, sleeps return, pools hand out fresh heap
blocks. A blocking receive on an empty mailbox raises EmuError instead, because
it would block forever on the camera too.

Each entry was found and is re-checked (`check`) by the trace-hook call every
service makes first: `mvn r1, #fncd-1; mov r0, #class; bl 0x4073fd14..28`,
with fncd the µITRON 4.0 function code (TFN_DEL_TSK = -0x06, ...).
get_tid and sns_ctx are core baseline stubs and are not repeated here.
Services absent from the image: loc_mtx/ploc_mtx (Mutex::Lock calls
tloc_mtx(id, TMO_FEVR)), act_tsk, the i* interrupt variants, data queues.

To add a service: one line in SERVICES, name -> (entry, fncd, handler).
"""
import collections
import struct

from unicorn.arm_const import UC_ARM_REG_LR

from emu.core import EmuError

E_TMOUT = -50
MPF_DEFAULT_BLKSZ = 0x10000  # shortcut: pools created before install have unknown block sizes; read blksz from the kernel MPF table if a caller needs it exact
HOOKS = range(0x4073FD14, 0x4073FD2C, 4)  # trace hooks by argument count (0..5); 0x4073fd2c is the exit hook


class Kernel:
    """Per-Emu kernel state the stubs share."""

    def __init__(self):
        self.last_id = 0
        self.tick = 0                       # get_tim, ms
        self.mpf_blksz = {}                 # mpfid -> blksz from acre_mpf
        self.mailbox = collections.defaultdict(collections.deque)


# --- handlers: fn(emu) -> r0 ---------------------------------------------------

def ok(emu):
    return 0


def acre(emu):
    k = emu.itron
    k.last_id += 1
    return k.last_id


def acre_mpf(emu):
    mpfid = acre(emu)
    emu.itron.mpf_blksz[mpfid] = emu.r32(emu.arg(0) + 8)  # T_CMPF {atr, blkcnt, blksz, mpf}
    return mpfid


def get_mpf(emu):  # (get|pget|tget)_mpf(mpfid, p_blk[, tmout])
    emu.w32(emu.arg(1), emu.alloc(emu.itron.mpf_blksz.get(emu.arg(0), MPF_DEFAULT_BLKSZ)))
    return 0


def get_mpl(emu):  # (get|pget|tget)_mpl(mplid, blksz, p_blk[, tmout])
    emu.w32(emu.arg(2), emu.alloc(emu.arg(1)))
    return 0


def wai_flg(emu):  # (wai|pol|twai)_flg(flgid, waiptn, wfmode, p_flgptn[, tmout]): the wait is satisfied
    emu.w32(emu.arg(3), emu.arg(1))
    return 0


def get_tim(emu):  # get_tim(p_systim), SYSTIM is 64-bit
    emu.itron.tick += 1
    emu.write(emu.arg(0), struct.pack("<Q", emu.itron.tick))
    return 0


def snd_mbx(emu):  # snd_mbx(mbxid, pk_msg)
    emu.itron.mailbox[emu.arg(0)].append(emu.arg(1))
    return 0


def prcv_mbx(emu):  # (prcv|trcv)_mbx(mbxid, ppk_msg[, tmout])
    queue = emu.itron.mailbox[emu.arg(0)]
    if not queue:
        return E_TMOUT
    emu.w32(emu.arg(1), queue.popleft())
    return 0


def rcv_mbx(emu):
    if not emu.itron.mailbox[emu.arg(0)]:
        raise EmuError(f"rcv_mbx({emu.arg(0)}) on an empty mailbox would block forever "
                       f"(called from {emu.sym(emu.uc.reg_read(UC_ARM_REG_LR))})")
    return prcv_mbx(emu)


def timeout(emu):
    return E_TMOUT


# name: (entry, fncd, handler); fncd is the positive µITRON 4.0 function code
SERVICES = {
    "cre_tsk": (0x403158AC, 0x05, ok),
    "del_tsk": (0x403272F4, 0x06, ok),
    "sta_tsk": (0x40426938, 0x09, ok),
    "ext_tsk": (0x40316B74, 0x0A, ok),
    "ter_tsk": (0x40316430, 0x0C, ok),
    "chg_pri": (0x40327060, 0x0D, ok),
    "get_pri": (0x40331F0C, 0x0E, ok),
    "ref_tsk": (0x403E4934, 0x0F, ok),
    "ref_tst": (0x403E4ABC, 0x10, ok),
    "slp_tsk": (0x40426724, 0x11, ok),
    "tslp_tsk": (0x40331DB4, 0x12, ok),
    "wup_tsk": (0x404267F8, 0x13, ok),
    "can_wup": (0x40331CD0, 0x14, ok),
    "sus_tsk": (0x403162D0, 0x16, ok),
    "rsm_tsk": (0x403E4690, 0x17, ok),
    "dly_tsk": (0x4046C478, 0x19, ok),
    "cre_sem": (0x4034A340, 0x21, ok),
    "del_sem": (0x403E4348, 0x22, ok),
    "sig_sem": (0x40490708, 0x23, ok),
    "wai_sem": (0x404C7580, 0x25, ok),
    "pol_sem": (0x403E43E8, 0x26, ok),
    "twai_sem": (0x4038A9AC, 0x27, ok),
    "ref_sem": (0x403E4548, 0x28, ok),
    "cre_flg": (0x403156DC, 0x29, ok),
    "del_flg": (0x4046C23C, 0x2A, ok),
    "set_flg": (0x4046C2DC, 0x2B, ok),
    "clr_flg": (0x403C3828, 0x2C, ok),
    "wai_flg": (0x40413EE0, 0x2D, wai_flg),
    "pol_flg": (0x4033196C, 0x2E, wai_flg),
    "twai_flg": (0x40375B14, 0x2F, wai_flg),
    "ref_flg": (0x403E44A0, 0x30, ok),
    "cre_mbx": (0x4034BC48, 0x3D, ok),
    "del_mbx": (0x4034BD28, 0x3E, ok),
    "snd_mbx": (0x404C73C8, 0x3F, snd_mbx),
    "rcv_mbx": (0x40331ABC, 0x41, rcv_mbx),
    "prcv_mbx": (0x403479F8, 0x42, prcv_mbx),
    "trcv_mbx": (0x4042656C, 0x43, prcv_mbx),
    "ref_mbx": (0x4038A8FC, 0x44, ok),
    "cre_mpf": (0x40A5C3D0, 0x45, ok),
    "rel_mpf": (0x40490468, 0x47, ok),
    "get_mpf": (0x40331650, 0x49, get_mpf),
    "pget_mpf": (0x4034792C, 0x4A, get_mpf),
    "tget_mpf": (0x4050F9F0, 0x4B, get_mpf),
    "ref_mpf": (0x4038A834, 0x4C, ok),
    "set_tim": (0x40315860, 0x4D, ok),
    "get_tim": (0x40490838, 0x4E, get_tim),
    "cre_cyc": (0x403570CC, 0x4F, ok),
    "del_cyc": (0x4034C048, 0x50, ok),
    "sta_cyc": (0x403E4784, 0x51, ok),
    "stp_cyc": (0x403E4874, 0x52, ok),
    "ref_cyc": (0x40490884, 0x53, ok),
    "rot_rdq": (0x4031578C, 0x55, ok),
    "loc_cpu": (0x403E45F0, 0x59, ok),
    "unl_cpu": (0x403E462C, 0x5A, ok),
    "dis_dsp": (0x4043EACC, 0x5B, ok),
    "ena_dsp": (0x4043EB2C, 0x5C, ok),
    "sns_loc": (0x40326E88, 0x5E, ok),
    "ref_sys": (0x40331C00, 0x61, ok),
    "ref_cfg": (0x403E415C, 0x6F, ok),
    "cre_mtx": (0x403154A8, 0x81, ok),
    "del_mtx": (0x40315588, 0x82, ok),
    "unl_mtx": (0x40326D54, 0x83, ok),
    "tloc_mtx": (0x40326B08, 0x87, ok),
    "ref_mtx": (0x404903B4, 0x88, ok),
    "cre_mbf": (0x40A5C2A4, 0x89, ok),
    "psnd_mbf": (0x4043E658, 0x8E, ok),
    "trcv_mbf": (0x4043E7E0, 0x93, timeout),
    "ref_mbf": (0x4046BE28, 0x94, ok),
    "cre_mpl": (0x40A5C504, 0xA1, ok),
    "del_mpl": (0x404C7318, 0xA2, ok),
    "rel_mpl": (0x4046BF8C, 0xA3, ok),
    "get_mpl": (0x40331790, 0xA5, get_mpl),
    "pget_mpl": (0x40413D6C, 0xA6, get_mpl),
    "tget_mpl": (0x40510600, 0xA7, get_mpl),
    "ref_mpl": (0x4043E9E4, 0xA8, ok),
    "del_alm": (0x4034BFA4, 0xAA, ok),
    "sta_alm": (0x4034C0EC, 0xAB, ok),
    "stp_alm": (0x4034C1C8, 0xAC, ok),
    "ref_alm": (0x4037BECC, 0xAD, ok),
    "acre_tsk": (0x40326ECC, 0xC1, acre),
    "acre_sem": (0x403E4250, 0xC2, acre),
    "acre_flg": (0x4046C16C, 0xC3, acre),
    "acre_mbx": (0x4034BB40, 0xC5, acre),
    "acre_mtx": (0x403153AC, 0xC6, acre),
    "acre_mpf": (0x4034DA10, 0xC9, acre_mpf),
    "acre_mpl": (0x404905C4, 0xCA, acre),
    "acre_cyc": (0x4034BE90, 0xCB, acre),
    "acre_alm": (0x4034BDC4, 0xCC, acre),
}


def install(emu):
    """Register all service stubs on emu; state lives in emu.itron."""
    emu.itron = Kernel()
    for entry, _, fn in SERVICES.values():
        emu.stub(entry, fn)


def check(emu) -> list[str]:
    """Names whose entry does not start a function that traces its own function code."""
    bad = []
    for name, (entry, fncd, _) in SERVICES.items():
        words = struct.unpack("<64I", emu.read(entry, 4 * 64))
        is_entry = any(w & 0xFFFF4000 == 0xE92D4000 for w in words[:2])  # push {.., lr} at or right after entry
        mvn = 0xE3E01000 | (fncd - 1)  # mvn r1, #fncd-1  ->  r1 = -fncd
        traced = any(w == mvn and any(_bl_target(entry + 4 * j, words[j]) in HOOKS for j in range(i + 1, i + 4))
                     for i, w in enumerate(words[:-3]))
        if not (is_entry and traced):
            bad.append(name)
    return bad


def selftest(emu):
    """Assert the stateful handlers behave; emu must be fresh (install is called here)."""
    install(emu)
    call = lambda name, *args: emu.call(SERVICES[name][0], *args)  # noqa: E731
    p = emu.alloc(8)
    assert call("acre_flg", 0) == 1 and call("acre_sem", 0) == 2
    call("wai_flg", 1, 0x30, 0, p)
    assert emu.r32(p) == 0x30
    assert call("prcv_mbx", 3, p) == E_TMOUT & 0xFFFFFFFF
    call("snd_mbx", 3, 0x1234)
    assert call("rcv_mbx", 3, p) == 0 and emu.r32(p) == 0x1234
    call("get_tim", p)
    call("get_tim", p)
    assert emu.read(p, 8) == struct.pack("<Q", 2)
    mpf = call("acre_mpf", struct.pack("<4I", 0, 4, 0x40, 0))
    call("get_mpf", mpf, p)
    first = emu.r32(p)
    call("get_mpf", mpf, p)
    assert emu.r32(p) - first == 0x40


def _bl_target(pc, w):
    if w & 0xFF000000 != 0xEB000000:
        return None
    imm = w & 0xFFFFFF
    return pc + 8 + ((imm - (imm >> 23 << 24)) << 2)
