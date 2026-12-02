<p align="center"><img src="docs/branding/logo-256.png" width="128" alt="WinRepair Toolkit"></p>

# WinRepair Toolkit — offline Windows diagnostics and repair

> *By Tynychsoft.* 🇷🇺 [Читать по-русски](docs/README.ru.md) · 📖 [Introduction / Знакомство](docs/INTRO.en.md)


A single `WinRepair.exe`, no installation: diagnose and repair a Windows that will not boot — from WinPE, WinRE, or straight from a running system.
It works with several installed systems at once (C:, D:…) and needs **no** .NET, PowerShell or VC++ Redistributable.

![WinRepair Toolkit main window](docs/screenshots/overview.png)

**What it does:** "What happened?" wizard, offline registry editor (regedit-style), BCD and boot options, startup items and services (Autoruns-style), removal of programs that block Windows from starting (e.g. an antivirus), offline file explorer, **data rescue** (copy with verification, disk imaging like ddrescue, deleted-file and lost-partition recovery, shadow copies), **Windows password removal / account unlock**, a **disk partition manager** with partition-table backup, BitLocker and storage drivers, Windows updates, user profiles and accounts, detailed system information, WinRE, **its own bootable WinPE USB stick** with WinRepair autostart, **one-click undo of all session changes**, repair playbooks, reports. The interface is in English and Russian (button at the top right).

![Tool buttons on the tabs](docs/screenshots/repair-tools.png)

## ⬇ Download

| File | For |
|---|---|
| [**WinRepair_x64.exe**](../../releases/latest/download/WinRepair_x64.exe) | 64-bit Windows 10/11 and WinPE/WinRE — **main file** |
| [WinRepair_x86.exe](../../releases/latest/download/WinRepair_x86.exe) | 32-bit systems |
| [WinRepair_arm64.exe](../../releases/latest/download/WinRepair_arm64.exe) | Windows on ARM (Snapdragon and other ARM64 PCs); required for their WinPE/WinRE — the x64 build will not run there |
| [Full package (zip) and checksums](../../releases/latest) | both exe files, repair playbooks, documentation, SHA-256 |

**Quick start:** download `WinRepair_x64.exe` → run it **as administrator** → pick the *Target OS* (to repair another disk, choose the offline system). For WinPE/WinRE: copy the file to a USB stick and run it from there.
Windows SmartScreen may warn about an unknown publisher (the exe is not code-signed yet): *More info → Run anyway*. You can verify the file with the SHA-256 value in the release.

All versions and changes: [Releases](../../releases) and `CHANGELOG.md`. Found a bug? Open an [issue](../../issues).

---

## Features
The buttons are grouped into **6 tabs named after what happened**: pick the tab by the symptom — it holds both the checks and the repairs. Not sure where to start? The purple **"What happened? ▾"** button at the left of the Target OS row opens 8 symptoms with one-click checks. The tab colour: teal — start, orange — most changing actions, blue — mostly checks, green — protection and undo. Every tool works with the **Target OS** chosen at the top: the running Windows or an offline Windows on another disk (not WinPE itself). 🆕 — new in 1.0.5.

| Tab | What is there |
|---|---|
| **1 Start** | "What happened?" wizard, repair playbooks, full diagnostics + HTML report, system information |
| **2 Won't boot** | boot check, BCD editor, EFI partition, Windows updates, revert pending operations, Secure Boot certificates, WinRE, bootable WinPE USB stick |
| **3 Blue screen and crashes** | blue screens and dumps, BSOD code reference, services and drivers, memory test, devices with errors, event logs |
| **4 Windows misbehaves** | DISM/SFC check and repair, Start and taskbar, printing, network, infection fix wizard, startup, installed applications, user profiles |
| **5 Disks and data** | disks and SMART, partition manager, BitLocker and storage drivers, **data rescue** (6 tools), offline explorer |
| **6 Access and rollback** | 🆕 "Changed by WinRepair" (everything that can be restored, in one window), password removal, accounts, offline registry, command prompt, command catalog, restore points, System Restore, backups, saving logs |

