# libSceSaveData.native

## add Functional

- [sceSaveDataUmount2](../../../core/libs/prx/libSceSaveData.native/Export.cpp) (libSceSaveData.native) - bit 1 of the mode (0x2) is taken as commit on unmount and unmounts like mode 0, keeping what was written, because `Prepare`/`Commit` transactions are unsupported and writes reach the save directly. PPSA38500 passes 0x2 after writing a space-check file to a `CREATE2` mount; the meaning comes from that use and one third-party note, not from a console measurement. Closes when: measured on a PS5
