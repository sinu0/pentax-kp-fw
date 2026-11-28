"""The CC's phase-detection AF sensor (the firmware calls it M100), faked at its pins.

Commands: the CC sends 2-byte commands over USIO channel 3 (`AfSensorSio` and two variants;
register then value, each byte inverted on the wire). Start-up looks at no reply bytes; the
sensor answers on GPIO inputs instead (pins from the `AfDriver` object at 0x402057c4):
- SP (P17 bit 2): pulled up by the CC and held low by a connected sensor (pull-up check 0x4005e118,
  else `M100 is not connected`); afterwards it follows register 0xFD bit 0;
- TINT (P5 bit 4): follows register 0xFE bit 0.
  `FUN_4009b2e8` toggles both and reads them back ("M100 Communication OK").
Integration and read-out: ADEND (P0 bit 4) also drives INT1 (EXIU ch 28, GIC 216).
- After `FUN_400a2ab4` starts an integration, ADEND rises and falls; `AfSensorReadout::OnInterrupt`
  takes the rising edge, re-arms INT1 for the falling one, and the falling edge ends the
  integration (the CC gives up after about 40 ms: `AF_SENSOR_READ_ERROR`, `INT1 Status`).
- `AfSensorReadout::WaitAdEnd(ch)` polls ADEND for the A/D end: ch 1 high, ch 0 low (up to 30 ms).
Faked: pixel data (the DMA buffers stay as they are, all zero), integration time, conversion time.
The 2-core boot also needs timer32's strictly moving TMR: `AfSensor::WaitAfCpControl` reads elapsed time.
"""
SIO = (0x4009BBD4, 0x4009BE04, 0x4009C0CC)  # AfSensorSio, AfSensorSioTimeLimit, AfSensorSioNoLatch(this, tx, rx, n)
INTEGRATE = 0x400A2AB4     # FUN_400a2ab4(this, mode): starts an integration (this->+0x38 +0x81 = 1 until INT1 ends it)
ON_INTERRUPT = 0x400A20AC  # AfSensorReadout::OnInterrupt(this, 216)
WAIT_AD_END = 0x400A250C   # AfSensorReadout::WaitAdEnd(this, ch)
SP, TINT, ADEND = (0x44, 0x04), (0x14, 0x10), (0x00, 0x10)  # GPIO PDR offset and bit: AfDriver+0x24, +0x18, +0x70 -> +4
PINS = {0xFD: SP, 0xFE: TINT}  # register -> pin that follows its bit 0 (inferred: FUN_4009b298 / FUN_4009b2c0)
INT1 = 216
PH_OFF = 0x400CE010  # FUN_400cdff4 past its check, just before `PH ON->OFF`: the CC cuts the sensor supply
RISE_MS, FALL_MS = 0.2, 0.8  # (inferred) integration start -> ADEND high; rising edge taken -> ADEND low


def install(machine):
    if len(machine.cpus) < 2:
        return
    cc, levels = machine.cpus[1], machine.dev["gpio"].levels

    def pin(which, level):
        port, bit = which
        levels[port] = levels[port] & ~bit | (bit if level else 0)

    def sio(cpu):
        data = machine.read(cpu.arg(1), cpu.arg(3))
        for reg, value in zip(data[0::2], data[1::2]):
            if ~reg & 0xFF in PINS:
                pin(PINS[~reg & 0xFF], ~value & 1)

    def edge(level):
        pin(ADEND, level)
        machine.irq(INT1)
        machine.irq(INT1, 0)

    def on_interrupt(cpu):  # the falling edge only after the rising one was taken: two pulses in one slice would merge
        if levels[ADEND[0]] & ADEND[1]:
            machine.at(FALL_MS, lambda: edge(0))

    pin(SP, 0)  # a connected sensor holds SP low until told otherwise
    for addr in SIO:
        cc.tap(addr, sio)
    # shortcut: fixed integration time whatever the light; model it from the gain / integration registers if AF results need it
    cc.tap(INTEGRATE, lambda cpu: machine.at(RISE_MS, lambda: edge(1)))
    cc.tap(ON_INTERRUPT, on_interrupt)
    # shortcut: the A/D has finished when the CC starts to wait; give it a conversion time if a reader needs one
    cc.tap(WAIT_AD_END, lambda cpu: pin(ADEND, cpu.arg(1)))
    # PH ON->OFF powers the sensor down: SP drops, else the next PH OFF->ON pull-up check logs `M100 No Connect`
    # shortcut: pending ADEND edges (machine.at) are not cancelled; harmless unless PH goes off mid-integration
    cc.tap(PH_OFF, lambda cpu: pin(SP, 0))
