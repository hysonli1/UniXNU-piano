/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Mandatory macOS 27.3 (26C5035r) XNU patch hooks for UniXNU-piano.
 * - native_owner_root_accepted / native_owner_root_mount_device: referenced by
 *   macos-owner-root-authenticated-open.patch (defaults: unaccepted, NODEV = -1).
 * - native_exit_trace: referenced by macos-droidvm-k27-parity.patch.
 * Pure C11, zero static constructors, zero heap. */
#include "types.h"

volatile INT32 native_owner_root_accepted = 0;
volatile INT32 native_owner_root_mount_device = -1;

VOID native_exit_trace(INT32 pid, const CHAR8 *name, INT32 status)
{
    (VOID)pid;
    (VOID)name;
    (VOID)status;
}
