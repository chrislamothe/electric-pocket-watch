#pragma once

/*
 * Last crash, from the core dump ESP-IDF writes to the "coredump" partition on a panic or watchdog
 * reset: task, program counter, exception cause and backtrace. Printed as CRASH lines with the USB
 * log (Settings > System > Send log over USB) and at boot; decode the addresses with the ELF of the
 * same build (CI artifact elf-<board>):
 *   xtensa-esp32s3-elf-addr2line -pfiaC -e electric_pocket_watch.elf <pc> <bt...>
 * The dump stays until the next crash replaces it.
 */
void crashlog_boot(void);   /* after a crash reset: one event-log entry with task and PC */
void crashlog_dump(void);
/* Erase the stored crash if it came from the build whose ELF SHA-256 starts with elf_prefix. */
void crashlog_drop(const char *elf_prefix);
