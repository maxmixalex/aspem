# Aspex hardware model migration

Source: [Aspex 2d83d69](https://github.com/maxmixalex/aspex/commit/2d83d698117b7f42817442387f004f5af1176e04).
Original EmuGII baseline: c1d2400d5bf5b6b5868792f61bdf2fe25be5dc99. QEMU: 29e39cbdfe8432ac9d2b3bfb944a32c76afe33b8.

All 20 patches were applied directly to the maintained src/ overlay in lock order.
No second model-patch stack or Aspex runtime/installer is required.
Before formatting, 51 overlay files matched the Aspex final source hashes.
The board file intentionally retains Aspem's explicit-media cleanup and also
receives both reset-lifecycle patches. QEMU-owned integration files remain
covered by the pinned dependency and pre-existing integration patches.

| Patch | Original SHA-256 |
| --- | --- |
| patches/01-icoll-subword-alias.patch | b80afc19680d74cf078969001bc1f3bf7224f0587a29960caa538f5d1101dfe6 |
| patches/02-hbus-completion.patch | e09fe0888faa81c0a303c60bedee7335a1fc4abe11c4ed821c7463d48ecdf7c8 |
| patches/03-apbh-gpmi-irq-or.patch | 54a3085acc7c123c8f22b99065156f70b7c9fee6316c63b15c39270ecda21936 |
| patches/04-uartdbg-irq-transition.patch | e3a484b2805b3876bbfe854e04301a02da4f03ad78a08a9dab18c366abf50fae |
| patches/05-timcount-subword.patch | 8bf3546eced71d9a1a05899cf3a93032edad9a41d8679df4bbe20683bfd0aab6 |
| patches/06-lradc-battery-automatic.patch | 8b6b50ad4634998f06eea08f5e22587ec8450d390567b11725ed74c40e2762f4 |
| patches/07-external-usb-power-phy.patch | f7c63190fe70688d6f03b935fc045de679d703fba2ad47257016cef7dcd99f4b |
| patches/08-pll-lock-completion.patch | eee2e2574445311aa1c520c8d4d5bfff1a9595c44a58294810b15d7c56d6b355 |
| patches/09-usb-dtd-stock-path.patch | 73bd08c6339d17b3300ce727a3ba323a7c57a615f0029f483cf3a8628ec57896 |
| patches/10-nand-u0d-profile.patch | e7bc94170e7b8b97057c0c7e43aea967824d13ef35562b3f8177437397cc8535 |
| patches/11-lcd-packed-interface.patch | 397cc3b8870267f67a90ab481ebe4acf901d87c0ef8387f559483b12f88e76ac |
| patches/12-lcd-transfer-count.patch | a533acd3cdf7c2f38cc992c65b0dc993afe013b5aa3a3ef31cc45a68a5b07c71 |
| patches/13-board-reset-lifecycle.patch | a3ddb30a0e3191f6650ca01d0f07acb5afb82dd274860d20e11fabe7aae9b095 |
| patches/14-functional-sb-reset.patch | f3619c45793507bcfd172548d1f5d6adcf171cdb02e2d199c9e9b776b5f57cf5 |
| patches/15-uartdbg-tx-fifo.patch | 79338017ec115613ba90b6453778b82ed8236fbf6cb4aed47b602a1be10c857f |
| patches/16-external-physical-inputs.patch | dfa8df8a31b109e2db84055185cb8ad8cc57600d2e53d13a8e8fee609ee33928 |
| patches/17-rtc-persistent1-general.patch | b650e7a3b6bda4f6fa3c65c5524a78325c3f5ccf9ee6b59f99a630393db2cec0 |
| patches/18-usb-control-setup-stall.patch | 767c72a3cea256629162d82f95f0bec5cd420e72b5ccc21d67f940a214c3c829 |
| patches/19-explicit-chip-nand-profiles.patch | 014fb071e75965a6cd5a5fb5077e041e9fdb903beb65c2154f722cd9aad773f2 |
| patches/20-nand-program-bits.patch | 393b78f9e8b6160ebbdf511257db04838db4f93566bc2e84e59d0ea4b13b6cf8 |

The port includes focused synthetic RTC, USB, power/GPIO, NAND profile,
and NAND program/erase regression tests in the existing qtest suite.
These checks do not establish original Boot ROM execution or physical ECC.
