# Root volume and local session integration

[ADR-0023](../adrs/0023-root-volume.md) defines the volume layout.
[ADR-0024](../adrs/0024-local-sessions.md) brings persistent accounts,
passwords and the first multi-user policy ahead of general root writes.
Use the [runtime](libc.md), [storage](resources.md) and [application](users-and-shell.md)
results as the baseline. Each gate must leave recovery available.

## Dependency order

- [x] **V0. Volume boundary.** Share the checked sector and lease
  adapters across disk owners. Keep the FAT32 KVM and sanitized contracts,
  including the [verified cluster traversal](../benchmarks/storage/README.md).
- [x] **V1a. Host disk preparation.** `xmake build disk` creates
  `build/release/system.img` in release mode. It updates only the ESP
  on an existing image. The host verifies the partition layout and
  creates private root storage with e2fsprogs. A clean test image passed
  `python3 scripts/system_disk.py build/release/system.img --check`.
- [x] **V1. Single drive.** Build GPT with one ESP, one unused MSR and
  a standard ext2 partition. Verify the two UEFI paths and the transition
  from firmware to VT-d plus MSI-X on the boot device. Test GPT corruption,
  redundant header disagreement, overlapping entries, raw-mode denial,
  last-sector access and unchanged bytes outside the root partition.
  The host `block-contracts/virtio` and four-vCPU KVM `system/root`
  passed. Refreshing the split-file ESP with the standalone EFI image
  changed only the ESP. Guest edits changed only the root partition.
- [x] **V2. Ext2 volume.** Validate feature flags, counters, group
  geometry, directory slots and block ownership. Check direct and indirect
  mapping, holes, truncation, UID/GID, mode, timestamps, symlinks, hard
  links, directory moves, ENOSPC and release against e2fsprogs. Check
  clean unmount with `e2fsck -fn`. Never repair automatically.
  All six block and inode size combinations passed independent host
  reads, offline consistency checks and sanitizers. Run
  `xmake test ext2-volume/volume`. Full cross-linked inode detection
  still belongs to an offline checker.
- [x] **V2a. Open inode retention.** The sparse catalog tracks grants
  independently of names. A hidden physical link retains the last
  unlinked open inode. Host tests cover interruption, 257 simultaneous
  grants, replacement, cold cleanup, denied dirty writes and offline
  consistency. Run `xmake test ext2-catalog/leases`. Guest lifetime
  and namespace checks remain in V5.
- [x] **V3. Credential publication.** Keep the issuer separate from
  ordinary management requests. Check publication before installation,
  consent consumption, replay denial, switch races, unassigned callers,
  stale session and handle generations, fork, delegated launch and
  supervisor replacement. Bound retained records by explicit resource
  policy. No per-operation identity RPC. The reservation and consent
  protocol passed host IPC contracts and the KVM construction, request
  and adoption suites. Host tests also exercised 4,096 concurrent
  publications, revocation, budget exhaustion, group lookup and retained
  backoff. The KVM root test now covers the issuer, immutable membership
  across edits, revocation of descendants and the survival of existing
  leases. An administrator is distinct from the owner of a protected file.
  KVM also verified the local console's lease across issuer replacement.
  A background client observed revocation when the shell died before any
  subsequent login. It could finish its open read and could not reopen
  either the persistent or the temporary path.
- [x] **V4. Authentication.** Provision only a first-enrollment marker.
  Verify durable account creation, password changes, supplementary
  membership, administrator checks, disabling accounts, rate limits,
  lost replies and recovery. Check hidden input, failed enrollment,
  corrupted records, no disk and secret-free transcripts. Never pass
  test secrets via argv, environment, trace output or fixture images.
  The account engine and pinned [password verifier](../adrs/0024-local-sessions.md)
  passed native host tests and ASan/UBSan. Independent libsodium checks
  reproduced the derived values at both supported password lengths.
  Missing hardware entropy was also tested. No guest depends on libsodium.
  The serial driver now accepts a temporary hidden-line mapping for
  trusted readers. Host tests verify empty completion bodies, CRLF,
  editing, cancellation and complete rejection of overlong lines.
  The first four-vCPU `system/root` run with both users passed enrollment,
  rejection of mismatched and short input, password change, backoff,
  revocation, private homes, group access, automatic application cleanup
  and recovery of the manager, issuer, filesystem and driver. Both
  offline checks passed. A second build passed the new process mask
  inheritance check and seven adjacent KVM suites. The integrated
  fault check passed six boots on both firmware layouts, including
  unsynchronized power loss, damaged and absent account records. All
  three recovery images remained byte-identical after inspection.
  KVM also verified that a 129-byte password and an interrupted
  confirmation cannot enroll an account. Unknown and disabled names
  and a superseded password all received the same rejection. An ordinary
  application and its fork could read their session but could not change
  its projection, manage users, read the terminal or issue home operations,
  including when launched by the account administrator.
  Both healthy boots ended clean and passed independent e2fsck.
  The two-vCPU `system/identity` fixture linked a private issuer with
  interruptions at the storage boundary. Missing replies triggered no
  replay. Enrollment survived a lost reply. Only the committed group edit
  survived service replacement and reboot on the ordinary ESP. The
  final filesystem passed offline e2fsck.
