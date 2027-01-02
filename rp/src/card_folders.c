/**
 * File: card_folders.c
 * Description: Where the content's folders start on the card (card_folders.h).
 */
#include "card_folders.h"

#ifndef EMUMD /* its FatFs is the host's files */

#include <stdint.h>
#include <string.h>

#include "ff.h"

#define KINDS 3
#define SHARED 128 /* places for the folders of MENU/ and DISK/, two to a place for each */
#define FOLDER_MAX 48 /* a path up to its folder */

FRESULT __real_f_open(FIL *fp, const TCHAR *path, BYTE mode);
FRESULT __real_f_stat(const TCHAR *path, FILINFO *fno);
FRESULT __real_f_rename(const TCHAR *from, const TCHAR *to);

static const char k_kind[KINDS][5] = {"GAME", "MENU", "DISK"};
/* A folder's first cluster (28 bits at most) under its tag, which folder it is
 * of those that share the place: GAME/ first, 256 of its own, as browsing asks
 * for it most; the rest shares, for the debug build's memory. 0: not known. */
#define TAG(t) ((uint32_t)(t) << 28)
static uint32_t s_start[256 + SHARED];
/* exFAT keeps a folder's size in its entry, in the folder above (GAME/...), so
 * FatFs asks for that entry's place too: by 32 bytes, and the folder above, as
 * it was last seen. It only grows, so the last one seen holds for them all. */
static uint16_t s_entry[256 + SHARED];
static struct {
  DWORD start, size;
} s_above[KINDS];

typedef struct {
  uint32_t *at;
  uint32_t tag;
  int kind;
  const char *name; /* the file's, in the folder */
} place_t;
static char s_root[FOLDER_MAX];          /* what comes before GAME/: one content folder */
static FATFS *s_fs;
static WORD s_id; /* the mount they belong to */
static bool s_off;

void card_folders_set(bool on) { s_off = !on; }

