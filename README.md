# How much of the Xbox 360 Xenon implements

![Coverage summary](summary.svg)

Measured at `b98b09d1db51` by `tools/coverage`. These files are generated; do not edit them.

This counts operations, not games. Most games use a small part of the kernel and system functions, so a low number there does not mean a game will not run, and a high number does not mean it will.

| Area | Known | Working | Verified | Tested | Implemented | Partial | Stub | Missing |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Kernel functions | 922 | 261 (28.3%) | 20 | 136 | 105 | 19 | 4 | 638 |
| System (XAM) functions | 1735 | 83 (4.8%) | 0 | 49 | 34 | 22 | 4 | 1626 |
| CPU instructions | 455 | 455 (100.0%) | 1 | 186 | 268 | 0 | 0 | 0 |
| Shader instructions | 105 | 99 (94.3%) | 1 | 5 | 93 | 2 | 0 | 4 |
| GPU commands | 50 | 41 (82.0%) | 7 | 29 | 5 | 0 | 0 | 9 |

**Working** is verified, tested and implemented together.

- **Verified**: a person checked that a passing test proves what it does.
- **Tested**: implemented, and a test that passed in CI names it.
- **Implemented**: implemented, but no passing test is known to name it.
- **Partial**: works with a known limitation.
- **Stub**: only pretends to work.
- **Missing**: not implemented.

Only *verified* involves a person's judgement. The other states come from scanning the source and reading CI results, so *tested* means a passing test names the operation, not that the test covers all of it.

## What each total counts

- **Kernel functions**: every known xboxkrnl.exe export.
- **System (XAM) functions**: every known xam.xex export.
- **CPU instructions**: every PowerPC and VMX128 instruction in the decoder.
- **Shader instructions**: every Xenos control-flow, ALU and fetch form in the shader translator.
- **GPU commands**: every PM4 packet type and command in the GPU headers.

The export lists are pinned research tables from the Xenia project (`tools/coverage/reference/xenia_xboxkrnl_997d055.json` and `tools/coverage/reference/xenia_xam_997d055.json`), not Microsoft documentation.

## By group

### Kernel functions

| Group | Known | Working | Verified | Tested | Implemented | Partial | Stub | Missing |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Cryptography | 155 | 15 (9.7%) | 0 | 5 | 10 | 0 | 2 | 138 |
| Devices | 121 | 1 (0.8%) | 0 | 0 | 1 | 0 | 0 | 120 |
| Threads and timing | 116 | 40 (34.5%) | 5 | 31 | 4 | 4 | 0 | 72 |
| Other | 109 | 17 (15.6%) | 0 | 8 | 9 | 0 | 1 | 91 |
| Files and objects | 105 | 45 (42.9%) | 0 | 32 | 13 | 6 | 0 | 54 |
| Video | 67 | 15 (22.4%) | 1 | 6 | 8 | 5 | 0 | 47 |
| Audio | 56 | 45 (80.4%) | 0 | 4 | 41 | 0 | 0 | 11 |
| Runtime library | 56 | 36 (64.3%) | 10 | 15 | 11 | 2 | 1 | 17 |
| Modules | 38 | 4 (10.5%) | 0 | 4 | 0 | 0 | 0 | 34 |
| Variables | 35 | 10 (28.6%) | 0 | 3 | 7 | 0 | 0 | 25 |
| Executive | 29 | 14 (48.3%) | 0 | 14 | 0 | 1 | 0 | 14 |
| Memory | 25 | 11 (44.0%) | 0 | 11 | 0 | 1 | 0 | 13 |
| Debugging | 6 | 4 (66.7%) | 0 | 3 | 1 | 0 | 0 | 2 |
| Thread storage | 4 | 4 (100.0%) | 4 | 0 | 0 | 0 | 0 | 0 |

### System (XAM) functions

