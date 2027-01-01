# GRIDLINE: a phone line for the GRiD, stage 2

The spec is the project doc "GRIDLINE: an ESP32 phone line for the GRiD's modem, the red 2500, Claude and the cell
phone". GRIDLINE is a one-line telephone exchange on an ESP32-Audio-Kit V2.2 (ESP32-A1S) with a KS0835F SLIC. The GRiD's
Option 331 modem and the WE 2500 plug into it as if it were the phone company. It is also the far end of
the call.

Claude's voice (stage 5) is in: dial 252 while `gridvoice` runs on the Pi (`claude-link/README.md`). So are outside calls
through a cell phone (stage 4), and a wireless port for the Pi: see "Bluetooth" below.

Stage 2 adds the modem, at 2400, 1200 or 300 baud, in place of the HT802, Asterisk and the USB modem in
`docs/serial-link.md`. The GRiD dials 300, the box answers, and the bytes go over USB to gridlink on the Pi.

Stage 1 is the exchange alone:
- dial tone when the phone goes off-hook;
- DTMF and pulse digits, logged on the USB serial console;
- the dial plan's answer: ringback, busy or reorder;
- ringing (US cadence) that stops when the phone is picked up;
- busy and ringback tones.

## Dial plan

This is the spec's dial plan so far. A full match ends the number at once. Any other number ends
after a 4 s gap.

| Number | Gets |
|---|---|
| 300 | one ring, then the modem answers; busy while `gridvoice` has the port and no gridlink has the modem |
| 252 ("CLA") | Claude, when `gridvoice` has the port; else ringback |
| 201 | busy (not in the spec: the line's own number from `docs/serial-link.md`, kept so X4 has a busy to find) |
| 9 + number | an outside call through the cell phone. A whole US number goes at once, others after the gap |
| 9 alone | takes over the call the cell phone is on |
| 911 | the cell phone, after the gap |
| `*28` ("\*BT") | lets a phone or computer pair for 2 minutes |
| any other | reorder after the gap; so do 9 and 911 with no cell phone connected |

Other timings:
- **No digits:** dial tone for 30 s, then reorder.
- **Busy, reorder or ringback:** after 60 s the line goes silent until the phone hangs up.

## Safety

- **High voltage on TIP and RING:** about 48 V DC on-hook, and up to 75 V (130 V p-p, 20 Hz) while ringing. That is
  enough to hurt. Wire and unwire the line side with the 5 V supply off.
- **Insulation:** keep TIP and RING on the RJ-11 or on insulated terminals, away from the header pins.
- **Scope probes:** measure TIP and RING each against GND with 10× probes, and use the scope's math for the
  difference. Never clip a probe's ground lead to TIP or RING.
- **SLIC pins:** RM, F/R, SHK and PD are logic, but they sit next to TIP and RING on the module. A slipped probe
  between pins 2 and 3 puts line voltage on an ESP32 pin.
- **911:** don't count on this phone for it. It works only while the box has power and the cell phone is
  charged, in range and connected. Use the cell phone itself.
- **PD:** never drive it high. It is left unconnected on the perfboard (see the wiring table); the carrier drives
  it through a 2N7000.

## Power

The box runs from its own **5 V 2 A** supply, not from the Pi's USB:

- **The KS0835F** takes its +VDC (pin 10) straight from the supply. It draws about 40 mA on-hook, 180 mA while
  ringing and 270 mA off-hook at 5 V. Put **1000 µF 10 V and 100 nF** across pins 10 and 9 at the module, as the
  datasheet's typical circuit does.
- **The Audio Kit** takes the same supply into its **POWER** micro-USB, through a cut USB cable. The ESP32 and codec
  take about 100–250 mA.
- **The UART micro-USB** carries the console to the PC or Pi. The two USB connectors may share the board's 5 V
  rail. Before plugging both in, check with a DVM (power off) between the two connectors' VBUS pins. If they read
  as joined, use a data-only (VBUS-cut) cable on the UART side, so the PC or Pi doesn't feed the box, or the box the
  PC or Pi.
- **Grounds:** the SLIC's GND (pin 9) and the Audio Kit's GND are joined at one point: the header GND pin.

## Wiring

The Audio Kit's header has 3V3, GND, TX0, RX0, IO0, IO5, IO18, IO19, IO21, IO22 and IO23. The SD card stays unused,
so IO2, IO4, IO12, IO13, IO14 and IO15 are left alone. Which header pins are free depends on the A1S module:

- **ES8388 variant 5** (the common one; I2C on IO32/IO33): IO5, IO18, IO19, IO21, IO22 and IO23 are free. IO21
  is also the speaker amplifier's enable; the firmware no longer drives it (the carrier uses it for the display's
  SCL). Both of the codec's output pairs run at the same volume, because either may feed the EARPHONES jack: with the
  second pair off or turned down, one kit's jack was all but silent. Leave the speaker connectors empty.
