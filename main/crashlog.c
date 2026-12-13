#include "crashlog.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "esp_core_dump.h"
#include "esp_system.h"
#include "evlog.h"

#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH && CONFIG_ESP_COREDUMP_DATA_FORMAT_ELF

static bool summary(esp_core_dump_summary_t *s)
{
    return esp_core_dump_image_check() == ESP_OK && esp_core_dump_get_summary(s) == ESP_OK;
}

void crashlog_boot(void)
{
    esp_reset_reason_t r = esp_reset_reason();
    if (r != ESP_RST_PANIC && r != ESP_RST_INT_WDT && r != ESP_RST_TASK_WDT && r != ESP_RST_WDT) {
        return;
    }
    static esp_core_dump_summary_t s;
    if (summary(&s)) {
        char task[8];
        strlcpy(task, s.exc_task, sizeof(task));
        evlog_add("crash", task, (int32_t)s.exc_pc, (int32_t)s.ex_info.exc_cause);
        crashlog_dump();
    } else {
        evlog_add("crash", "nodump", r, 0);
    }
}

void crashlog_dump(void)
{
    static esp_core_dump_summary_t s;
    if (!summary(&s)) {
        printf("CRASH,none\n");
        return;
    }
    printf("CRASH,task=%.16s,pc=0x%08" PRIx32 ",cause=%" PRIu32 ",vaddr=0x%08" PRIx32 ",elf_sha256=%.16s\n",
           s.exc_task, s.exc_pc, s.ex_info.exc_cause, s.ex_info.exc_vaddr, (const char *)s.app_elf_sha256);
    printf("CRASH,backtrace%s:", s.exc_bt_info.corrupted ? "(corrupted)" : "");
    uint32_t n = s.exc_bt_info.depth < 16 ? s.exc_bt_info.depth : 16;
    for (uint32_t i = 0; i < n; i++) {
        printf(" 0x%08" PRIx32, s.exc_bt_info.bt[i]);
    }
    printf("\nCRASH,end\n");
    fflush(stdout);
}

void crashlog_drop(const char *elf_prefix)
{
    static esp_core_dump_summary_t s;
    size_t n = strlen(elf_prefix);
    if (summary(&s) && strncmp((const char *)s.app_elf_sha256, elf_prefix, n) == 0) {
        if (esp_core_dump_image_erase() == ESP_OK) {
            printf("CRASH,erased stored crash of build %s (fixed)\n", elf_prefix);
        }
    }
}

#else

void crashlog_boot(void) {}
void crashlog_drop(const char *elf_prefix) { (void)elf_prefix; }
void crashlog_dump(void) { printf("CRASH,disabled\n"); }

#endif