| Group | Known | Working | Verified | Tested | Implemented | Partial | Stub | Missing |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Other system functions | 458 | 8 (1.7%) | 0 | 6 | 2 | 1 | 1 | 448 |
| Other | 246 | 4 (1.6%) | 0 | 1 | 3 | 0 | 0 | 242 |
| Networking | 226 | 21 (9.3%) | 0 | 9 | 12 | 13 | 0 | 192 |
| Dashboard interface library | 194 | 0 (0.0%) | 0 | 0 | 0 | 0 | 0 | 194 |
| System screens | 138 | 9 (6.5%) | 0 | 2 | 7 | 2 | 0 | 127 |
| Users and profiles | 99 | 9 (9.1%) | 0 | 7 | 2 | 2 | 1 | 87 |
| Saved and downloaded content | 61 | 12 (19.7%) | 0 | 10 | 2 | 0 | 0 | 49 |
| Kinect | 49 | 0 (0.0%) | 0 | 0 | 0 | 0 | 0 | 49 |
| Background downloads | 36 | 0 (0.0%) | 0 | 0 | 0 | 0 | 0 | 36 |
| Runtime library | 35 | 0 (0.0%) | 0 | 0 | 0 | 0 | 0 | 35 |
| Online sessions | 31 | 0 (0.0%) | 0 | 0 | 0 | 0 | 2 | 29 |
| Controllers | 28 | 6 (21.4%) | 0 | 6 | 0 | 0 | 0 | 22 |
| Starting programs | 26 | 1 (3.8%) | 0 | 0 | 1 | 1 | 0 | 24 |
| Avatars | 24 | 0 (0.0%) | 0 | 0 | 0 | 0 | 0 | 24 |
| Fitness | 22 | 0 (0.0%) | 0 | 0 | 0 | 0 | 0 | 22 |
| Voice | 18 | 4 (22.2%) | 0 | 4 | 0 | 0 | 0 | 14 |
| Background tasks | 16 | 3 (18.8%) | 0 | 0 | 3 | 0 | 0 | 13 |
| Notifications | 13 | 5 (38.5%) | 0 | 4 | 1 | 0 | 0 | 8 |
| Messages between programs | 9 | 1 (11.1%) | 0 | 0 | 1 | 3 | 0 | 5 |
| Online services | 6 | 0 (0.0%) | 0 | 0 | 0 | 0 | 0 | 6 |

### CPU instructions

| Group | Known | Working | Verified | Tested | Implemented | Partial | Stub | Missing |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Vector | 205 | 205 (100.0%) | 0 | 98 | 107 | 0 | 0 | 0 |
| Memory | 112 | 112 (100.0%) | 0 | 48 | 64 | 0 | 0 | 0 |
| Integer | 70 | 70 (100.0%) | 1 | 26 | 43 | 0 | 0 | 0 |
| Floating Point | 33 | 33 (100.0%) | 0 | 5 | 28 | 0 | 0 | 0 |
| Control | 26 | 26 (100.0%) | 0 | 3 | 23 | 0 | 0 | 0 |
| Branch | 9 | 9 (100.0%) | 0 | 6 | 3 | 0 | 0 | 0 |

### Shader instructions

| Group | Known | Working | Verified | Tested | Implemented | Partial | Stub | Missing |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Scalar ALU | 50 | 50 (100.0%) | 0 | 0 | 50 | 0 | 0 | 0 |
| Vector ALU | 30 | 30 (100.0%) | 0 | 0 | 30 | 0 | 0 | 0 |
| Control flow | 16 | 13 (81.2%) | 1 | 5 | 7 | 0 | 0 | 3 |
| Texture fetch | 8 | 5 (62.5%) | 0 | 0 | 5 | 2 | 0 | 1 |
| Vertex fetch | 1 | 1 (100.0%) | 0 | 0 | 1 | 0 | 0 | 0 |

### GPU commands

