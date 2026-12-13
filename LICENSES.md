# Licensing and provenance

Aspem is independently maintained from the EmuGII project by ExistOS-Team.
Its original Git history is retained; upstream baseline:
https://github.com/ExistOS-Team/EmuGII/commit/c1d2400d5bf5b6b5868792f61bdf2fe25be5dc99

- **Aspem original contributions and EmuGII board-model code**: GPL-2.0-or-later, unless an existing file specifies different applicable terms. Preserve every copyright and license notice.
- **QEMU**: the pinned submodule at `ThirdParty/qemu` retains its own COPYING, LICENSE and file-level licenses. The QEMU project describes QEMU as GPL version 2 software with some files under other licenses. No blanket relicensing is implied.
- **Other inherited material**: original file-level notices and applicable licenses remain authoritative. Removing duplicated or guest-specific files does not change the provenance of retained code.
- **Guest firmware and NAND images**: not provided in the current source tree or distribution package. Users supply their own authorized images. Historical upstream commits are preserved without modification; their historical artifacts are not a new Aspem firmware distribution.

Before distributing a binary release, provide its complete corresponding source, including the exact QEMU revision, modifications, build scripts, applicable license texts and notices. A package alone is not evidence of completed release-license review.

The full GNU GPL version 2 text in LICENSE is copied unchanged from the pinned QEMU COPYING file.