- **ES8388 variant 7** (I2C on IO18/IO23, BCK on IO5): IO19, IO21 and IO22 are free.

### KS0835F module (variant 5)

| KS0835F pin | Goes to | Notes |
|---|---|---|
| 1 RING | RJ-11 (red), the 2500 / the GRiD's line jack | line side |
| 2 TIP | RJ-11 (green) | line side |
| 3 F/R | 330 Ω → **IO19** | IO19 is also KEY3 and LED D5; the 330 Ω protects it if KEY3 is pressed |
| 4 RM | 330 Ω → **IO22** | LED D4 follows it |
| 5 SHK | 2N7000 buffer → **IO23** (below) | IO23 is also KEY4 (see below) |
| 6 VR (audio in) | **10 µF non-polar** → EARPHONES plug tip (left) | the tones out; VR's input is only about 260 Ω |
| 7 VX (audio out) | 150 nF film → LINEIN plug tip | the phone's audio and DTMF in; the codec input is high-impedance. It arrives on the codec's **right** channel, which the firmware listens to |
| 8 NC | nothing | |
| 9 GND | supply 0 V, header GND, both jack sleeves | |
| 10 +VDC | supply +5 V; 1000 µF + 100 nF to pin 9 | |
| 11 PD | **nothing** | |

Notes:
- **Variant 7:** RM goes to IO22 and F/R to IO19 as above, and SHK goes to **IO21**. Choose the variant in
  menuconfig (below), and the pin defaults follow.
- **PD:** the spec allows an open-drain GPIO that only pulls PD low. But if the module pulls PD up to its own 5 V,
  a released GPIO would see 5 V, over the ESP32's 3.6 V limit. Measure PD open-circuit with the module at 5 V:
  - about 3.3 V or less: an open-drain GPIO (IO18) is fine;
  - about 5 V: use a 2N7000 (drain on PD, source on GND, gate on IO18 with 100 k to GND).
  The stage 1 perfboard doesn't use PD; the carrier does (below).
- **The SHK buffer:** the KS0835F's SHK swings 0 to 4.9 V unloaded, but it is a weak output, about 10 k behind it.
  A 1 k + 2.2 k divider pulled it down to 1.1 V off-hook (0.7 V at the ESP32), so it is buffered instead:

  ```
  SLIC pin 5 (SHK) ──100 Ω──┬── 2N7000 gate          2N7000 source ── GND
                            └── 100 kΩ to GND        2N7000 drain ──┬── IO23
                                                      10 kΩ to 3V3 ─┘
  ```

  Off-hook, SHK turns the 2N7000 on and IO23 reads low; on-hook, the 10 k pulls it to 3.3 V. The gate takes no
  current, so SHK keeps its full swing, and the ESP32 never sees 5 V. The 100 k holds the gate off when the SLIC
  is unpowered. `GRIDLINE_SHK_INVERTED` (menuconfig, on by default) reads IO23 this way round. A 2N3904 works too:
  10 k into the base, emitter to GND, collector to IO23 with the 10 k pull-up.
- **KEY4:** it shorts IO23 to ground, so with the buffer, pressing KEY4 reads as off-hook. That's a handy test
  without the phone: hold it down for off-hook and dial tone; brief releases are dial pulses; let go for 0.6 s
  to hang up.
