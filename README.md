# Xiaomi POCO F3 / Redmi K40 / Mi 11X (`alioth_mainline`)

**TL;DR:** Mainline Linux kernel bringup device tree for `alioth`
(Qualcomm SM8250-AC / Snapdragon 870) targeting LineageOS 24.0 / AOSP.

## Hardware summary

| Component | Hardware | Status |
|-----------|----------|--------|
| SoC | Qualcomm Snapdragon 870 (`sm8250-ac`) | Bringup |
| Display | Samsung AMS667XX01 (`1080x2400` DSC cmd) | Kernel patch in `sm8250-mainline` |
| Touchscreen | FocalTech FT8756 (SPI) | Kernel patch in `sm8250-mainline` |
| GPU | Adreno 650 (Mesa Freedreno / Turnip) | Bringup |
| Audio | WCD9385 + 2x CS35L41 | WIP |
| Wi-Fi / BT | QCA6390 (`ath11k_pci` / `hci_qca`) | Bringup |
| Modem / RIL | SDX55M | Not enabled yet |
| Camera / FP / Vibrator | CAMSS / FPC1020 / AW8697 | Not supported |

## Repositories required to build

| Path | Source |
|------|--------|
| `device/mainline/qcom-common` | `me-cafebabe-aosp-mainline/android_device_mainline_qcom-common` (`lineage-24.0` + `soc/sm8250` commit) |
| `kernel/mainline/sm8250-mainline` | Linux `v7.2.8` + `alioth` DTS/driver patches + Android patches |
| `vendor/xiaomi/alioth` | Firmware blobs extracted from stock MIUI/HyperOS (`TODO(maintainer)`) |

## Patches

Apply the shared patches in
`device/mainline/common/docs/KERNEL_PATCHES.md`.

Device-specific kernel patches (DTS, `panel-samsung-ams667xx01`,
`ft8756`, SM8250 audio/GPU/USB/UFS fixes) are carried directly in
`kernel/mainline/sm8250-mainline`.
