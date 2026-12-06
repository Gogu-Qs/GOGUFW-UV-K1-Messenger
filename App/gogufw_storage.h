#ifndef GOGUFW_STORAGE_H
#define GOGUFW_STORAGE_H

/* Single source of truth for GOGUFW's private PY25Q16 allocation.  Public
 * F4HWN regions end/start exactly on these boundaries; compile-time users in
 * the app loader, Message Vault and multiboot asset driver make future map
 * growth fail the build instead of corrupting another partition. */
#define GOGU_APP_REGION_BASE       0x00102000u
#define GOGU_APP_REGION_END        0x00182000u
#define GOGU_SYSTEM_A_BASE         0x00182000u
#define GOGU_SYSTEM_A_END          0x00192000u
#define GOGU_SYSTEM_B_BASE         0x00192000u
#define GOGU_SYSTEM_B_END          0x001A2000u
#define GOGU_MIGRATION_BASE        0x001A2000u
#define GOGU_MIGRATION_END         0x001B2000u
#define GOGU_MSG_VAULT_BASE        0x001B2000u
#define GOGU_MSG_VAULT_END         0x001C2000u
#define GOGU_GUARD_BASE            0x001C2000u
#define GOGU_GUARD_END             0x001CA000u
#define GOGU_FW_ASSET_BASE         0x001CA000u
#define GOGU_FW_ASSET_END          0x001DE000u
#define GOGU_SONIC_RESERVE_BASE    0x001DE000u
#define GOGU_FLASH_END             0x00200000u

#endif
