# libkernel

## add Functional

- [AMPR history on a crash](../../../core/libs/prx/libkernel/Apr/src/AmprHistory.cpp) (libkernel) - with `APS5_AMPR_HISTORY` set, the newest 4096 AMPR and direct memory entries are printed on a FATAL only on Windows: the Linux crash path does not run the failure reports registered with `LibcRegisterFailureReport`, so on Linux they are printed at a clean shutdown only.
