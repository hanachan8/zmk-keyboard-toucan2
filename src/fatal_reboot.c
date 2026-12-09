/*
 * Reboot instead of halting on a fatal error, so the keyboard recovers by
 * itself (reconnects in a few seconds) rather than freezing until the
 * power is cycled. Replaces Zephyr's default (weak) fatal error handler.
 */

#include <zephyr/kernel.h>
#include <zephyr/fatal.h>
#include <zephyr/sys/reboot.h>

void k_sys_fatal_error_handler(unsigned int reason, const z_arch_esf_t *esf) {
    ARG_UNUSED(reason);
    ARG_UNUSED(esf);
    sys_reboot(SYS_REBOOT_COLD);
    CODE_UNREACHABLE;
}
