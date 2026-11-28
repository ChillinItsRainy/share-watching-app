# 0003 — Windows Smart App Control and locally built native code

**Context.** The development machine runs Windows 11 with Smart App Control (SAC) in enforcement
mode (`VerifiedAndReputablePolicyState = 1`). SAC blocks unsigned executables and DLLs that its
cloud model does not consider safe. Every build produces new file hashes, and each one gets its own
verdict: during development some builds of `ShareWatchingApp.exe`, the test executables and
indicator modules ran, and others were refused with "An Application Control policy has blocked this
file" (Windows error 4551). Other projects on the same machine are affected too.

**Decision.**

- SWA never tries to work around SAC. It does not disable it, load code through other processes, or
  hide modules.
- All executables carry a version resource and an application manifest. Every indicator module
  built by the pipe carries a version resource naming the study. This is standard practice for
  Windows software and shows the indicator's name in File Properties.
- When `LoadLibraryExW` fails with 4551/4556, the plugin host reports that Smart App Control blocked
  the module and explains the options. The app shows a one-time message and marks affected layers
  with the error.

**Options for users** (their decision, not the application's):

1. Turn Smart App Control off (Windows Security → App & browser control). Microsoft recommends
   this for developers. It cannot be turned back on without resetting Windows.
2. Sign the application and the indicator modules with a code-signing certificate that chains to a
   trusted root (for example through an open-source signing programme). Release packages should
   be signed.
3. Run SWA on a machine without SAC enforcement.
