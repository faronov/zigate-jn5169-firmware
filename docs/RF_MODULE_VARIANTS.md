**English** | [Русский](RF_MODULE_VARIANTS.ru.md)

# RF module variants (`RF_MODULE=…`)

The same JN5169 firmware runs on modules with and without an external
PA/LNA front end (FEM). A FEM amplifies whatever the chip drives into it, so
the chip's TX power must be capped per module, and the FEM's control lines
must be on only when a FEM is present. This firmware therefore takes the
module as a build-time variant. The image applies that module's limits at
boot, never sets the TX power above them and reports the variant it was
built for.

Status: **built and host-tested; not measured on hardware.** No module was
available in the lab; see "Hardware checks" below.

## What the stock firmware does

`RF_MODULE=LEGACY` is the default and leaves this unchanged:

- At every boot it calls `vAppApiSetHighPowerMode(APP_API_MODULE_HPM05, TRUE)`
  (`app_start.c`). HPM05 is NXP's mode for the **JN5168**-001-M05 module.
  On the JN5169 MiniMac, `vMiniMac_SetHighPowerMode()` with any non-zero
  module type sets the RFTX and RFRX FEM-control bits of the system control
  register. Disassembly shows the same `0x02000000`/`0x01000000` bits that
  `vAHI_HighPowerModuleEnable(TRUE, TRUE)` sets. The FEM control outputs are
  therefore on even on modules without a FEM.
- It never calls `vAppApiSetComplianceLimits()`. The MiniMac's limits keep
  their unlimited default (`0x7F`), so the PHY maximum, +10 dBm drive,
  applies on every channel. On a FEM module nothing stops the host from
  overdriving it.
- `0x0019` (`SET_CE_FCC`) lets any host switch the module mode at run time,
  unvalidated.

## Variants

Limits are chip drive levels in dBm passed to `vAppApiSetComplianceLimits`.
They are not EIRP: a FEM adds its gain, and the antenna adds its own. The
MiniMac applies them on every channel and power change. Disassembly of
`vMMAC_SetChannelAndPower` shows it caps the requested power to the limit of
the current channel, so a channel change to 26 lowers the power by itself.

| `RF_MODULE` | ID | Region | Max ch 11–25 | Max ch 26 | CCA (raw) | FEM control | Source |
|---|---|---|---|---|---|---|---|
| `LEGACY` (default) | 0 | – | +10 (PHY max, no limit set) | +10 | stack default | **on** (HPM05) | stock firmware |
| `JN5169_M00_ETSI` | 1 | ETSI | +8 | +8 | 48 | off | NXP `vAHI_ModuleConfigure` |
| `JN5169_M03_ETSI` | 2 | ETSI | +8 | +8 | 48 | off | NXP |
| `JN5169_M00_FCC` | 3 | FCC | +8 | +4 | 48 | off | NXP |
| `JN5169_M03_FCC` | 4 | FCC | +8 | +4 | 48 | off | NXP |
| `JN5169_M06_FCC` | 5 | FCC | 0 | −10 | 81 | on | NXP |
| `EBYTE_E75_ETSI` | 6 | ETSI | +8 | +8 | 48 | off | NXP M00 ETSI limits |
| `EBYTE_E75_FCC` | 7 | FCC | +8 | +4 | 48 | off | NXP M00 FCC limits |
| `ZHWG11LM_SKY66112` | 8 | product | −2 | −10 | 97 | on | Lumi-Router-JN5169 (below) |

- **NXP modules** use NXP's own table,
  `Components/HardwareAPI/Source/AHI_ModuleConfiguration.c` of JN-SW-4170
  v2395, through `vAHI_ModuleConfigure()`. The host tests build that file
  for every variant and check that what reaches the radio API equals what
  the firmware reports and enforces.
- **Ebyte E75-2G4M10S** is a JN5169 module without a front end. It gets NXP's
  standard (M00) limits for the chosen region. Ebyte's own certification
  limits were not available; check them for your product.
- **Aqara ZHWG11LM**: the gateway's Zigbee module drives a Skyworks
  SKY66112-11 FEM. The values follow igorlistopad/Lumi-Router-JN5169, which
  matched them to the original module firmware:
  - −2 dBm drive on channels 11–25 (Skyworks' recommendation against high
    TX current; about +20 dBm at the FEM output per the datasheet,
    excluding board losses and antenna gain);
  - −10 dBm on channel 26;
  - CCA 97 to account for the ~11 dB LNA gain.

Not provided:

- **JN5169-001-M05**: v2395 defines no such module. M05/HPM05 is a JN5168
  module, and the stock HPM05 call is a leftover from it.
- **M06 for ETSI**: NXP's table has only an FCC entry for the M06. Using it
  under ETSI needs its own assessment.
- **Antenna diversity**: none of these modules has two antenna ports, and
  NXP's table does not enable it. It stays off.
- **Plain gateway modules** such as the Xiaomi DGNWG05LM (no FEM): use the
  standard variant for the region. Lumi-Router sets +10 dBm for that
  gateway, while these variants cap at NXP's +8.

## What a variant build changes

1. **Boot**: `RFMODULE_vConfigure()` replaces the HPM05 call. It applies
   NXP's module entry, or the compliance limits for the non-NXP variants, and
   sets the FEM control outputs on for FEM variants and **off** otherwise.