static int hex(char c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* <root>/GAME/5A/<name>: where its folder is remembered. */
static bool place(const char *path, place_t *p) {
  const char *slash = strrchr(path, '/');
  if (s_off || path[0] != '/' || !slash || slash[1] == '\0' || slash - path < 8) return false;
  const char *folder = slash - 8; /* "/GAME/5A" */
  int hi = hex(slash[-2]), lo = hex(slash[-1]);
  size_t root = (size_t)(folder - path);
  if (folder[0] != '/' || folder[5] != '/' || hi < 0 || lo < 0 || root >= FOLDER_MAX - 8) return false;
  int kind = 0;
  while (kind < KINDS && memcmp(folder + 1, k_kind[kind], 4) != 0) kind++;
  if (kind == KINDS) return false;
  if (strlen(s_root) != root || memcmp(s_root, path, root) != 0) { /* another content folder */
    memset(s_start, 0, sizeof s_start);
    memcpy(s_root, path, root);
    s_root[root] = '\0';
  }
  int k = hi << 4 | lo;
  p->name = slash + 1;
  p->kind = kind;
  p->at = &s_start[kind == 0 ? k : 256 + k % SHARED];
  p->tag = TAG(1 + kind * 2 + k / SHARED);
  return true;
}

static bool mounted(void) { return s_fs && s_fs->fs_type != 0 && s_fs->id == s_id; }

/* The folder's start, found the long way when it is not known: true to go in,
 * false for the whole path, or *r set when that would say the same: no such
 * folder, or the card does not answer (asked once, not twice: it can take
 * seconds). Its own frame: gone before the file is opened. */
static bool __attribute__((noinline)) known(const place_t *p, const char *path, FRESULT *r) {
  char folder[FOLDER_MAX];
  DIR d;
  *r = FR_OK;
  if (mounted() && *p->at && (*p->at & TAG(15)) == p->tag) return true;
  size_t n = (size_t)(p->name - 1 - path);
  memcpy(folder, path, n);
  folder[n] = '\0';
  FRESULT found = f_opendir(&d, folder);
  if (found != FR_OK) {
    if (found == FR_NO_PATH || found == FR_DISK_ERR || found == FR_NOT_READY) *r = found;
    return false;
  }
  FATFS *fs = d.obj.fs;
  if (fs != s_fs || fs->id != s_id) { /* mounted again: none of it holds */
    memset(s_start, 0, sizeof s_start);
    s_fs = fs;
    s_id = fs->id;
  }
  uint32_t at = d.obj.sclust;
  if (fs->fs_type == FS_EXFAT) {
    if (at >= TAG(1) || d.obj.c_ofs > 0xFFFFu * 32u) at = 0; /* no room for it: the whole path */
    s_entry[p->at - s_start] = (uint16_t)(d.obj.c_ofs / 32u);
    s_above[p->kind].start = d.obj.c_scl;
    s_above[p->kind].size = d.obj.c_size;
  }
  f_closedir(&d);
  *p->at = at ? at | p->tag : 0;
  return at != 0;
}

/* FatFs starts a name without a slash at the current folder: that one, for one
 * call. leave() is false when the call mounted the card again, in the root:
 * its answer is not the folder's, and the whole path is asked for. */
static void enter(const place_t *p) {
  s_fs->cdir = *p->at & ~TAG(15);
  if (s_fs->fs_type == FS_EXFAT) {
    s_fs->cdc_scl = s_above[p->kind].start;
    s_fs->cdc_size = s_above[p->kind].size;
    s_fs->cdc_ofs = s_entry[p->at - s_start] * 32u;
  }
}
static bool leave(FRESULT r) {
  s_fs->cdir = 0;
  if (!mounted()) return false;
  if (r == FR_DISK_ERR || r == FR_NOT_READY || r == FR_INT_ERR) {
    s_id = 0; /* a card in trouble, perhaps another by now: found again */
    memset(s_start, 0, sizeof s_start);
  }
  return true;
}

FRESULT __wrap_f_open(FIL *fp, const TCHAR *path, BYTE mode) {
  place_t p;
  FRESULT r = FR_OK;
  /* Only a file that is there: one made would be in the root after a mount. */
  bool ours = (mode & (BYTE)~(FA_READ | FA_WRITE)) == 0 && place(path, &p);
  if (ours && known(&p, path, &r)) {
    enter(&p);
    r = __real_f_open(fp, p.name, mode);
    if (leave(r)) return r;
    if (r == FR_OK) f_close(fp);
  } else if (r != FR_OK) {
    fp->obj.fs = NULL; /* as FatFs leaves one not opened */
    return r;
  }
  return __real_f_open(fp, path, mode);
}

FRESULT __wrap_f_stat(const TCHAR *path, FILINFO *fno) {
  place_t p;
  FRESULT r = FR_OK;
  if (place(path, &p) && known(&p, path, &r)) {
    enter(&p);
    r = __real_f_stat(p.name, fno);
    if (leave(r)) return r;
  } else if (r != FR_OK) {
    return r;
  }
  return __real_f_stat(path, fno);
}

FRESULT __wrap_f_rename(const TCHAR *from, const TCHAR *to) {
  place_t p;
  FRESULT r = FR_OK;
  if (from[0] == '/' && place(to, &p) && known(&p, to, &r)) {
    enter(&p);
    r = __real_f_rename(from, p.name);
    if (leave(r)) return r;
    if (r == FR_OK) { /* it went to the root: on to its place, else back */
      r = __real_f_rename(p.name, to);
      if (r != FR_OK) __real_f_rename(p.name, from);
      return r;
    }
  } else if (r == FR_DISK_ERR || r == FR_NOT_READY) {
    return r;
  } /* no such folder: FatFs looks at the old name first */
  return __real_f_rename(from, to);
}

#else
void card_folders_set(bool on) { (void)on; }
#endif
