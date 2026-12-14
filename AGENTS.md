# AGENTS.md - device/xiaomi/alioth_mainline

Agents must read this file before touching anything in this repository.

Device tree for Xiaomi POCO F3 / Redmi K40 / Mi 11X (`alioth`, Qualcomm
SM8250-AC / Snapdragon 870) running LineageOS 24.0 / AOSP on a mainline
Linux kernel.

Layer: `mainline/common` -> `mainline/qcom-common` (`soc/sm8250`) -> this tree.

## Read first

| Task | Read |
|------|------|
| Bringup, kernel, boot, init, SELinux | `device/mainline/common/docs/README.md` |
| Qualcomm mainline layers | `device/mainline/qcom-common/docs/NEW_DEVICE.md` |
| Shared kernel patches | `device/mainline/common/docs/KERNEL_PATCHES.md` |

## Device quirks

- Virtual A/B (`AB_OTA_UPDATER := true`), stock Xiaomi ABL with boot
  header v3 (`boot` + `vendor_boot`, 4096-byte page size).
- `ramoops` reserved region verified at `0xb0000000` (size `0x100000`).
- Battery max float voltage is **4.45 V** (`voltage_max_design`). Never
  enable unpatched PM8150B charger code that defaults above 4.45 V.
- Display panel: Samsung AMS667XX01 (`k11a_38_08_0a`), 1080x2400 DSC
  command-mode AMOLED.
- Touchscreen: FocalTech FT8756 over SPI (`spi@990000`).
- Speakers: dual Cirrus Logic CS35L41 (`i2c@98c000`) + WCD9385 codec.
- Vibrator (AW8697) and fingerprint (FPC1020) have no mainline drivers yet.

## Hard rules

- No Android build, flashing, or hardware test without asking the human.
- Preserve original git authors on cherry-picks and document provenance.
- Do not copy the shared kernel patch table into `README.md`; link to
  `device/mainline/common/docs/KERNEL_PATCHES.md`.
- Do not add firmware or proprietary files to this repository.