- [x] **V5. Local namespace and permissions.** Mount ext2 at `/` and retain
  `/tmp` and `/boot`. Check actual traversal including search, symlinks
  and parent references. Exercise umask, the three permission classes,
  group inheritance, sticky directories, protected mount anchors,
  cross-mount rename and attempts to bypass the client library.
  Validate successive logins and concurrent background clients. Preserve inode
  lifetime after unlink and replacement, last close, process death and
  service restart. Admit general writes only after these checks.
  The namespace layer passed `xmake test ext2-namespace/paths`,
  ASan, UBSan and offline e2fsck, including 40 and 41 symlink
  expansions, private aliases, full-volume rollback, group inheritance,
  directory replacement and open victims. The integrated guest reclaimed
  all blocks and inodes after a fault with 73 open, unlinked files.
  ASan, UBSan and LSan passed on the checked walks, lease catalog and
  tmpfs. An interrupted unlink with two links still visible to the
  catalog refused attachment without any writes. Both owners check
  search before parent traversal and reject a trailing slash on files.
  KVM verified masked creation and mode preservation, cross-mount
  copy, two successive users, denial of raw private requests, open
  references after logout and offline checks after clean shutdown.
  Multiple simultaneous terminals remain in [M4](users-and-shell.md).
- [ ] **V5a. Cross-owner walks.** Preserve every search check when
  delegating a walk through a mount anchor or a symlink to a second
  owner. Never normalize away a protected component. Require a
  directory reference that survives rename before claiming POSIX CWD.
- [x] **V6. Native and libc clients.** Check file metadata, directory
  enumeration, names, credential lookup, offsets and error translation
  against real operations. Verify storage, login and the recovery console
  under KVM, then repeat the [upstream Bash probe](../benchmarks/bash-probe.md)
  when the header and link inputs have changed. KVM verified the new
  `sys/stat.h` operations on tmpfs, shared umask, fork isolation and
  metadata after unlink. Directory unlink still returns `EISDIR`
  before mount protection, including for the sticky temporary mount.
  [Native Coreutils](../specs/coreutils.md) passed directory pagination,
  file operations and account queries. libc reentrant account queries,
  metadata, links and shared offsets passed in the guest. The updated
  [upstream probe](../benchmarks/bash-probe.md#root-volume-and-local-accounts)
  linked 17 of 26 controls and reached `signal.h`.
- [ ] **V6a. Directory streams.** Bind libc directory lifetime and
  enumeration to owner references. Test rename, concurrent edits,
  interruption and reattachment. Measure the ext2 lease sweep under
  many retained descriptors and short opens before adding an index.
  The current collector rechecks every active lease at a drop event.
- [ ] **V7. Removable media.** After the root gates, consider an isolated
  xHCI driver and USB storage. Exercise one GPT and one MBR FAT32 disk
  concurrently, including removal and replacement. Neither the USB
  devices nor a fixed `/data` mapping belong in the default machine.

## Evidence and stop conditions

Run relevant host tests under sanitizers and check layout and clang-tidy.
Boot only under KVM for development. Use private disks for fault tests.
Measure setup, warm operations, independent mixed access and resource
return. Reuse unchanged inputs, bound performance experiments and retain
earlier best and previous results. Investigate reproducible regressions.
No benchmark-specific dispatch. Keep external FS validators independent
of the xCore writer. A failed offline check blocks a writable result.