| Group | Known | Working | Verified | Tested | Implemented | Partial | Stub | Missing |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Other | 15 | 6 (40.0%) | 0 | 3 | 3 | 0 | 0 | 9 |
| State | 11 | 11 (100.0%) | 3 | 6 | 2 | 0 | 0 | 0 |
| Shaders | 8 | 8 (100.0%) | 0 | 8 | 0 | 0 | 0 | 0 |
| Events | 6 | 6 (100.0%) | 0 | 6 | 0 | 0 | 0 | 0 |
| Drawing | 4 | 4 (100.0%) | 0 | 4 | 0 | 0 | 0 | 0 |
| Packet headers | 4 | 4 (100.0%) | 4 | 0 | 0 | 0 | 0 | 0 |
| Synchronisation | 2 | 2 (100.0%) | 0 | 2 | 0 | 0 | 0 | 0 |

## Test results used

- linux: [run at `07a268839efa`](https://github.com/nimauria/Xenon-Recomp/actions/runs/51454476968)
- windows: [run at `07a268839efa`](https://github.com/nimauria/Xenon-Recomp/actions/runs/51454476891)

## Problems

- **warning**: linux test results are from 07a268839efa, not b98b09d1db51
- **warning**: windows test results are from 07a268839efa, not b98b09d1db51

## Known limitations (51)

- `ExRegisterTitleTerminateNotification` (partial): accepts registration/unregistration and reports success but never actually invokes the callback - Xenon has no title-replacement event for it to fire on yet (one session runs exactly one title)
- `IoDismountVolume` (partial): no dynamic per-volume mount-table entry exists to actually dismount - matches rexglue-sdk's identical precedent
- `IoDismountVolumeByFileHandle` (partial): no dynamic per-volume mount-table entry exists to actually dismount - matches rexglue-sdk's identical precedent
- `KeAlertThread` (partial): one alert flag per thread: the alert mode is not distinguished
- `KeDelayExecutionThread` (partial): Relative delay is tested; alertable/APC semantics are explicitly ignored
- `KeInsertQueueApc` (partial): user-mode KAPCs run at the target's next alertable wait or delay; a kernel-mode KAPC is queued but never delivered (no kernel-mode APC delivery, as in xenia and rexglue-sdk)
- `KeTestAlertThread` (partial): one alert flag per thread: the alert mode is not distinguished
- `MmQueryStatistics` (partial): returns real total/available/used/image/virtual page counts, but leaves pool/stack/heap/page-table/cache subdivisions zero because Memory V2 does not attribute allocations to those hardware-specific buckets
- `NtAllocateVirtualMemory` (partial): MEM_RESET is deliberately treated as a no-op; the basic allocation and protection paths are tested
- `NtDeviceIoControlFile` (partial): only the two real IOCTLs AC6's XMountUtilityDrive cache-mounting path issues (DISK_GET_DRIVE_GEOMETRY, DISK_GET_PARTITION_INFO) are handled; any other IOCTL reports InvalidParameter
- `RtlCaptureContext` (stub): Deliberate no-op; guest CONTEXT layout is not implemented
- `RtlRaiseException` (partial): names the thread for the MSVC thread-naming exception (0x406D1388); any other exception is not dispatched (no guest SEH unwinder) - it is logged and recorded as ExceptionNotDispatched, and the call returns
- `RtlUnwind` (partial): no-op - no real unwind engine exists to walk the scope chain or perform the real non-local jump to the target frame
- `__C_specific_handler` (stub): Returns ExceptionContinueSearch without guest exception-dispatch semantics
- `VdEnableRingBufferRPtrWriteBack` (partial): Writeback address storage is tested, not a GPU-driven read pointer update
- `VdInitializeRingBuffer` (partial): Ring configuration state is tested; GPU command consumption is a separate path
- `VdQueryVideoMode` (partial): Reports a fixed 1280x720 mode, not dynamic console video negotiation
- `VdSetGraphicsInterruptCallback` (partial): Callback registration is tested; interrupt delivery is outside this assertion
- `XeKeysConsolePrivateKeySign` (stub): Registered success stub; no console private key or signature
- `XeKeysConsoleSignatureVerification` (stub): Registered success stub; no signature verification
- `StfsCreateDevice` (partial): the low-level STFS NT device path is not backed by a real device object - modern content access goes through XamContent*/ContentManager instead
- `StfsControlDevice` (partial): the low-level STFS NT device path is not backed by a real device object - modern content access goes through XamContent*/ContentManager instead
- `VdSwap` (partial): Guest-visible buffer bookkeeping is tested; native presentation is not
- `NetDll_WSAStartup` (partial): only writes the two X_WSADATA fields with a verified real offset (wVersion at +0, vendor_info_ptr round-tripped at +0x190); the struct's other descriptive fields (version_high, description, system_status, max_sockets, max_udpdg) are left as the guest already had them rather than guessing at unverified padding/offsets
- `NetDll_setsockopt` (partial): only 4-byte (DWORD) option values are marshalled; a differently-sized optval is rejected with WSAEFAULT rather than guessed at
- `NetDll_getsockopt` (partial): only round-trips a 4-byte (DWORD) option value
- `NetDll_bind` (partial): AF_INET (IPv4) addresses only, matching real Xbox 360 XNet
- `NetDll_connect` (partial): AF_INET (IPv4) addresses only, matching real Xbox 360 XNet
- `NetDll_sendto` (partial): AF_INET (IPv4) destination addresses only
- `NetDll_XNetCreateKey` (partial): no Xbox Live secure-session key exchange is implemented
- `NetDll_XNetRegisterKey` (partial): no Xbox Live secure-session key exchange is implemented
- `NetDll_XNetXnAddrToInAddr` (partial): matches rexglue-sdk/xenia's own identical no-op-return-failure precedent - real translation needs secure-session key state this codebase does not have
- `NetDll_XNetInAddrToXnAddr` (partial): matches rexglue-sdk/xenia's own identical no-op-return-failure precedent - real translation needs secure-session key state this codebase does not have
- `NetDll_XNetQosListen` (partial): no real QoS probe exchange is implemented
- `NetDll_XNetQosLookup` (partial): no real QoS probe exchange is implemented
- `NetDll_XNetQosServiceLookup` (partial): no real QoS probe exchange is implemented
- `XamLoaderLaunchTitle` (partial): terminates the running title like XamLoaderTerminateTitle but does not stage or launch a new one - Xenon's session owns exactly one title per process
- `XMsgInProcessCall` (partial): dispatches XMP playback-controller messages; other apps and XMP messages remain unavailable
- `XMsgStartIORequest` (partial): same XMP dispatch coverage as XMsgInProcessCall
- `XMsgStartIORequestEx` (partial): same XMP dispatch coverage as XMsgInProcessCall
- `XamUserCheckPrivilege` (stub): always grants every privilege for offline play instead of checking the real per-title/per-user privilege set - a title that gates content on a specific denied privilege will not observe the denial
- `XamGetExecutionId` (partial): returns a Xenon-owned scratch buffer populated from the parsed XEX execution-info header, not a real pointer into the XEX's own header region - the field values are real, the pointer's target is not
- `XamShowKeyboardUI` (partial): no keyboard is shown: the default text is returned as the entered text
- `XamShowMessageBoxUI` (partial): no dialog is shown: the focused button is returned as the user's choice
- `XamUserCreateAchievementEnumerator` (partial): the enumerator lists no achievements: Xenon reads no XDBF achievement table
- `XamUserCreateStatsEnumerator` (partial): the enumerator lists no stats: leaderboards are online-only and Xenon is offline
- `XamSessionCreateHandle` (stub): returns a fixed sentinel handle - no real XSESSION object backs it, matching xenia/rexglue-sdk's own identical precedent
- `XamSessionRefObjByHandle` (stub): returns a fixed sentinel object pointer for the matching sentinel handle; any other handle is reported invalid rather than also returning the sentinel
- `XamQueryTimeZoneInformation` (stub): ABI and structure unverified: no reference implements this export (rexglue-sdk stubs it, xenia only lists it); writes the bias and the two zone names at assumed offsets 0, 4 and 68
- `T17` (partial): rejected in some shader stages
- `T18` (partial): rejected in some shader stages

## Ready for review (405)

These are implemented and named by a passing test. Checking that the test proves the behaviour, then adding an entry to `tools/coverage/coverage.json`, turns them into *verified*.

<details><summary>Kernel functions (136)</summary>

`DbgBreakPoint`, `DbgPrint`, `DbgPrompt`, `ExAcquireReadWriteLockExclusive`, `ExAcquireReadWriteLockShared`, `ExAllocatePool`, `ExAllocatePoolWithTag`, `ExAllocatePoolTypeWithTag`, `ExCreateThread`, `ExFreePool`, `ExGetXConfigSetting`, `ExInitializeReadWriteLock`, `ExQueryPoolBlockSize`, `ExReleaseReadWriteLock`, `ExTerminateThread`, `FscGetCacheElementCount`, `FscSetCacheElementCount`, `KeAcquireSpinLockAtRaisedIrql`, `KeBugCheck`, `KeBugCheckEx`, `KeEnableFpuExceptions`, `KeEnterCriticalRegion`, `KeLockL2`, `KeUnlockL2`, `KeInitializeApc`, `KeInitializeEvent`, `KeInitializeSemaphore`, `KeLeaveCriticalRegion`, `KePulseEvent`, `KeQueryBasePriorityThread`, `KeRaiseIrqlToDpcLevel`, `KeReleaseSemaphore`, `KeReleaseSpinLockFromRaisedIrql`, `KeResetEvent`, `KeResumeThread`, `KeSetAffinityThread`, `KeSetBasePriorityThread`, `KeSetDisableBoostThread`, `KeSetEvent`, `KeSuspendThread`, `KeTimeStampBundle`, `KeTryToAcquireSpinLockAtRaisedIrql`, `KeWaitForMultipleObjects`, `KeWaitForSingleObject`, `KfAcquireSpinLock`, `KfRaiseIrql`, `KfReleaseSpinLock`, `MmAllocatePhysicalMemory`, `MmAllocatePhysicalMemoryEx`, `MmCreateKernelStack`, `MmDeleteKernelStack`, `MmFreePhysicalMemory`, `MmGetPhysicalAddress`, `MmIsAddressValid`, `MmMapIoSpace`, `MmQueryAddressProtect`, `MmQueryAllocationSize`, `MmSetAddressProtect`, `NtCancelTimer`, `NtClose`, `NtCreateEvent`, `NtCreateFile`, `NtCreateMutant`, `NtCreateSemaphore`, `NtCreateTimer`, `NtDuplicateObject`, `NtFreeVirtualMemory`, `NtOpenFile`, `NtProtectVirtualMemory`, `NtPulseEvent`, `NtQueueApcThread`, `NtQueryEvent`, `NtQueryFullAttributesFile`, `NtQueryVirtualMemory`, `NtReadFile`, `NtReleaseMutant`, `NtReleaseSemaphore`, `NtResumeThread`, `NtSetEvent`, `NtSetTimerEx`, `NtSignalAndWaitForSingleObjectEx`, `NtSuspendThread`, `NtWaitForSingleObjectEx`, `NtWaitForMultipleObjectsEx`, `NtWriteFile`, `NtYieldExecution`, `ObLookupThreadByThreadId`, `ObReferenceObjectByHandle`, `RtlAnsiStringToUnicodeString`, `RtlAppendStringToString`, `RtlAppendUnicodeStringToString`, `RtlAppendUnicodeToString`, `RtlCompareMemory`, `RtlCompareString`, `RtlCompareStringN`, `RtlCompareUnicodeString`, `RtlCopyString`, `RtlCopyUnicodeString`, `RtlImageXexHeaderField`, `RtlInitializeCriticalSectionAndSpinCount`, `_scprintf`, `_snprintf`, `sprintf`, `RtlUnicodeStringToAnsiString`, `RtlUnicodeToMultiByteN`, `_vscprintf`, `_vsnprintf`, `vsprintf`, `XboxKrnlVersion`, `XeCryptAesKey`, `XeCryptBnQw_SwapDwQwLeBe`, `XeCryptHmacSha`, `XeCryptRc4`, `XeCryptSha`, `XexCheckExecutablePrivilege`, `XexGetModuleHandle`, `XexGetModuleSection`, `XexGetProcedureAddress`, `VdCallGraphicsNotificationRoutines`, `VdGetCurrentDisplayInformation`, `VdGpuClockInMHz`, `VdInitializeEngines`, `VdIsHSIOTrainingSucceeded`, `VdSetSystemCommandBufferGpuIdentifierAddress`, `VdShutdownEngines`, `KiApcNormalRoutineNop`, `XAudioRegisterRenderDriverClient`, `XMASetLoopData`, `RtlComputeCrc32`, `NtAllocateEncryptedMemory`, `NtFreeEncryptedMemory`, `KeGetImagePageTableEntry`, `ExTryToAcquireReadWriteLockExclusive`, `ExTryToAcquireReadWriteLockShared`, `XAudioGetRenderDriverTic`, `XAudioGetUnderrunCount`

</details>

<details><summary>System (XAM) functions (49)</summary>

`NetDll_WSACleanup`, `NetDll_socket`, `NetDll_closesocket`, `NetDll_recvfrom`, `NetDll_send`, `NetDll_WSAGetLastError`, `NetDll_WSASetLastError`, `NetDll_XNetStartup`, `NetDll_XNetCleanup`, `XamInputGetCapabilities`, `XamInputGetState`, `XamInputSetState`, `XamInputGetKeystroke`, `XamInputGetKeystrokeEx`, `XamAlloc`, `XamGetOverlappedResult`, `XamUserGetXUID`, `XamUserGetGamerTag`, `XamUserGetName`, `XamUserGetSigninState`, `XamUserReadProfileSettings`, `XamUserWriteProfileSettings`, `XamUserReadProfileSettingsEx`, `XamEnumerate`, `XamContentCreate`, `XamContentCreateEx`, `XamContentClose`, `XamContentDelete`, `XamContentCreateEnumerator`, `XamContentGetDeviceData`, `XamContentGetDeviceName`, `XamContentSetThumbnail`, `XamContentGetCreator`, `XamContentFlush`, `XamGetSystemVersion`, `XamNotifyCreateListener`, `XNotifyGetNext`, `XNotifyPositionUI`, `XamNotifyCreateListenerInternal`, `XamInputGetCapabilitiesEx`, `XamShowDeviceSelectorUI`, `XamIsUIActive`, `XamVoiceCreate`, `XamVoiceHeadsetPresent`, `XamVoiceSubmitPacket`, `XamVoiceClose`, `XGetGameRegion`, `XamGetLanguage`, `XamGetLocale`

</details>

<details><summary>CPU instructions (186)</summary>

`addcx`, `addex`, `addicx`, `addis`, `addmex`, `addx`, `addzex`, `andx`, `bcctrx`, `bclrx`, `bcx`, `bx`, `cmp`, `cmpl`, `dcbz`, `dcbz128`, `divdx`, `extswx`, `fabsx`, `fcmpo`, `fcmpu`, `fmrx`, `fnegx`, `lbz`, `ld`, `ldbrx`, `ldx`, `lfd`, `lfs`, `lha`, `lhbrx`, `lhz`, `lmw`, `lswi`, `lswx`, `lvebx`, `lvehx`, `lvewx`, `lvewx128`, `lvlx`, `lvrx`, `lvsl`, `lvsr`, `lvx`, `lvx128`, `lwa`, `lwarx`, `lwbrx`, `lwz`, `lwzu`, `mfspr`, `mftb`, `mtspr`, `mulli`, `negx`, `ori`, `orx`, `rldiclx`, `sc`, `slwx`, `sradix`, `srawix`, `stb`, `std`, `stdbrx`, `stfd`, `stfiwx`, `stfs`, `sth`, `sthbrx`, `stmw`, `stswi`, `stswx`, `stvebx`, `stvehx`, `stvewx`, `stvlx`, `stvrx`, `stvx`, `stw`, `stwbrx`, `stwcx`, `stwu`, `subfcx`, `subfex`, `subfx`, `sync`, `twi`, `vaddfp`, `vaddfp128`, `vaddshs`, `vadduhm`, `vand`, `vand128`, `vandc`, `vandc128`, `vavgsh`, `vavguh`, `vcfsx`, `vcmpbfp`, `vcmpbfp128`, `vcmpequw`, `vcmpequw128`, `vctsxs`, `vctuxs`, `vexptefp`, `vmaddfp`, `vmaxfp`, `vmaxfp128`, `vmaxsh`, `vmaxuh`, `vminfp`, `vminfp128`, `vminsh`, `vminuh`, `vmrghb`, `vmrghh`, `vmrghw`, `vmrglb`, `vmrglh`, `vmrglw`, `vmsum3fp128`, `vmsum4fp128`, `vnmsubfp`, `vnmsubfp128`, `vnor`, `vor`, `vor128`, `vperm`, `vperm128`, `vpermwi128`, `vpkd3d128`, `vpkshss`, `vpkshss128`, `vpkshus`, `vpkshus128`, `vpkswss`, `vpkswss128`, `vpkswus`, `vpkswus128`, `vpkuhum`, `vpkuhus`, `vpkuhus128`, `vpkuwum`, `vpkuwum128`, `vpkuwus`, `vpkuwus128`, `vrefp`, `vrfin`, `vrlh`, `vrlimi128`, `vsel`, `vsel128`, `vsl`, `vslb`, `vsldoi`, `vslh`, `vslo`, `vslw`, `vspltb`, `vsplth`, `vspltisb`, `vspltish`, `vspltisw`, `vspltisw128`, `vspltw`, `vspltw128`, `vsr`, `vsrah`, `vsrh`, `vsro`, `vsubfp`, `vsubfp128`, `vsubshs`, `vsubuhm`, `vupkd3d128`, `vupkhsb`, `vupkhsb128`, `vupkhsh`, `vupklsb`, `vupklsb128`, `vupklsh`, `vxor`, `vxor128`, `xori`, `xorx`

</details>

<details><summary>Shader instructions (5)</summary>

`CondExecEnd`, `CondExecPred`, `LoopStart`, `LoopEnd`, `Alloc`

</details>

<details><summary>GPU commands (29)</summary>

`Nop`, `DrawIndx`, `VizQuery`, `ImLoad`, `ImLoadImmediate`, `ImStore`, `SetConstant`, `LoadConstantContext`, `LoadAluConstant`, `DrawIndxBin`, `DrawIndx2Bin`, `DrawIndx2`, `InvalidateState`, `WaitRegMem`, `RegToMem`, `IndirectBuffer`, `CondWrite`, `EventWrite`, `SetShaderBases`, `SetBinBaseOffset`, `SetBinMask`, `SetBinSelect`, `WaitRegEq`, `WaitRegGte`, `Interrupt`, `SetConstant2`, `SetShaderConstants`, `EventWriteShaderDone`, `EventWriteExtent`

</details>