- **VR's coupling capacitor:** VR's input measured about 260 Ω. A 150 nF capacitor (about 1 kΩ at 1 kHz) made a
  4:1 divider with it, and the tones on the line came out about 12 dB low. 10 µF non-polar (16 Ω at 1 kHz) loses
  almost nothing; the corner is about 60 Hz. The SLIC itself passes VR to the line at about −1.6 dB.
- **Audio cable:** one 3.5 mm stereo male-to-male cable, cut in half, gives both plugs. Use the tip (left) wire
  and the shield of each. On the EARPHONES plug, insulate the right-channel wire (it's a live output, don't ground
  it); on the LINEIN plug, the unused right-channel wire can go to ground.
- **Optional pull-down:** 100 k from IO22 to GND holds RM low while the ESP32 resets.

### The carrier board (variant 5)

The carrier replaces the perfboard: a 5 V barrel jack through a PTC and a Schottky, a TVS on the 5 V rail, a
second Schottky and an MCP1826S 3.3 V regulator that feeds the kit through the header's 3V3 pins, PTCs and a 100 V TVS on TIP/RING, two
RJ-11s in parallel, and the SHK buffer above. It adds three things the firmware drives:

| Header pin | Use |
|---|---|
| IO18 | **PD**, through a 2N7000 (high = SLIC powered down; the carrier's R7 holds the SLIC down until the firmware drives IO18 low, so it stays off through reset and boot); console `slic on|off` |
| IO5 | the display's **SDA**, through a 2N7000 level shifter to 5 V |
| IO21 | the display's **SCL**, likewise |
| IO22 | RM through 1 k, and the carrier's RING LED |
| IO23 | SHK (buffered), and the carrier's OFF-HOOK LED |

The display is a 16×2 HD44780 with a PCF8574 I2C backpack at 5 V; the firmware finds it at 0x27 or 0x3F. It shows
the line's state on the top row and the number on the bottom.

The display is also the firmware's line-power check: it runs from the same 5 V rail as the SLIC, so when it misses
three probes in a row (about 1.5 s: barrel jack out, or JP1 pulled to run the kit from its own USB) the firmware
holds RM and F/R low, stops any ringing and refuses `ring` and tones, until it answers again. D6 keeps the kit's 3V3
from backfeeding through the regulator onto the 5 V rail, so a kit on USB can't half-power the display into
answering. `linepower force` overrides the check on the bench; `linepower auto` restores it. `slic off` blocks
ringing the same way and reads SHK as on-hook while the SLIC is powered down. A build with the display enabled doesn't ring
until the display has been found; a build without one (menuconfig > GRIDLINE) never blocks. R1/R2 are 1 k so that
a mistake still can't push more than about 3 mA into an unpowered SLIC's RM or F/R input.

Variant 7 uses IO5 and IO18 itself, so there the display and PD default off (menuconfig > GRIDLINE).

## Build and flash

You need ESP-IDF v5.3 (it builds with v5.3.2):

```
cd gridline
idf.py set-target esp32
idf.py menuconfig        # GRIDLINE: the A1S module, pins, F/R rest level
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor     # the UART micro-USB (CP2102)
```

Flashing:
- **Download mode:** the Audio Kit usually auto-resets into it. If it doesn't, hold BOOT (IO0), press RST, and
  release BOOT.
- **IO0 is the codec's MCLK:** nothing on the header's IO0 pin may pull it low at reset.

At boot, the firmware checks that the SLIC's pins don't clash with the board's. It then looks for the ES8388 where
the chosen variant puts it. If it isn't there, the firmware looks where the other variants put their codecs, prints
which menuconfig choice fits, and stops. In every case RM stays low. The A1S label code isn't always printed (and the
codec is under the module's shield), so this is the way to find the variant: flash the default and read the
console.

## Tests on the host

```
python3 gridline/test/run_host_tests.py          # or: ... dtmf  (the suites below)
```

The suites build the line core (`components/linecore`, the same sources the ESP32 builds) with the host compiler,
under the address and undefined-behaviour sanitizers:

- **tones:** each tone's frequencies and dBm0 levels; nothing elsewhere in the spectrum; 1004 Hz to 0.01 Hz;
  cadences to 3 ms; burst edges without steps.
- **dtmf:**
  - all 16 keys;
  - 40/40 ms dialing at every alignment with the 12.75 ms blocks; Hayes 95/95 and 50/50;
  - levels from −1 to −38 dBFS, and none at −50;
  - twist of ±6 dB accepted and ±12 dB rejected; ±1.5 % frequency error;
  - noise;
  - no digits from our own tones or from noise alone.
- **hook:** debounce and contact bounce; pulse digits at 10 and 20 pps; flash; hang-up at 600 ms.
- **ring:**
  - RM and F/R through a 3-burst ring, with F/R resting at 0 and at 1;
  - 80 F/R edges per 2 s burst;
  - stopping.
- **line:** the call state machine, driven by a 1 ms tick with audio through the real DTMF receiver. It covers:
  - dial tone, then 300 → one ring and the modem, 201 → busy, and a vacant number → reorder;
  - pulse dialing;
  - timeouts and flash;
  - ring trip within and between bursts (RM down in under 500 ms);
  - 30 ms spikes not tripping the ring;
  - no answer, refusal while off-hook, and stop;
  - the GRiD's `ATDT300` and `ATDT201` sequence.
- **modem:** whole calls against a separately written Bell 103 caller, 1,000 random bytes each way at once: our echo
  up to 37 dB over the caller, noise, 7 Hz and 1 % off, gaps between bytes; the caller going; nobody there; tones
  that aren't a 300-baud caller.
- **v22:** calls at 2400 and 1200 with the caller's end made from the same `v22.c`: echo, noise, a second path, a
  retrain from the caller, a jump in its phase and timing, the caller going, nobody there, and our signal's level.
- **voice:** the voice link's frames, and the echo canceller: late, coloured echoes, with and without somebody talking.
- **cell:** outside calls, with a cell phone whose indicators change late and one at a time: answered here, there and by
  nobody; dialed, refused, out of range; its own calls left alone or taken over; call waiting. And the buffer between the
  two clocks, 200 ppm apart.
- **hayes:** gridlink's commands, `+++` and its guard, a frame's leftovers after a dropped call.

`test/cross_spandsp.py` places 1200 and 2400 calls from spandsp's V.22bis modem, written by other people.
`claude-link/tests/test_gridline.py` runs gridlink's end against the same `hayes.c`.

## Console

115200 8N1 on the UART micro-USB. Events are printed as they happen:

```
12.034 HOOK off
12.034 STATE dialtone
14.210 DIGIT 3 (DTMF)
14.210 STATE digits
14.400 DIGIT 0 (DTMF)
14.590 DIGIT 0 (DTMF)
14.590 NUMBER 300 -> ringback (modem (stage 2))
14.590 STATE ringback
```

| Command | Does |
|---|---|
| `status` | state, SHK, RM, F/R, tone, digits |
| `ring [n]` | ring n bursts (default 10); stops on answer |
| `stop` | stop ringing |
| `tone NAME` | send `dial`, `ringback`, `busy`, `reorder`, `mw` (1004 Hz, 0 dBm0) or `off` whatever the state; `tone auto` hands it back |
| `dial DIGITS` | as if DIGITS were dialed (off-hook first) |
| `level [n]` | line-in level and the DTMF receiver's last block, once a second for n s |
| `vol N` | codec output 0–33 (30 = 0 dB, 1.5 dB steps; 24 by default; kept). It is the level of everything sent to the line, the modem's carrier too |
| `trim N` | raise dial, ringback, busy and reorder by N dB, 0–9 (9 by default); the milliwatt isn't raised |
| `busy N` | raise busy and reorder by N dB more, 0–11 (11 by default: as loud as dial tone, so the GRiD's modem hears them) |
| `modem [N]` | answer 300 after N rings, 0–9 (0: only on `answer`); alone, how the call stands |
| `answer`, `hangup` | the modem picks up, or hangs up |
| `say TEXT` | send TEXT and a Return to the caller |
| `answertone NAME` | how the next call is answered: `auto` (the default: 2400, 1200 or 300, whichever the caller speaks); or for 300 alone `bell` (2225 Hz at once), `v25` (2100 Hz first), `v21` (2100 Hz, then V.21's carrier), or `probe` (each in turn, reporting what the caller sends; never connects) |
| `carrier N` | the modem's carrier level, −30 to 0 dBm0 (−6 by default), from the next call |
| `voice` | the voice link for gridvoice, from here on; the console comes back 3 s after it goes |
| `AT...` | hands the port to a computer as a modem port; `console` brings the console back |
| `gain N` | codec line-in gain 0–8 (3 dB steps) |
| `input 1|2` | codec input: LIN1/RIN1 or LIN2/RIN2 (the LINEIN jack, by default) |
| `in l|r` | listen to the left or right input channel (`level` shows both) |
| `bt [pair\|forget]` | Bluetooth: the address, what's connected, memory left; `pair` is `*28`; `forget` drops every pairing |
| `cell [ring on\|off]` | whether the cell phone's calls ring the line (kept through a power cut) |
| `cell hear N`, `cell talk N` | a cell call's level to the line, and from it, −24 to +18 dB (kept) |
| `slic on\|off` | power the SLIC up or down through PD (carrier only) |
| `lcd` | where the display was found |
| `linepower [force\|auto]` | show, override (bench only) or restore the display-based line-power check |
| `regs` | codec registers |

## The modem

- **What it is:** the answering end of V.22bis (2400 bit/s), V.22 or Bell 212A (1200) and Bell 103 (300), all 8N1.
  There is no error correction (MNP, V.42); the link's frames carry their own check.
- **Answering:** 2 s of silence after picking up, 2100 Hz for 3.3 s, then V.22's carrier for 3 s and Bell 103's for
  4 s by turns. The caller's reply says what it speaks:
  - 100 ms of S1 (a V.22bis caller): both ends train at 1200 and go to 2400. `CONNECT` comes about 0.8 s later.
  - scrambled 1s with no S1 before them: 1200.
  - 1270 Hz: 300 baud, at any point.
- **Giving up:** after 30 s with none of these. A call ends 0.7 s after the caller's carrier goes.
- **At 2400** the signal is trained again when the caller asks, or when it has been bad for a second. A call doesn't
  drop from 2400 to 1200 by itself.
- **The caller's speed** is its computer's: `SERLINK /D:300` calls at 2400, `/B:1200` and `/B:300` at those. The
  300 in `/D:300` is the number.
- **On the console** (nothing sent it an AT command yet) it answers by itself and shows the call: what it hears
  while it waits, `MODEM CONNECT 2400`, the caller's bytes in hex and text, and why the call ended.
- **For a computer:** the first line that starts with `AT` makes the USB port a modem port, with nothing on it but
  the modem's own words. It knows what gridlink sends (`ATZ`, `E`, `V`, `Q`, `&C`, `&D`, `S0`), and `A`, `H`, `O`,
  `I` and `+++`. A reset makes it the console again.
- **No carrier-detect wire:** the CP2102's isn't connected, and its DTR and RTS drive the ESP32's reset. So gridlink
  has its own `gridline` bridge: it keeps both down, takes a call's end from `NO CARRIER`, and hangs up with `+++`,
  `ATH0`.

On the Pi:

```
venv/bin/python -m gridlink --bridge gridline --port /dev/ttyUSB0
```

At 300 baud `CLAUDE.COM` needs the fix that times an answer from the end of the write; older ones lose the link,
because their first frame takes 5.8 s to send.

## Claude's voice

`gridvoice` types `voice` at the console; from then on the port carries frames (`linecore/include/vlink.h`): u-law at
8 kHz each way, the line's events, and `answer`, `ring` and `hangup`; and the modem's port, so gridlink can serve calls to
300 through gridvoice (`claude-link/README.md`, "On the telephone"). 115200 baud is enough: a call takes about 8.4 KB/s
of its 11.5.

The box takes Claude's own voice out of what the line sends back (`linecore/aec.c`), so it can be interrupted without
hearing itself. The filter learns the line in the first second or two of the first call after power-up, and nothing gets
through while Claude speaks till then. The chip runs at 240 MHz for this.

## Bluetooth

The box is called GRIDLINE. Dial `*28` (or type `bt pair`) and it can be found and paired with for 2 minutes, or until
something has. The display shows six figures: say yes on the phone or computer only if it shows the same ones. At any other
time it can't be found and refuses to pair, and it never keeps a pairing where no figures were compared. Flashing a
merged image at 0x0 erases the pairings: forget GRIDLINE on the phone too, then pair again. `gridline.bin` alone at
0x10000 keeps them.

**A cell phone** sees a hands-free kit, and the line is its extension:
- It rings, the line rings, with the caller's number on the display. Answer either one.
- 9 and a number calls out. Keys pressed during a call go to the far end; a hook flash changes to a waiting call.
- The box looks for the phone once a minute while it's away (every 15 s at first after power-up). One phone at a time: the last one paired.
- A call made or answered on the cell phone stays there. Dial 9 alone to bring it to the line.
- The sound is 8 kHz (CVSD). `linecore/jbuf.c` takes up the difference between the phone's clock and the codec's.

**A computer** gets the serial port, on RFCOMM channel 5: the console, the modem's port and the voice link, as on USB
(`claude-link/README.md`, "Without the cable"). The port goes to whichever spoke last, except during a computer's call.

`main/bt.c` is the only part that touches ESP-IDF's stack; what to do about a call is `linecore/cell.c`. It uses about half
of the 1.5 MB program partition.

## Bench steps

### 1. The SLIC alone (no ESP32 connected)

1. Power the module from the 5 V supply with RM, F/R and SHK unconnected and nothing on the line.
2. With a DVM, measure pin 1 (RING) to pin 9, and pin 2 (TIP) to pin 9. Expect about 48 V between them. This also
   confirms pin 1 against the silkscreen.
3. Connect the 2500 and lift the handset. Measure SHK (pin 5) to GND. That voltage decides the SHK divider
   (wiring table).
4. Note the polarity: normally RING is negative of TIP. Tie F/R to GND through 1 k and note which way round it is.
   Then tie F/R to the module's +VDC through 1 k and check again. The level that gives RING negative is the F/R
   rest level: set it in menuconfig (`GRIDLINE_FR_REST`, default 0). The module's datasheet contradicts itself on
   this. Some older 2500 keypads only work the right way round; the GRiD's modem has a bridge and doesn't care.
5. Power off. Wire the ESP32 as in the table.

### 2. With the 2500

1. Power up with the console open. The banner shows the board variant, the pins and `ES8388 found`.
2. **Dial tone:** lift the handset. You should get `HOOK off` and hear dial tone. Hang up: `HOOK on` follows after
   0.6 s.
3. **Level:** off-hook, run `vol 33` and `tone mw` and measure TIP–RING on the DVM's AC volts (it floats and ignores the
   line's DC; a single scope probe to ground mostly shows DC and the converter's common-mode noise). Expect about
   0.4 V rms. Then `vol 24`, `tone auto`, and set `trim` (0–9 dB, 9 by default) until dial tone sounds right in
   the 2500.
4. **DTMF:** dial `201` on the keypad. The console shows `DIGIT 2 (DTMF)`, `DIGIT 0`, `DIGIT 1`, then
   `NUMBER 201 -> busy`, and you hear busy at 0.5 s on, 0.5 s off. Run `level 5` while holding a key: the row and
   column levels show the twist, and the in-level should be well above −40 dBFS. Raise `gain` if it isn't.
5. **Pulse:** tap the hookswitch 2 times, pause, 10 times, pause, 1 time, or press KEY4 in the same pattern. Each
   tap must be a quick break of 30–120 ms. The digits come out as `DIGIT n (pulse)`.
6. **Ringback:** dial `300`. Ringback plays at 2 s on, 4 s off. Dialing `5` gives reorder at once.
7. **Ringing:** hang up and run `ring 3`. Do it first with the 2500 alone, then with the GRiD's modem in parallel.
   The datasheet gives no REN, so this is the spec's open question: is about 46 V rms enough for the bell with both
   on the line? Watch the 5 V supply's current peaks while ringing, too.
   - On the scope: 20 Hz bursts of about 130 V p-p, 2 s on, 4 s off. RM (IO22) is high only during bursts.
   - Lift the handset mid-burst. The console prints `RING answered: stopped N ms after SHK` with N around 60. On the
     scope, trigger on SHK (SLIC pin 5) rising and check that RM falls well within 500 ms.
   - If the ring trips without anyone lifting the handset, the trip filter needs to be longer: raise
     `GRIDLINE_RINGTRIP_MS` (60 ms by default).
8. **Timeouts:** leave the handset off: reorder after 30 s, then silence after 60 s more.

### 3. The modem, with the GRiD

1. Barrel jack in, console open, the 2500 hung up. On the GRiD: `SERLINK /D:300`, or with `/B:300` first, which asks
   the least of the line.
2. The console shows the digits, `NUMBER 300 -> modem`, one ring, `STATE data`, a few lines of `MODEM sends`,
   then `MODEM CONNECT` with the speed. The GRiD prints `Connected: CONNECT 2400`. `modem` shows how clean its signal
   is: 2400 needs about 18 dB, 1200 about 10.
3. **If it never connects,** the `MODEM sends` lines say what the GRiD sends: about 1270 Hz means a 300-baud carrier
   that is only weak (`dBFS` below about −46); nothing in 900–1500 Hz means it doesn't hear ours (`carrier -3`, and
   try again).
4. **Bytes from the GRiD:** run `CLAUDE`. With no gridlink it gets no answer, but its first frame shows on the
   console as `MODEM heard`, starting `47 01` and with readable text in it.
5. `SERLINK /U` hangs up: `MODEM call over`, `HOOK on`.
6. **End to end:** close the console, start gridlink with `--bridge gridline`, dial again, then run `CLAUDE`.

For the tones' spectrum, use the 7L5 with the L3-1, which covers the voice band; the 2755AP starts far above it.
On VR or TIP–RING, look for each tone's pair at the right levels and nothing else, and look at 1004 Hz for
harmonics. The scope's FFT will do for a quick look.

### Bluetooth, with a cell phone

1. `bt`: the box's address, and how much memory is left.
2. Dial `*28`, hang up, and pair from the phone's Bluetooth settings. The display's six figures must be the phone's. The
   idle display then says `BT: cell`.
3. Call the cell phone from another one: the line rings. Pick up; both sides should hear each other.
4. Dial 9 and a number you know. If one side is faint or harsh, `cell hear N` and `cell talk N`.
5. After some minutes on a call, `cell`: the slips count up slowly (a few a minute), the gaps hardly at all.

### 3. With the GRiD

1. Plug the GRiD's line jack into the SLIC (the 2500 can stay in the GRiD's second jack).
2. Run a terminal program on COM1 at 2400 baud.
3. Type `AT` and get `OK`. Then `ATX4`: X4 makes the modem wait for dial tone and listen for busy.
4. **`ATDT300`:** on the console, `HOOK off`, the three DTMF digits, then `NUMBER 300 -> ringback`. The modem waits
   out S7 (its carrier wait, 30–50 s), then reports `NO ANSWER` or `NO CARRIER` and hangs up (`HOOK on`).
5. **`ATDT201`:** the modem reports `BUSY`. **`ATDP201`** does the same by pulse dialing. The digits show as
   `(pulse)`.
6. **No dial tone:** with the SLIC unpowered, `ATDT300` gives `NO DIALTONE`. That checks that X4 really waits for
   dial tone.
7. **The modem's DTMF:** if digits go missing, run `level 10` during `ATDT300` to see the level and the twist, and
   try `ATS11=95` (slower dialing).
