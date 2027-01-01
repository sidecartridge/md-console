/**
 * File: card_folders.h
 * Description: Where the content's folders start on the card. GAME/, MENU/ and
 * DISK/ have up to 256 folders each, and FatFs reads their list from the start
 * at every open: about eight sectors for GAME/, 1.5 ms each, twice for a file
 * that is in a bundle. f_open(), f_stat() and f_rename() (its new name) go
 * through here (the link's --wrap): the first use of a folder finds it, the
 * next ones start in it. Only what was found is remembered, never that
 * something is missing, and all of it is forgotten when FatFs mounts again or
 * a call into a folder fails. (The app deletes no folder; a card pulled out does not answer
 * again until the RP restarts.)
 */
#ifndef CARD_FOLDERS_H
#define CARD_FOLDERS_H

#include <stdbool.h>

/* On by default; off, every open walks from the root, as before. The menu sets
 * it from the app's settings: a launch, which has no menu, keeps it on. */
void card_folders_set(bool on);

#endif /* CARD_FOLDERS_H */
