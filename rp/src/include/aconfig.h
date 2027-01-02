/**
 * File: aconfig.h
 * Author: Diego Parrilla Santamaría
 * Date: February 2025, February 2026
 * Copyright: 2025-2026 - GOODDATA LABS SL
 * Description: Header file for the app configuration manager
 */

#ifndef ACONFIG_H
#define ACONFIG_H

#include "constants.h"
#include "debug.h"
#include "settings.h"

#define ACONFIG_PARAM_FOLDER "FOLDER"
#define ACONFIG_PARAM_MODE "MODE"
#define ACONFIG_PARAM_MUSIC "MUSIC" /* md-console: the music on (M) */
/* md-console: the content host, a base URL ("http://host:port/path", files
 * under <base>/console/); empty, no downloads. The published folder
 * (docs/content-layout.md), on the device and in EmuMD alike. */
#define ACONFIG_PARAM_HOST "HOST"
/* md-console: the megabytes the cache keeps free on the card */
#define ACONFIG_PARAM_CACHE_FREE "CACHEFREE"
#define ACONFIG_PARAM_BUNDLES "BUNDLES" /* md-console: downloads in bundles (Shift+F10) */
/* md-console: the card's folders remembered (Shift+F10, card_folders.h) */
#define ACONFIG_PARAM_FOLDERS "CARDFOLDERS"
/* How many letters and games ahead of the user to load (0: none). */
#define ACONFIG_PARAM_PREFETCH "PREFETCH"
/* The Drives Emulator's floppy settings (its aconfig.h's names), which
 * floppy.c reads. A launch sets them in RAM, never saved: the drive A slots
 * hold the disk set's paths in order. */
#define ACONFIG_PARAM_DRIVES_FLOPPY_ENABLED "FLOPPY_ENABLED"
#define ACONFIG_PARAM_DRIVES_FLOPPY_FOLDER "FLOPPY_FOLDER"
#define ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A "FLOPPY_DRIVE_A"
#define ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_2 "FLOPPY_DRIVE_A_2"
#define ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_3 "FLOPPY_DRIVE_A_3"
#define ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_4 "FLOPPY_DRIVE_A_4"
#define ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_5 "FLOPPY_DRIVE_A_5"
#define ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_6 "FLOPPY_DRIVE_A_6"
#define ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_7 "FLOPPY_DRIVE_A_7"
#define ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_8 "FLOPPY_DRIVE_A_8"
#define ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_9 "FLOPPY_DRIVE_A_9"
#define ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_A_10 "FLOPPY_DRIVE_A_10"
#define ACONFIG_PARAM_DRIVES_FLOPPY_DRIVE_B "FLOPPY_DRIVE_B"
#define ACONFIG_PARAM_DRIVES_FLOPPY_BOOT_ENABLED "FLOPPY_BOOT"
#define ACONFIG_PARAM_DRIVES_FLOPPY_XBIOS_ENABLED "FLOPPY_XBIOS"
#define ACONFIG_HOST_DEFAULT "http://ataristdb.sidecartridge.com/v2"

#define ACONFIG_SUCCESS 0
#define ACONFIG_INIT_ERROR -1
#define ACONFIG_MISMATCHED_APP -2
#define ACONFIG_APPKEYLOOKUP_ERROR -3

#define LEFT_SHIFT_EIGHT_BITS 8

// Each lookup table entry is 38 bytes:
//   - 36 bytes for the UUID
//   - 2 bytes for the sector (page number)
#define ACONFIG_LOOKUP_ENTRY_SIZE 38

enum {
  ACONFIG_BUFFER_SIZE = 4096,
  ACONFIG_MAGIC_NUMBER = 0x1234,
  ACONFIG_VERSION_NUMBER = 0x0001
};

enum {
  UUID_SIZE = 36,
  UUID_POS_HYPHEN1 = 8,
  UUID_POS_HYPHEN2 = 13,
  UUID_POS_HYPHEN3 = 18,
  UUID_POS_HYPHEN4 = 23,
  UUID_POS_VERSION = 14,
  UUID_POS_VARIANT = 19
};

/**
 * @brief Initializes the application configuration settings.
 *
 * This function initializes the application configuration settings using the
 * provided default entries. If the settings are not initialized, it initializes
 * them with the default values. Searchs the flash address of the configuration
 * using the current_app_id as key in the config app lookup table
 *
 * @param current_app_id The UUID4 of the current application. Not NULL.
 * @return int Returns ACONFIG_SUCCESS on success, ACONFIG_INIT_ERROR if there
 * is an error initializing the settings, or ACONFIG_APPKEYLOOKUP_ERROR if the
 * current app ID is not found in the lookup table.
 */
int aconfig_init(const char *currentAppId);

/**
 * @brief Returns a pointer to the global settings context of the application.
 *
 * This function allows other parts of the application to retrieve a pointer
 * to the global settings context at any time.
 *
 * @return SettingsContext* Pointer to the global settings context of the
 * application
 */
SettingsContext *aconfig_getContext(void);

#endif  // ACONFIG_H