2. **TX power** (`0x0806`): as the stock image, any byte is taken (its low
   six bits as dBm, as the radio takes them) and answered with status 0 and
   the applied code in `0x8806`, here clamped to the variant's channel
   11–25 limit and to +10 dBm, the largest code that reads back (Zigbee2MQTT
   stops at start when its `transmit_power` SET fails). Before, a code above
   the limit was refused. A persisted TX power record from another build
   above the limit is still rejected and not applied. Channel 26 is capped
   further by the MiniMac. The hub images clamp the same way to +10 dBm
   (`LEGACY`); the default image keeps its exact-code check (values 11–31
   and from 64 refused).
3. **`0x0019` SET_CE_FCC** returns `INCORRECT_PARAMETERS` and changes
   nothing: the front end is fixed by the build.
4. **Report**:
   - `0x0D2D` → `0x8D2D`, empty request, diagnostic capability bit 21. The
     response is 27 bytes: `version (1), status, variant ID, flags,
     tx_max:i8, tx_max_ch26:i8, CCA, name[20]` (ASCII, NUL-padded).
   - Flags: bit0 FEM control on, bit1 ETSI, bit2 FCC, bit3 NXP module table,
     bit7 legacy HPM05 without limits.
   - The hub image also reports variant ID, flags and both limits in
     `0x8D30` bytes 57–60 ([HUB_NCP_ABI.md](HUB_NCP_ABI.md)), in every
     build, `LEGACY` included.

The limits are set before the stack starts (`vAHI_ModuleConfigure` or
`vAppApiSetComplianceLimits`, as in NXP's examples). The stack's start
(`ZPS_eAplAfInit`, a network start) resets the MAC and PHY, so after every
network start, a resumed one at boot included, the main loop applies the
persisted `0x0806` value (never above the limit), then reads the PHY's TX
power back and brings it down to the limit of the operating channel if
anything left it higher.

The variant adds no RAM: everything is a compile-time constant. A `LEGACY`
build is byte-identical to the stock image.

```sh
RF_MODULE=JN5169_M06_FCC sh scripts/build.sh all
HUB_NCP=1 RF_MODULE=ZHWG11LM_SKY66112 sh scripts/build.sh all
HUB_NCP=1 RF_MODULE=JN5169_M00_ETSI sh scripts/build.sh all
```

The Makefile refuses unknown values and non-JN5169 chips. CI builds every
variant and uploads the hub images of `ZHWG11LM_SKY66112` and
`JN5169_M00_ETSI` (artifact `zigate-jn5169-gp-proxy-hub-ncp-<variant>-<sha>`).
`JN5169_M00_ETSI` fits a JN5169 module without PA/LNA in the EU, such as
the module of a Xiaomi plug: +8 dBm, CCA threshold 48, FEM off. A clean
pinned-BA2 build of it (hub image, with the host compatibility fixes:
stack-record check and write hold, modes off for a stock host, `0x0806` clamped):
BIN 271644 B, sha256
`a9082f2a5a4bde4c858173a0167a7a692817671c8ff1a3195b5440c3c9c7ce38`, linker
RAM margin 76 B (the image that ran on hardware, before these fixes:
`bef68eae…`). `ZHWG11LM_SKY66112` hub image: BIN 271552 B, sha256
`cf58895662892e904f49ced00b5b41b396a81077f78dcfa5d610453a0b4aa145`.

## Regulatory notes

- The limits bound the chip's drive. Conducted and radiated power depend on
  the module, the FEM, board losses and the antenna. Compliance is that of
  the certified module or product, in the configuration it was certified
  in.
- Choose the region variant for the market the device is used in. The FCC
  variants reduce channel 26 for the restricted band above 2483.5 MHz; the
  ETSI variants do not.
- A FEM variant on a board without that FEM, or a standard variant on a FEM
  board, is a wrong build. The second can overdrive the FEM. The firmware
  does not detect the module: nothing in the v2395 API reports which module
  or FEM is fitted, and probing FEM control lines is not safe.
- `LEGACY` stays the default so existing images and qualifications do not
  change. New boards should be built with their variant.

## Hardware checks still to do

For each FEM variant (M06, ZHWG11LM) with a spectrum analyser or power
meter, on channels 11, 15, 20, 25 and 26:

- conducted power at the antenna port after a `0x0806` SET to the maximum
  and to −32;
- refusal of a code above the limit;
- the RFTX/RFRX lines toggling with TX and RX;
- CCA behaviour next to a busy Wi-Fi channel.

For a standard variant: the same power points, with the FEM lines staying
low.

## Credits

- NXP Semiconductors: the JN5169 module table and the
  `vAppApiSetComplianceLimits`/`vAHI_HighPowerModuleEnable` APIs (JN-SW-4170
  v2395, NXP license, already part of this tree).
- [igorlistopad/Lumi-Router-JN5169](https://github.com/igorlistopad/Lumi-Router-JN5169)
  (Apache-2.0), `src/app_router_node.c` lines 79–95: the ZHWG11LM
  SKY66112-11 limits, CCA threshold and FEM enable, and their rationale.
  Only those published values were used. The implementation here is our
  own, on the NXP API; no code was copied.
