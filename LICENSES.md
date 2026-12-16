# Licensing and provenance

Aspem's source is GPL-2.0-or-later except where a file specifies other terms.
The original EmuGII notices in migrated hardware sources are retained.
Upstream baseline:
https://github.com/ExistOS-Team/EmuGII/commit/c1d2400d5bf5b6b5868792f61bdf2fe25be5dc99

The migrated hardware models include the Aspex changes documented in
docs/ASPEX-MIGRATION.md. The last QEMU-based reference is Aspem commit
bcc2ffe0e19bbc7c121cc041abec081fc9e7b6d9. It is not a native build dependency.

The ARM interpreter in native/arm and its public interface are adapted from
the MIT-licensed Orchard project at commit
d944100c3883c9a53e8df59ac65856df1c63876a:
https://github.com/maxmixalex/orchard-emu
The original MIT notice is in licenses/Orchard-MIT.txt.

Qt and OpenSSL remain separately licensed dependencies. Review their applicable
terms and the complete corresponding source and notices before distributing
binary packages. In particular, OpenSSL 3 uses Apache-2.0; a combined
distribution must use compatible terms (the GPLv3 option of GPL-2.0-or-later
source is compatible with Apache-2.0). No proprietary guest images are shipped.
The project retains its original GPLv2 license text and source grants.

## Native history

The independent native tree was first published on 2026-12-13. Inherited EmuGII and Aspex code was modified for the native device runtime on that date; original file-level notices and license grants remain in force. The previous development history is retained on the archive/pre-native-20261213 branch.
The native ARM core retains the Orchard MIT notice. This history reset does not change ownership or imply that inherited code was originally authored by Aspem.

## Faceplate typography

The original Jost Regular and Bold TrueType faces embedded in the Qt
frontend are distributed under the SIL Open Font License 1.1.
See licenses/Jost-OFL.txt for copyright and terms.
