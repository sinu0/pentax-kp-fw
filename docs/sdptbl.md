# C:\SDPTBL.bin reader (fw 1.31)

All addresses are in main.bin (base 0x40000000). Pseudo-C: `unpacked/decomp/_global/CAP_PPU_ISPW_409f2280.c`.

## Facts

- The string `C:\SDPTBL.bin` is at 0x409f3120. Only one function uses it: `CAP_PPU_ISPW` at 0x409f2280 (source file `ImageProcessShellCommand.cpp`, class `CImageProcessShellCommand`, shell name `shell_CAP_PPU_ISPW` at 0x40b28228).
- The file is only read. The code opens it (file service vtable +0x14, mode arg 1), reads it (+0x1c) and closes it (+0x18). There is no write call to the file.
- No caller was found. The function address is not stored in any pointer in main.bin, and no other decompiled function mentions it. It looks like a debug shell command, not a normal camera path. How the shell command gets started was not found.
- The command logs "shell_CAP_ISPW Start" (0x409f2624). It needs an argument. If the argument is EN (probable), it logs "[PPUISPW] Enable Shell Write Reg" (0x409f2664) and sets byte `FUN_40725b30()+0x200` to 1. With the other accepted value (probably DIS) it logs "Disable Shell Write Reg" (0x409f26a4) and clears that byte. Anything else logs "Please input param EN or DIS" (0x409f2644). The exact argument strings were not checked.
- In the EN branch the function first reads the text file `C:\PPUISP.TXT` (0x409f2694, at most 0x400 bytes). `SDPTBL.bin` is read only if that text file contains an `ISP_SDP` entry. That entry sets the flag `bVar2` (0x409f2280, near line 300 of the pseudo-C).
- PPUISP.TXT format is the same as in `docs/sysparam.md`: `[KEY]v1,v2,...@`, stops at `#` or Ctrl-Z. Other keys: ISP_OB, ISP_GAIN, ISP_OFS, ISP_NR, ISP_DDP, ISP_BYPASS, ISP_BITSHIFT (strings 0x409f26c8-0x409f2708). Their values go to setters of `PPUCaptureIspDriver` (for example `SetStartH`, `SetSizeH`) and to FUN_405dbd9c and FUN_4090920c.
- `ISP_SDP` takes 3 values. They go to FUN_405dcde4, FUN_405dcdf8 and FUN_405dce0c. FUN_405dcde4 (0x405dcde4) only stores a 16-bit value at driver+0x154 (RAM). The other two were not opened.

### SDPTBL.bin binary layout

- After the text file is closed and `bVar2` is set, the code allocates a buffer of 0xc008 (49160) bytes (FUN_4073b14c).
- It reads up to 0xc008 bytes from the file into buffer+8. So the file is a raw blob of 0xc000 (49152) bytes. There is no header and no parse step. The return value of the read is only tested for non-zero; a shorter file is not detected.
- The first 8 bytes of the buffer are a header made by FUN_405e0d60 (0x405e0d60): bytes 0-3 are 0, byte 4 is 1, the rest 0.
- Entry format inside the 0xc000 bytes: unknown.

### What it does with the content

- The buffer is passed to FUN_405e0d60(driver, buf, 0xc008, 0x101) (0x405e0d60). That function sets up a transfer on `PPUControlSpiDriver` (obj at param_1+0x14) and calls `PPUControlSpiDriver::TransmitDataQueue`. Flag 0x100 is set, so it does not wait for completion.
- So the blob is sent over SPI to the PPU (the image processing chip). The driver is `DriverObjectsServer::GetDriver_2(.., 0x131)`.
- The nearby strings "SDP TABLE PPU WRITE START / COMPLETE" and "[PPU_TEST] SDP TABLE WRITE" (0x409f2208-0x409f2240, in `CAP_PPU`) agree with this.
- At the end it prints "Resister Write Complete!" (0x409f3130) and frees the buffer (FUN_4073b16c).

## Guess

- SDP is probably a "static defect pixel" table (the ISP_DDP key next to it suggests defect pixel correction). 0xc000 bytes of SDP data would be written into PPU memory. Not verified.
- It is a factory/developer tool to load register values and a table into the PPU without changing firmware.

## Safety: does this path write to NAND or stored camera settings?

Answer: no (by the code that was read). Not fully proven.

- Evidence: the only destinations are (a) RAM fields of the PPU ISP driver objects (setters, e.g. 0x405dcde4) and (b) the PPU over SPI (`TransmitDataQueue`). No NAND, flash or settings-store call appears in `CAP_PPU_ISPW` or in FUN_405e0d60. Files are only read.
- Unknown: the setters other than FUN_405dcde4 were not all opened. The PPU SPI data is lost on power-off unless other code saves it (not seen). The path `C:` is assumed to be the SD card, not checked.
- No caller was found, so normal camera use probably never reaches this code.