"Undo this session's changes…" and "About WinRepair" are always visible at the bottom right of the panel.

### 1 Start
* 🆕 **Quick check** — at start-up the program reads a few files of the target Windows and puts a coloured dot on the tab with a finding (pending update operations, recent blue screens, low disk space). **Recent ▾** — the last functions run, one click to run again. **Mode: simple / expert** — the simple mode shows only the main buttons.
* 🆕 **"What happened? ▾" button** — at the left of the Target OS row (F2, Alt+W): a panel of 8 symptoms (does not boot, blue screen, slow/freezes, no internet, Start does not work, does not print, updates fail, files are missing) opens over the tabs; one choice runs the read-only check for that symptom ("Files are missing" opens the data rescue wizard). The log stays visible at the bottom.
* **"What happened?" wizard** — pick a symptom (does not boot, blue screen, disk not visible, suspected malware, no network, slow/reboots, updates fail, temporary profile) and a target OS. Read-only checks (BitLocker, SMART, GPT/ESP and BCD, hives, pending operations, CBS.log, WinRE, the last BugCheck from a dump, events, startup items, policies, hosts, proxy, services, network, recent updates, profiles); findings sorted by severity and coloured (red — problem, orange — attention, green — fine) with a recommended action that opens the right tool. Every action asks for confirmation and is logged. The result is saved as `triage.txt` / `triage.json`.
* 🆕 **"Does not boot after an update…"** — one button in the wizard (and in the BSOD code reference) runs a 5-step playbook: BitLocker check and where to get the recovery key → show the latest update and offer to uninstall it → revert pending operations → check BCD and the EFI partition → pause updates for 7 days. Every change is confirmed; meant for 0xc0430001, UNMOUNTABLE_BOOT_VOLUME and the "Undoing changes" loop.
* **Repair playbooks** — step-by-step procedures from `*.wrp` files (see below).
* **Full diagnostics + HTML report** — 9 modules in a row, a health score, problems on red and passed checks on green, codes explained (device problem codes, events, BSOD, DISM/SFC).
* **System information** 🆕 — model, serial number, UUID, OEM key in firmware, OS (also offline), processor, board/BIOS/Secure Boot/TPM, memory modules by slot, video and drivers, monitors via EDID, disks with SMART, volumes, network, battery wear, temperature sensors (disks, ACPI thermal zone); export to HTML/TXT. No WMI — works in WinPE.
* **System snapshot**, **memory** (SMBIOS modules and Windows memory test results), **network diagnostics** (adapters, IP, gateway, DNS, connection test to a host and port). Read-only.

### 2 Won't boot
* **Boot check** (BCD, GPT/MBR, ESP, WinRE) and **BCD / Boot** editor — finds BCD stores on all volumes (including ESP and hidden partitions), entry list and editing, backup/restore, `bcdboot`, boot modes (Safe Mode variants, boot log, VGA, debug, no driver-signature check, testsigning…), reboot (also into WinRE). The store is backed up automatically before any change.
* 🆕 **Revert pending update operations** — `DISM /RevertPendingActions` in one button (a common cause of the "Undoing changes" loop); registry hives are copied first.
* **Windows updates** 🆕 — installed updates (from the CBS registry, language-independent) and the installation log with error codes explained; uninstall the selected or latest update via DISM, also from WinPE when Windows does not boot; revert pending operations, pause updates (7/35 days), reset Windows Update.
* **Secure Boot: 2023 certificates** — are the new KEK/db certificates installed (the 2011 ones expire in 2026).
* **WinRE** — enter WinRE on next boot, create/repair the WinRE BCD entry, WinRE + WinRepair (a copy of `winre.wim` that tries to start WinRepair first — if recent Windows 11 protects the image files and the standard WinRE menu opens instead, use the **WinRepair** tile under "Troubleshoot" or "Advanced options" → "Command Prompt" → `winrepair`; firmware-aware — `winload.efi`/`winload.exe` for UEFI/BIOS, avoids BitLocker-encrypted volumes); exit to the standard WinRE menu.
* **Bootable WinPE USB stick** — one button builds your own WinPE where **WinRepair starts first automatically** — no third-party WinPE packs needed. Base: a Windows install image (ISO, `boot.wim`, folder or install stick — no ADK needed), **ADK WinPE** or this system's `winre.wim`; System Restore (`rstrui`) works offline from it. Boots in UEFI with **Secure Boot left on** and in BIOS (Legacy). The built image is for your own use — the Microsoft licence does not allow redistributing it.

