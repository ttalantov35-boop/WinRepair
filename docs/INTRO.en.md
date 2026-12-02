<p align="center"><img src="branding/logo-256.png" width="120" alt="WinRepair Toolkit"></p>

# WinRepair Toolkit
### Windows won't boot? One file — and you're back in control.

*Tynychsoft presents*

---

## A familiar nightmare

A black screen. A blue screen. An endless reboot loop. An antivirus that "protected" the system right out of starting. A work PC with a deadline tomorrow.

Usually, that's when the quest begins: find a second computer, download somebody's WinPE build of unknown origin, juggle ten utilities that each do "a little bit". And the clock keeps ticking.

**WinRepair Toolkit answers all of that with a single file.** No installation. No .NET. No PowerShell. Just `WinRepair.exe`.

## What's inside

**🔧 A workshop for a sick system.** A regedit-grade offline registry editor. A BCD and boot-mode editor. Autoruns-style startup and services. An offline file explorer. Forced removal of the program that keeps Windows from starting. All of it aimed at *another* Windows that sits on a disk and can't switch on.

**🔑 Forgotten Windows password?** Reset or unlock a local account's password offline — straight in the SAM hive of the target Windows, so you sign in without reinstalling. (A Microsoft-account password can't be reset this way.) The SAM is backed up automatically before any change.

**💽 Disk partitions.** A built-in partition manager: create, delete, format, shrink, split, extend and assign a drive letter — with a visual bar, offline in WinRE/WinPE too. Before every operation the program saves a copy of the partition table: deleted the wrong partition or cleaned the wrong disk — "Restore table from backup…" brings the layout back. Every operation is confirmed.

**🛟 Data rescue.** Photos gone, the disk is clicking, the USB stick asks to be formatted? The "What happened to the files?" wizard tells you where to start and what not to do. Then: copy files with verification (bad spots skipped, every file checked by SHA-256), a sector-by-sector image of a failing disk like ddrescue (with a map, resume and a pause on overheating), mounting an image as a disk, shadow copies, and finding deleted files — by NTFS, FAT and exFAT records (with names and folders) or by signatures: photos including RAW, documents, video, mail. Lost partitions are found too. The failing disk is only read; everything is saved to another one.

**🩺 System information.** Model and serial number, processor, memory by slot, video, monitors, disks with SMART, battery and temperatures — on one screen and in an HTML report for the work order. Works in WinPE too.

**🔄 Updates, profiles and accounts.** Windows stopped booting after an update — one "Does not boot after an update…" button checks BitLocker, uninstalls the latest update, reverts pending operations, checks the boot loader and pauses updates. A temporary profile at logon — the profile entry is fixed the Microsoft way and documents are moved over. Need an administrator — enable an account, add it to Administrators or create a new one.

**⌨️ Administrator command line.** A built-in console with administrator rights: run `diskpart`, `sfc`, `dism` and other commands straight from the program.

**🧭 The "What happened?" wizard.** Not sure where to begin? Pick a symptom and the program checks BitLocker, disks, partitions, the bootloader, registry hives, updates, crash dumps, services and the network, then lists findings by severity with a recommended action. Nothing happens without your "yes".

**💾 Your own bootable WinPE stick.** One button gives you a USB stick that boots on its own and opens WinRepair first. No third-party builds. Even System Restore (`rstrui`) works right from it: roll Windows back to a restore point without ever booting it. Works with Secure Boot left on.

**↩️ One-click undo.** The program keeps a journal of everything it changed — registry, files, BCD, quarantine. Changed your mind? One button reverts it all in the safe order, even after a restart.

**📱 ARM, too.** A native build for Windows on ARM: Snapdragon laptops are no longer left without a tool.

**🛡️ Safety as a habit.** Confirmation before every action, a backup before every change, quarantine instead of deletion, a complete log. And not a single byte leaves your machine — the program sends nothing anywhere.

## How it looks in practice

1. Download `WinRepair_x64.exe`.
2. Press "Create a bootable WinPE USB stick with WinRepair…" — your own rescue media is ready.
3. Boot a "dead" PC from it — WinRepair opens by itself.
4. "What happened?" → symptom → findings → fix. Or a restore point via `rstrui`. Need files back — "What happened to the files?" on the "5 Disks and data" tab.
5. Something went wrong? "Undo this session's changes…".

Five steps instead of an evening of searching.

## Who it's for

- **People who fix other people's PCs:** technicians, admins, service engineers. One stick, every case.
- **People who fix their own:** no magic and no gambling — confirmations, and a way back.
- **People who like to understand:** every command is visible, every action is logged, every step can be checked.

## Facts and figures

- **6** tabs named after what happened — from "1 Start" to "6 Access and rollback", plus the "What happened? ▾" button with 8 symptoms
- **84** commands in the catalog, each run confirmed
- **18** file formats for signature search, **6** data-rescue tools
- **3** builds: x64, x86, ARM64
- **2** interface languages: English and Русский (add your own via `Lang\<code>.txt`)
- **0** dependencies and **0** bytes of telemetry
- **MIT** licence: use and modify freely

## Give it a try

Grab the latest version from [Releases](../../../releases), run it as administrator — and the very first diagnosis shows what one small file can do.

**WinRepair Toolkit · Tynychsoft**