### 3 Blue screen and crashes
* **Devices with errors** (problem codes explained), **BSOD: events and dumps**, **dump analysis** (header; `!analyze -v` if `Tools\cdb.exe` is present), **BSOD code reference** (25 typical codes: what it means, first step; 🆕 UNMOUNTABLE_BOOT_VOLUME and the 0xc0430001 boot error are linked to the "Does not boot after an update" playbook), **System / Application errors** (offline — from `*.evtx`).
* **Services and drivers** — every service and driver of the current or offline Windows with company, installation date and file; "Disable recently added…" with one button (Microsoft's advice for a blue screen); start type with "restore as it was"; components Windows cannot start without are never disabled; device class filter drivers (UpperFilters/LowerFilters) — a filter without a driver after an antivirus was removed is a common cause of 0x7B; the probable driver from every small blue screen dump (without a debugger) and the last driver in the boot log (ntbtlog.txt); Windows services restored to their default start types; removal of third-party driver packages from the driver store with a copy and undo.

### 4 Windows misbehaves
* **Integrity check / REPAIR integrity** — DISM and SFC (for an offline Windows `/Image:` and `/offwindir`; optional DISM `/Source`); on Windows 7 only SFC.
* **Infection fix wizard** — Winlogon Shell/Userinit, IFEO, AppInit, policies, proxy, hosts, key services, file associations, SafeBoot, Windows Update reset, network/WMI reset, pending operations, hive replacement from RegBack.
* **EFI partition, Start and taskbar, printing, memory test** — EFI partition: free space, moving manufacturer files and old loaders to a copy with undo, the Microsoft workaround for update error 0x800f0922 (EspPaddingPercent); Start and taskbar: restart Explorer, re-register Start, the taskbar, search and Settings, reset the Store cache; printing: clear a stuck queue, disable third-party port monitors and print processors with undo; Windows memory test: schedule and read the result.
* **Startup and services (Autoruns + msconfig)** — Run/RunOnce, Startup folders, Winlogon, IFEO, AppInit_DLLs, BootExecute, services, drivers, scheduled tasks; "file missing / suspicious" marks, quick filter, reversible disable, delete, edit, clean boot with rollback, CSV export.
* **Installed applications** — programs of the current or offline Windows; forced removal of an app that stops Windows from starting (startup disabled, folder quarantined, uninstall entry deleted with a `.reg` backup).
* **User profiles** 🆕 — temporary-profile logons (`.bak` entry), a wrong profile path, a damaged `NTUSER.DAT`: entry fix per Microsoft's procedure, path change, folder permission fix, profile re-creation (the old folder is kept) and copying documents into the new profile. For the current and offline Windows, with backup and undo.

### 5 Disks and data
* **Disks, SMART, file system errors** — read-only check (extended mode adds `chkdsk /scan`).
* **Disk partitions (diskpart)** — partition manager for WinPE/WinRE with a visual size bar: create, delete, format (NTFS/FAT32/exFAT), assign/remove a letter, set active (MBR), shrink/split, extend, convert GPT↔MBR. 🆕 **Partition table backup**: before every operation (except letter changes) the program saves the MBR, both GPT copies and the EBR sectors to a `.wrpt` file with SHA-256; "Restore table from backup…" brings back a deleted partition or a cleaned disk (checks the disk's size, sector size and serial first). Formatting cannot be undone.
* **BitLocker and storage drivers** — for a disk that is not visible or a 0x7B blue screen: unlock with a recovery password/password/.bek key (secrets are never logged), status, suspend/resume/lock; devices without drivers (hardware IDs), finding storage INFs, `drvload` in WinPE/WinRE, `DISM /Add-Driver` into the offline Windows. 🆕 Colour-coded volumes and sections.
* 🆕 **Data rescue** — six tools; the source disk is only read, results go to **another physical disk**:
  * **"What happened to the files?" wizard** — eight data-loss situations (deleted, formatted, RAW/missing partition, dying disk, Windows does not boot, damaged or encrypted files, deleted partition, image file): what to do, what NOT to do, and buttons that open the right tool in the right mode.
  * **Copy files with verification** — for a disk that still reads but has bad spots: 1 MB unbuffered blocks split down to 4 KB around errors, timeouts for hung reads, unreadable parts zero-filled and mapped, SHA-256 while reading and re-read verification; documents and photos first; resume; report, `.sha256` and `_bad.csv`.
  * **Create a disk image** — sector-by-sector image of a disk or volume like GNU ddrescue: 4 passes (forward, reverse, trimming of bad-spot edges, scraping), a ddrescue-compatible `.map` with resume, "used space only" mode (NTFS/FAT/exFAT maps, sparse file), temperature and SMART watch with pause on overheating, SHA-256 and a report.
  * **Mount an image (.img) as a disk** — read-only, volumes get letters; the file is restored byte-for-byte on detach.
  * **Shadow copies** — snapshots of volumes (previous versions of files): open in Explorer or copy a folder or file out of a snapshot.
  * **Find deleted files** — by file-system records (NTFS $MFT including compressed files, FAT/FAT32/exFAT directory entries — names, folders, dates, recovery chance) or by signatures (JPEG, PNG, PDF, Office, ZIP, RAW photos CR2/CR3/NEF/ARW/DNG…, MP4/MOV, MKV, PST, RTF and more — 18 formats with exact size); lost partition search (wiped partition table, RAW disk); search inside an image file; CSV export of the list; structure check of recovered files.
* **Offline file explorer** — tree and file list of any Windows on the disks: copy, cut, paste, rename, new folder, search with masks, properties, take ownership; deletion goes to a reversible quarantine `WinRepair_Removed`, Windows files need a second confirmation. 🆕 Highlighted address bar, colour-coded list (folders, links, Windows files, quarantine, hidden) and status line.

### 6 Access and rollback
* 🆕 **Changed by WinRepair** — one window with everything the program changed in the selected Windows and saved for undo (service and driver start types, device filters, removed driver packages, EFI partition files, print modules, quarantine, the session journal); restore one item or all of them.
* **Windows password removal / account unlock** — for an offline Windows (from WinPE/WinRE): local accounts from SAM; clears the password, enables a disabled account, clears a lockout. SAM is backed up first; no new password is set or logged; Microsoft accounts cannot be reset offline (flagged).
* **Accounts** 🆕 — local users and Administrators members; for the current Windows — enable/disable, unlock, make or remove administrator, "password never expires", create a local administrator, set a password, delete an account; for an offline Windows — enable/disable/unlock via SAM. The last administrator and the signed-in account are protected.
* **Offline registry** — several systems loaded at once (C:, D:…), each as its own branch; addresses like `D:\SYSTEM\ControlSet001`; all system hives and every profile's NTUSER/UsrClass; create/edit/delete/rename, search, favourites, `.reg` export. Every hive is copied before loading, every change is confirmed, backed up and logged.
* **Command prompt (administrator)** — an elevated `cmd` console (in WinPE/WinRE immediately, in a running Windows via UAC) in the root of the target OS, with a hint about drive letters.
* **Command catalog (84 commands)** — filter by category, parameter fields, exact command line. **Every run needs separate confirmation**; dangerous operations (`bcdboot`, `bootrec /fixmbr|/fixboot|/rebuildbcd`, `chkdsk /f /r`) ask twice. Output goes to the log and to `Data\Reports\<time>_cmdNN\`; an audit log is kept in `Data\Logs\commands_<date>.log`. DISM/SFC switch to `/Image:` and `/offwindir` automatically for an offline target.
* **Restore points** (create, with an option to ignore the 24 h limit; status), **System Restore** (`rstrui`, offline from WinPE), **backups** of hives/BCD/files (view and clean up; one copy per system), **save logs and reports** to a disk (the WinPE RAM disk is wiped on restart).
* **Undo session changes** — the program keeps a journal of everything it changed (registry hives and `.reg` imports, files, BCD, quarantined items) and one button rolls it all back in the safe order; after a restart it also offers the changes of the previous session.
### Colours in every window
Buttons: blue — check (read-only), teal — opens another tool, orange — changes the system, red — dangerous, green — protection or undo, grey — service. List rows, summary lines and legends use the same colours; a yellow banner at the top of a window is its main warning.

### Windows on ARM
A native `WinRepair_arm64.exe` for Snapdragon and other ARM64 PCs; the WinPE builder and WinRE tools pick the matching architecture automatically.

### Playbooks
`*.wrp` files in `Playbooks\` next to the exe add **new repair procedures and symptoms without recompiling** (messages, questions, confirmations, commands, fixes, modules, custom checks). Every risky step is confirmed separately and logged. 🆕 The `update` step uninstalls the latest update, reverts pending operations or pauses updates. Seven playbooks are built in (including "Does not boot after an update"). Format and all step types: `docs/PLAYBOOKS.md`. Copy the `Playbooks` folder next to `WinRepair.exe` (to the USB stick or WinPE image as well).

### Safety
Confirmation before every change · backup before every change (hives, BCD, .reg of the branch, partition table) · quarantine instead of deletion · data rescue only reads the source disk · full change log. See `SECURITY.md` and `PRIVACY.md` (the program sends no data anywhere).

## Usage notes
* Log: `Data\Logs\WinRepair_<date>.log` (or `%TEMP%\WinRepair\` if the program folder is read-only). Reports: `Data\Reports\<time>_<module>\`.
* No UI: `WinRepair.exe /full [/out:folder]` — full diagnostics + HTML report.
* Optional: put `cdb.exe` (Debugging Tools) into `Tools\` for `!analyze -v` on crash dumps.
* Data rescue results, disk images and partition table backups are never written to the disk being rescued — keep a second disk or a large USB drive at hand.
* **Own WinPE stick:** format a USB stick as FAT32, press "Create a bootable WinPE USB stick with WinRepair…", pick the stick root, boot from it (Boot Menu, UEFI entry) — WinRepair opens by itself; "System Restore: rstrui…" rolls the installed Windows back to a restore point offline.
* **In WinPE:** boot WinPE, run the exe from USB/network, choose the installed Windows in "Target OS". Event logs are read from `*.evtx`, DISM/SFC/chkdsk use `/Image` / `/offwindir`, dumps are taken from `<OS>\Minidump`.
* **Language:** button "English" / "Русский" at the top right or `/lang:en`; the choice is stored in `WinRepair.ini`. Extra languages: `Lang\<code>.txt` (see `docs/LOCALIZATION.md`).

## Build from source
* **MSVC** (VS 2019/2022 + Windows 10/11 SDK): open *x64 Native Tools Command Prompt* → `build_msvc.bat` (x86: *x86 Native Tools*).
* **MinGW-w64** (MSYS2): `build_mingw.bat`.
* Core tests: `./run_tests.sh` (any g++).
Result: `build\WinRepair.exe` (static CRT, no external DLLs). Release package: `make_package.bat x64|x86|arm64` → `dist\WinRepair\` (ARM64: *ARM64 Native Tools* or the *x64_arm64* cross prompt). Details: `docs/BUILD.md`, `docs/RELEASE.md`.
GitHub publishing guide: `docs/GITHUB_GUIDE.md`. Contributing: `CONTRIBUTING.md`. CI and release workflows: `.github/workflows`.

## License
MIT — see [LICENSE.txt](LICENSE.txt). Free to use, modify and distribute, including commercially, keeping the copyright notice. The program changes system files and the registry of other Windows installations: keep backups (the program makes its own before each change).
