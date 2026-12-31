/**
 * File: download.c
 * Author: Diego Parrilla Santamaría
 * Date: February 2025, February 2026
 * Copyright: 2025-2026 - GOODDATA LABS
 * Description: Download files. Wrapper for HTTP and SD card.
 */

#include "download.h"

#include <strings.h>

#include "crc32.h"
#include "httphdr.h"
#include "urlparse.h"

// One download's state: DOWNLOAD_SLOTS of them, each on the heap from its
// first download_use(), so two files can be on their way at once. Every
// function acts on the one download_use() chose (d); an lwIP callback acts on
// its own, its callback argument.
typedef struct {
  FIL file;
  download_status_t downloadStatus;
  download_err_t downloadError;
  HTTPC_REQUEST_T request;
  char filepath[DOWNLOAD_URL_SIZE];
  char destination[DOWNLOAD_BUFFLINE_SIZE];  // "": the URL's name
  bool filepathTooLong;
  download_url_components_t components;
  download_file_t fileUrl;
  int httpStatus;
  int httpcResult;  // of the last request, HTTPC_RESULT_OK or why it ended
  bool redirectPending;
  bool retryPending;
  bool settling;
  bool transferDone;
  int redirectHops;
  int hopRetries;
  char nextUrl[DOWNLOAD_URL_SIZE];     // the redirect target
  char currentUrl[DOWNLOAD_URL_SIZE];  // the request in flight
  char location[DOWNLOAD_URL_SIZE];    // off the 4 KB stack
  absolute_time_t reissueAt;
  struct pbuf * pending;
  struct altcp_pcb * pendingConn;
  uint8_t * writeChunk;  // on the heap only while a download runs
  uint32_t writeBudgetUs;
  uint32_t pieceUs;
  uint32_t lastPieceAt;
  uint32_t expectSize, expectCrc;
  uint32_t fileBytes, fileCrc;
  volatile bool cancelRequested;
  download_stats_t stats;
  int tmpSlot;   // tmp.download / tmp1.download (slot 0), tmp2 / tmp3 (slot 1)
  bool failPending;
  int index;     // its slot
} dl_t;
static dl_t *s_slots[DOWNLOAD_SLOTS];
static dl_t *d;
// Download

// A redirect or a retry is started from download_poll(), never from inside
// an lwIP callback, which would reenter the stack.
// The response arrived whole; download_poll() declares the download
// completed once the queued body is on the card, never before.

// The body is queued by the receive callback and written by download_poll(),
// in pieces of two sectors, as many per call as fit in the caller's budget
// (download_setWriteBudget(); none when none fits), with the network polled between
// them. The data not yet written holds the TCP window shut, so the server
// sends no faster than the card takes it. Writing each packet from the
// callback as it arrived, several per pass, held the ST's 1 KB commands for
// 41 ms each during a download and failed 3 of 3,000 (md-microfirmware-
// template); a whole 4 KB chunk blocked about 16 ms, most of a frame. A piece
// shorter than DOWNLOAD_WRITE_PIECE is written only once the response is
// whole, so every write starts on a sector boundary and FatFs never reads a
// sector back to fill it.
#define DOWNLOAD_WRITE_PIECE 1024
// The time a download_poll() may spend writing pieces (download_setWriteBudget):
// a piece starts only if its expected cost (the recent pieces': rises at
// once, falls slowly) fits, and none at all when the budget is 0; but the
// body never waits longer than DOWNLOAD_WRITE_STARVE_US for a piece.
#define DOWNLOAD_WRITE_STARVE_US 100000u
// A budget this large always writes a piece, however long the recent ones
// took: the caller's fixed budget after a late frame.
#define DOWNLOAD_WRITE_ONE_US 5000u
// What the file must be, checked before it is renamed into place (size 0:
// not checked), and what this hop's file is so far: restarted with the file
// on a redirect or a retry.
// download_cancel(): honoured by the callbacks, which abort the connection
// as lwIP expects (altcp_abort, then ERR_ABRT), and by download_poll(); a
// cancelled download is never retried or redirected.

bool download_use(int slot) {
  if (slot < 0 || slot >= DOWNLOAD_SLOTS) return false;
  if (s_slots[slot] == NULL) {
    dl_t *n = calloc(1, sizeof *n);
    if (n == NULL) return false;
    n->index = slot;
    n->downloadStatus = DOWNLOAD_STATUS_IDLE;
    n->downloadError = DOWNLOAD_OK;
    n->writeBudgetUs = 5000;
    n->pieceUs = 4000;
    n->tmpSlot = 1;
    s_slots[slot] = n;
  }
  d = s_slots[slot];
  return true;
}

static uint32_t s_retries;  // since boot, every slot's

// The temporary file a download writes to: two names in turn, one download
// after the other, so a finished file can wait for its rename
// (download_getTmpPath()) while the next one already writes; each slot has
// its own two (tmp.download and tmp1.download, tmp2 and tmp3).
static void getTmpFilenamePath(char filename[DOWNLOAD_BUFFLINE_SIZE]) {
  snprintf(
      filename, DOWNLOAD_BUFFLINE_SIZE, "%s/tmp%s.download",
      settings_find_entry(aconfig_getContext(), ACONFIG_PARAM_FOLDER)->value,
      d->index == 0 ? (d->tmpSlot ? "1" : "") : (d->tmpSlot ? "3" : "2"));
}

void download_getTmpPath(char out[DOWNLOAD_BUFFLINE_SIZE]) {
  getTmpFilenamePath(out);
}

// Close and delete the temporary file, so a failed or redirected transfer
// never leaves a partial body, an error page or a redirect page behind.
static void deleteTmpFile(void) {
  char filename[DOWNLOAD_BUFFLINE_SIZE] = {0};
  f_close(&d->file);
  getTmpFilenamePath(filename);
  f_unlink(filename);
}

static void dropPending(void) {
  if (d->pending != NULL) {
    pbuf_free(d->pending);
    d->pending = NULL;
  }
}

static void fail(download_err_t err) {
  d->downloadError = err;
  d->downloadStatus = DOWNLOAD_STATUS_FAILED;
  dropPending();
  deleteTmpFile();
}

// The result callback runs from lwIP's poll, which may run while the frame
// waits for the ST (fb_set_wait_hook): it leaves the card to download_poll().
static void failSoon(download_err_t err) {
  d->downloadError = err;
  d->failPending = true;
}

// Write one piece of the queued body, and open the TCP window by as much
// while the connection is still up (httpc frees it when the request ends).
// False when there is no whole piece to write yet, or the write failed.
static bool writePendingPiece(void) {
  u16_t len = (d->pending->tot_len < DOWNLOAD_WRITE_PIECE) ? d->pending->tot_len
                                                        : DOWNLOAD_WRITE_PIECE;
  if (len < DOWNLOAD_WRITE_PIECE && !d->request.complete) {
    return false;  // the rest of the piece is still on its way
  }
  pbuf_copy_partial(d->pending, d->writeChunk, len, 0);
  UINT written = 0;
  uint32_t t0 = time_us_32();
  FRESULT res = f_write(&d->file, d->writeChunk, len, &written);
  uint32_t took = time_us_32() - t0;
  d->pieceUs = took > d->pieceUs ? took : d->pieceUs - (d->pieceUs - took) / 8;
  d->lastPieceAt = t0 + took;
  d->stats.writeUs += took;
  if (took > d->stats.longestWriteUs) d->stats.longestWriteUs = took;
  d->stats.writes++;
  d->stats.bytes += written;
  d->fileBytes += written;
  d->fileCrc = crc32_update(d->fileCrc, d->writeChunk, written);
  d->pending = pbuf_free_header(d->pending, len);
  if (res != FR_OK || written != len) {
    DPRINTF("Error writing to file: %i\n", res);
    if (d->request.complete) {
      fail(DOWNLOAD_TRANSFER_ERROR);
    } else {
      // The result callback, called from the abort, fails the download.
      d->downloadError = DOWNLOAD_TRANSFER_ERROR;
      altcp_abort(d->pendingConn);
    }
    return false;
  }
  if (!d->request.complete) {
    altcp_recved(d->pendingConn, len);
  }
  return true;
}

// The queued body's pieces, within the budget, the network polled between
// them so more of the body keeps arriving.
static void writePending(void) {
  uint32_t t0 = time_us_32();
  int written = 0;
  while (d->pending != NULL) {
    uint32_t now = time_us_32();
    bool starved = now - d->lastPieceAt >= DOWNLOAD_WRITE_STARVE_US;
    bool one = written == 0 && d->writeBudgetUs >= DOWNLOAD_WRITE_ONE_US;
    if ((now - t0) + d->pieceUs > d->writeBudgetUs && !starved && !one) break;
    if (!writePendingPiece()) break;
    written++;
    if (!d->request.complete) {
      async_context_poll(cyw43_arch_async_context());
    }
  }
}

// Parses a URL into its components with Booster's urlparse. Returns
// DOWNLOAD_OK, or the reason it cannot be used: a URL or a part that does not
// fit is refused, never cut short.
static download_err_t parseUrl(const char *url,
                               download_url_components_t *components) {
  if (strlen(url) >= DOWNLOAD_URL_SIZE) {
    return DOWNLOAD_URLTOOLONG_ERROR;
  }
  if (urlparse_parse(url, components) != 0) {
    memset(components, 0, sizeof(*components));
    return DOWNLOAD_CANNOTPARSEURL_ERROR;
  }
  return DOWNLOAD_OK;
}

// The name the file is saved under: the last segment of the URL's path,
// without a query string or fragment ('?' is not a legal FAT character).
static void filenameFromUri(const char *uri, download_file_t *file) {
  memset(file, 0, sizeof(download_file_t));
  const char *lastSlash = strrchr(uri, '/');
  const char *filenameStart = lastSlash ? lastSlash + 1 : uri;
  size_t len = strcspn(filenameStart, "?#");
  if (len >= sizeof(file->filename)) {
    len = sizeof(file->filename) - 1;
  }
  memcpy(file->filename, filenameStart, len);
  if (file->filename[0] == '\0') {
    snprintf(file->filename, sizeof(file->filename), "default.bin");
  }
}

// Resolve a Location value against the request that produced it: an absolute
// URL passes through; a host-relative ("/path") or path-relative target is
// rebuilt from the current scheme, host, port and URI. False if the result
// does not fit.
static bool resolveRedirectUrl(const char *target, char *out, size_t outLen) {
  char hostPort[DOWNLOAD_HOSTNAME_SIZE + 8];
  if (d->components.port != 0) {
    snprintf(hostPort, sizeof(hostPort), "%s:%u", d->components.host,
             d->components.port);
  } else {
    snprintf(hostPort, sizeof(hostPort), "%s", d->components.host);
  }
  int len;
  if (strstr(target, "://") != NULL) {
    len = snprintf(out, outLen, "%s", target);
  } else if (target[0] == '/') {
    len = snprintf(out, outLen, "%s://%s%s", d->components.protocol, hostPort,
                   target);
  } else {
    const char *lastSlash = strrchr(d->components.uri, '/');
    int baseLen = lastSlash ? (int)(lastSlash - d->components.uri) + 1 : 0;
    len = snprintf(out, outLen, "%s://%s%.*s%s", d->components.protocol, hostPort,
                   baseLen, d->components.uri, target);
  }
  return len > 0 && (size_t)len < outLen;
}

// Queue the body for download_poll() to write. The body of a redirect is read
// and dropped.
static err_t receiveFile(struct altcp_pcb *conn, struct pbuf *ptr, err_t err) {
  // Check for null input or errors
  if (ptr == NULL) {
    DPRINTF("End of data or connection closed by the server.\n");
    return ERR_OK;  // Signal the connection closure
  }

  if (err != ERR_OK) {
    DPRINTF("Error receiving file: %i\n", err);
    pbuf_free(ptr);
    return ERR_VAL;  // Invalid input or error occurred
  }

  if (d->cancelRequested) {
    pbuf_free(ptr);
    altcp_abort(conn);
    return ERR_ABRT;
  }

  if (d->redirectPending) {
    altcp_recved(conn, ptr->tot_len);
    pbuf_free(ptr);
    return ERR_OK;
  }

  if (d->pending == NULL) {
    d->pending = ptr;
  } else {
    pbuf_cat(d->pending, ptr);
  }
  d->pendingConn = conn;
  d->downloadStatus = DOWNLOAD_STATUS_IN_PROGRESS;
  return ERR_OK;
}

// The response's headers. Only a 2xx reaches the file. A redirect records its
// target and lets the response finish and close normally: aborting it left
// lwIP unable to open later connections, in Booster. Anything else is aborted
// before its body.
static err_t checkHeaders(struct pbuf *hdr, u16_t hdrLen) {
  if (d->cancelRequested) {
    return ERR_ABRT;  // httpc aborts the connection
  }
  char *headerData = malloc(hdrLen + 1);
  if (headerData == NULL) {
    d->downloadError = DOWNLOAD_TRANSFER_ERROR;
    return ERR_MEM;  // Memory allocation failed
  }
  pbuf_copy_partial(hdr, headerData, hdrLen, 0);
  headerData[hdrLen] = '\0';  // Null-terminate the string

  // The status line comes first: "HTTP/1.x NNN ...".
  d->httpStatus = 0;
  if (strncmp(headerData, "HTTP/", 5) == 0) {
    const char *statusStart = strchr(headerData, ' ');
    if (statusStart != NULL) {
      d->httpStatus = atoi(statusStart + 1);
    }
  }
  DPRINTF("HTTP status %d\n", d->httpStatus);

  if (d->httpStatus == 301 || d->httpStatus == 302 || d->httpStatus == 303 ||
      d->httpStatus == 307 || d->httpStatus == 308) {
    if (d->redirectHops >= DOWNLOAD_MAX_REDIRECTS) {
      DPRINTF("More than %d redirects\n", DOWNLOAD_MAX_REDIRECTS);
      d->downloadError = DOWNLOAD_TOOMANYREDIRECTS_ERROR;
    } else if (httphdr_find(headerData, "Location:", d->location,
                            sizeof(d->location)) &&
               resolveRedirectUrl(d->location, d->nextUrl, sizeof(d->nextUrl))) {
      DPRINTF("HTTP %d redirect to: %s\n", d->httpStatus, d->nextUrl);
      d->redirectPending = true;
      d->downloadStatus = DOWNLOAD_STATUS_IN_PROGRESS;
    } else {
      // Absent, empty, or longer than DOWNLOAD_URL_SIZE.
      DPRINTF("HTTP %d without a usable Location\n", d->httpStatus);
      d->downloadError = DOWNLOAD_HTTPSTATUS_ERROR;
    }
    free(headerData);
    return d->redirectPending ? ERR_OK : ERR_ABRT;
  }

  if (d->httpStatus < 200 || d->httpStatus >= 300) {
    free(headerData);
    DPRINTF("HTTP status %d: aborting before the body\n", d->httpStatus);
    d->downloadError = DOWNLOAD_HTTPSTATUS_ERROR;
    return ERR_ABRT;
  }
  // lwIP's client does not undo chunked framing, which would be written into
  // the file as if it were data. (Booster's fix.)
  bool chunked = httphdr_is_chunked(headerData);
  free(headerData);
  if (chunked) {
    DPRINTF("Chunked transfer refused\n");
    d->downloadError = DOWNLOAD_CHUNKED_ERROR;
    return ERR_ABRT;
  }
  d->downloadStatus = DOWNLOAD_STATUS_IN_PROGRESS;
  d->stats.headersAt = time_us_32();
  return ERR_OK;  // Header check passed
}

static void resultComplete(httpc_result_t httpcResult, u32_t rxContentLen,
                           u32_t srvRes, err_t err) {
  HTTPC_REQUEST_T *req = &d->request;
  DPRINTF("Request complete: result %d len %u server_response %u err %d\n",
          httpcResult, rxContentLen, srvRes, err);
  req->complete = true;
  d->httpcResult = (int)httpcResult;

  // Followed by download_poll(), with the status held at in progress.
  if (d->redirectPending) {
    return;
  }
  // A failure the callbacks already named: a status, a write, the redirects.
  if (d->downloadError != DOWNLOAD_OK) {
    failSoon(d->downloadError);
    return;
  }
  // httpcResult first: a timeout arrives with err == ERR_OK and srvRes == 0.
  if (httpcResult != HTTPC_RESULT_OK) {
    if (d->hopRetries < DOWNLOAD_MAX_HOP_RETRIES) {
      dropPending();  // the retry starts the file again
      d->retryPending = true;
      d->downloadStatus = DOWNLOAD_STATUS_IN_PROGRESS;
      return;
    }
    failSoon(httpcResult == HTTPC_RESULT_ERR_TIMEOUT ? DOWNLOAD_TIMEOUT_ERROR
                                                     : DOWNLOAD_TRANSFER_ERROR);
    return;
  }
  if (srvRes < 200 || srvRes >= 300) {
    d->httpStatus = (int)srvRes;
    failSoon(DOWNLOAD_HTTPSTATUS_ERROR);
    return;
  }
  d->transferDone = true;
  d->stats.doneAt = time_us_32();
  d->downloadStatus = DOWNLOAD_STATUS_IN_PROGRESS;
}

// Start one request: the first, a redirect's target or a retry. The file is
// opened afresh each time, so it only ever holds the final response.
// lwIP's callbacks, for whichever download their argument is: they may run
// from another download's poll, or while the frame waits.
static err_t httpClientReceiveFileFn(void *arg, struct altcp_pcb *conn,
                                     struct pbuf *ptr, err_t err) {
  dl_t *was = d;
  d = arg;
  err_t r = receiveFile(conn, ptr, err);
  d = was;
  return r;
}

static err_t httpClientHeaderCheckSizeFn(__unused httpc_state_t *connection,
                                         void *arg, struct pbuf *hdr,
                                         u16_t hdrLen,
                                         __unused u32_t contentLen) {
  dl_t *was = d;
  d = arg;
  err_t r = checkHeaders(hdr, hdrLen);
  d = was;
  return r;
}

static void httpClientResultCompleteFn(void *arg, httpc_result_t httpcResult,
                                       u32_t rxContentLen, u32_t srvRes,
                                       err_t err) {
  dl_t *was = d;
  d = arg;
  resultComplete(httpcResult, rxContentLen, srvRes, err);
  d = was;
}

static download_err_t issue(const char *url) {
  d->fileBytes = 0;  // the file starts again with this request
  d->fileCrc = 0;
  download_err_t err = parseUrl(url, &d->components);
  if (err != DOWNLOAD_OK) {
    DPRINTF("Cannot use the URL: %i\n", err);
    return err;
  }

  // Plain HTTP only: https:// is refused, not fetched over http:// instead.
  int https = httpc_scheme_is_https(d->components.protocol);
  if (https < 0) {
    DPRINTF("Unsupported scheme: %s\n", d->components.protocol);
    return DOWNLOAD_UNSUPPORTEDSCHEME_ERROR;
  }
  if (https) {
    DPRINTF("HTTPS is not supported\n");
    return DOWNLOAD_HTTPS_ERROR;
  }

  // Open the file for writing to the folder of the apps to the tmp.download
  // file
  char filename[DOWNLOAD_BUFFLINE_SIZE] = {0};
  getTmpFilenamePath(filename);
  DPRINTF("Downloading to file: %s\n", filename);
  FRESULT res;

  // Close any previously open handle
  DPRINTF("Closing any previously open file\n");
  f_close(&d->file);

  // Open file for writing or create if it doesn't exist; a read-only one
  // left behind is made writable first (a lookup on the card, so only then).
  res = f_open(&d->file, filename, FA_WRITE | FA_CREATE_ALWAYS);
  if (res == FR_DENIED) {
    DPRINTF("Clearing the read-only attribute\n");
    f_chmod(filename, 0, AM_RDO);
    res = f_open(&d->file, filename, FA_WRITE | FA_CREATE_ALWAYS);
  }
  if (res == FR_LOCKED) {
    DPRINTF("File is locked. Attempting to resolve...\n");

    // Try to remove the file and create it again
    DPRINTF("Removing file and creating again\n");
    res = f_unlink(filename);
    if (res == FR_OK || res == FR_NO_FILE) {
      DPRINTF("File removed. Creating again\n");
      res = f_open(&d->file, filename, FA_WRITE | FA_CREATE_ALWAYS);
    }
  }

  if (res != FR_OK) {
    DPRINTF("Error opening file %s: %i\n", filename, res);
    return DOWNLOAD_CANNOTOPENFILE_ERROR;
  }

  if (url != d->currentUrl) {
    snprintf(d->currentUrl, sizeof(d->currentUrl), "%s", url);
  }
  d->httpStatus = 0;
  d->transferDone = false;
  if (d->downloadStatus != DOWNLOAD_STATUS_IN_PROGRESS) {
    d->downloadStatus = DOWNLOAD_STATUS_STARTED;
  }

  d->request.url = d->components.uri;
  d->request.hostname = d->components.host;
  d->request.port = d->components.port;  // 0 lets httpc pick the scheme's default
  DPRINTF("HOST: %s. PORT: %u. URI: %s\n", d->components.host, d->components.port,
          d->components.uri);
  d->request.headers_fn = httpClientHeaderCheckSizeFn;
  d->request.recv_fn = httpClientReceiveFileFn;
  d->request.result_fn = httpClientResultCompleteFn;
  d->request.callback_arg = d;
  int result = http_client_request_async(cyw43_arch_async_context(), &d->request);
  if (result != 0) {
    DPRINTF("Error initializing the download: %i\n", result);
    res = f_close(&d->file);
    if (res != FR_OK) {
      DPRINTF("Error closing file %s: %i\n", filename, res);
    }
    return DOWNLOAD_CANNOTSTARTDOWNLOAD_ERROR;
  }
  return DOWNLOAD_OK;
}

download_err_t download_start() {
  d->tmpSlot ^= 1;  // the other name: the last file may still wait for its rename
  d->cancelRequested = false;
  d->failPending = false;
  // Download the file at the URL set with download_setFilepath() to the app
  // folder, through tmp.download. It is saved under the name at the end of
  // that URL, whatever redirects it goes through.
  d->redirectPending = false;
  d->retryPending = false;
  d->settling = false;
  d->transferDone = false;
  d->downloadStatus = DOWNLOAD_STATUS_STARTED;
  d->redirectHops = 0;
  d->hopRetries = 0;
  d->httpStatus = 0;
  d->httpcResult = 0;
  memset(&d->fileUrl, 0, sizeof(d->fileUrl));
  dropPending();
  download_err_t err = d->filepathTooLong ? DOWNLOAD_URLTOOLONG_ERROR
                                       : parseUrl(d->filepath, &d->components);
  memset(&d->stats, 0, sizeof(d->stats));
  d->stats.startUs = time_us_32();
  if (err == DOWNLOAD_OK && d->writeChunk == NULL) {
    d->writeChunk = malloc(DOWNLOAD_WRITE_PIECE);
    if (d->writeChunk == NULL) {
      err = DOWNLOAD_TRANSFER_ERROR;
    }
  }
  if (err == DOWNLOAD_OK) {
    filenameFromUri(d->components.uri, &d->fileUrl);
    err = issue(d->filepath);
  }
  d->downloadError = err;
  if (err != DOWNLOAD_OK) {
    d->downloadStatus = DOWNLOAD_STATUS_FAILED;
  }
  return err;
}

download_poll_t download_poll() {
  if (d->pending != NULL && !d->cancelRequested && !d->failPending) {
    writePending();
  }
  if (!d->request.complete) {
    // Never wait here: the caller's loop also answers the ST. Waiting up to
    // 100 ms per call for network work made the ST's commands wait as long
    // (measured on an ST: 153 ms per small command and 2 of 100 given up
    // during a download, against 2.1 ms without one).
    async_context_poll(cyw43_arch_async_context());
    if (!d->request.complete) {
      return DOWNLOAD_POLL_CONTINUE;
    }
    // The request ended in that poll: its last piece goes now, not a pass
    // later (a frame, for a file that fits one piece).
    if (d->pending != NULL && !d->cancelRequested && !d->failPending) {
      writePending();
    }
  }
  if (d->failPending) {
    d->failPending = false;
    fail(d->downloadError);
    return DOWNLOAD_POLL_ERROR;
  }
  if (d->cancelRequested && d->downloadStatus != DOWNLOAD_STATUS_FAILED) {
    fail(DOWNLOAD_FORCEDABORT_ERROR);  // whatever arrived goes with the file
    return DOWNLOAD_POLL_ERROR;
  }
  if (d->pending != NULL) {
    return DOWNLOAD_POLL_CONTINUE;  // what arrived before the close
  }
  if ((d->redirectPending || d->retryPending) && d->cancelRequested) {
    d->redirectPending = d->retryPending = false;
    fail(DOWNLOAD_FORCEDABORT_ERROR);
    return DOWNLOAD_POLL_ERROR;
  }
  if (d->redirectPending || d->retryPending) {
    if (!d->settling) {
      // The request just closed: wait before opening the next connection.
      d->settling = true;
      d->downloadStatus = DOWNLOAD_STATUS_IN_PROGRESS;
      d->reissueAt = make_timeout_time_ms(DOWNLOAD_SETTLE_MS);
    }
    if (absolute_time_diff_us(get_absolute_time(), d->reissueAt) > 0) {
      async_context_poll(cyw43_arch_async_context());
      return DOWNLOAD_POLL_CONTINUE;
    }
    const char *url = d->currentUrl;
    if (d->redirectPending) {
      d->redirectHops++;
      d->hopRetries = 0;
      url = d->nextUrl;
      DPRINTF("Following redirect %d/%d\n", d->redirectHops,
              DOWNLOAD_MAX_REDIRECTS);
    } else {
      d->hopRetries++;
      s_retries++;
      DPRINTF("Retrying, attempt %d/%d\n", d->hopRetries,
              DOWNLOAD_MAX_HOP_RETRIES);
    }
    d->redirectPending = false;
    d->retryPending = false;
    d->settling = false;
    download_err_t err = issue(url);
    if (err != DOWNLOAD_OK) {
      fail(err);
      return DOWNLOAD_POLL_ERROR;
    }
    return DOWNLOAD_POLL_CONTINUE;
  }
  if (d->downloadStatus == DOWNLOAD_STATUS_FAILED || !d->transferDone) {
    return DOWNLOAD_POLL_ERROR;
  }
  d->downloadStatus = DOWNLOAD_STATUS_COMPLETED;
  return DOWNLOAD_POLL_COMPLETED;
}

download_err_t download_finish() {
  free(d->writeChunk);
  d->writeChunk = NULL;
  dropPending();
  if (d->downloadStatus != DOWNLOAD_STATUS_COMPLETED) {
    // The failure already closed and deleted the temporary file.
    f_close(&d->file);
    DPRINTF("Error downloading: %i\n", d->downloadError);
    return (d->downloadError != DOWNLOAD_OK) ? d->downloadError
                                          : DOWNLOAD_FORCEDABORT_ERROR;
  }

  // Close the file
  int res = f_close(&d->file);
  if (res != FR_OK) {
    DPRINTF("Error closing tmp file: %i\n", res);
    return DOWNLOAD_CANNOTCLOSEFILE_ERROR;
  }
  if (d->expectSize != 0 && (d->fileBytes != d->expectSize || d->fileCrc != d->expectCrc)) {
    DPRINTF("Download is %lu bytes, CRC-32 %08lX: expected %lu, %08lX\n",
            (unsigned long)d->fileBytes, (unsigned long)d->fileCrc,
            (unsigned long)d->expectSize, (unsigned long)d->expectCrc);
    deleteTmpFile();
    d->downloadError = DOWNLOAD_CHECK_ERROR;
    return DOWNLOAD_CHECK_ERROR;
  }
  DPRINTF("File downloaded\n");

  return DOWNLOAD_OK;
}

void download_cancel(void) {
  if (d->downloadStatus == DOWNLOAD_STATUS_STARTED ||
      d->downloadStatus == DOWNLOAD_STATUS_IN_PROGRESS) {
    d->cancelRequested = true;
    d->downloadError = DOWNLOAD_FORCEDABORT_ERROR;
  }
}

void download_setExpected(uint32_t size, uint32_t crc) {
  d->expectSize = size;
  d->expectCrc = crc;
}

download_err_t download_confirm() {
  // The caller's destination, or the URL's name in the app folder.
  char fname[DOWNLOAD_BUFFLINE_SIZE] = {0};
  if (d->destination[0] != '\0') {
    snprintf(fname, sizeof(fname), "%s", d->destination);
  } else {
    snprintf(
        fname, sizeof(fname), "%s/%s",
        settings_find_entry(aconfig_getContext(), ACONFIG_PARAM_FOLDER)->value,
        d->fileUrl.filename);
  }

  DPRINTF("Writing file %s\n", fname);

  char tmpFname[DOWNLOAD_BUFFLINE_SIZE] = {0};
  getTmpFilenamePath(tmpFname);

  // Rename the tmp file to the final filename; an older file there goes
  // first, only when there is one (most downloads are new files).
  FRESULT res = f_rename(tmpFname, fname);
  if (res == FR_EXIST) {
    f_unlink(fname);
    res = f_rename(tmpFname, fname);
  }
  if (res != FR_OK) {
    DPRINTF("Error renaming file: %i\n", res);
    return DOWNLOAD_CANNOTRENAMEFILE_ERROR;
  }
  DPRINTF("Written file %s\n", fname);
  return DOWNLOAD_OK;
}

download_status_t download_getStatus() { return d->downloadStatus; }

void download_setStatus(download_status_t status) { d->downloadStatus = status; }

const char *download_getFilepath() { return d->filepath; }

void download_setFilepath(const char *path) {
  // A URL that does not fit is refused by download_start(), never cut short.
  d->filepathTooLong = strlen(path) >= sizeof(d->filepath);
  strncpy(d->filepath, path, sizeof(d->filepath) - 1);
  d->filepath[sizeof(d->filepath) - 1] = '\0';
}

void download_setWriteBudget(uint32_t us) { d->writeBudgetUs = us; }

void download_getStats(download_stats_t *out) {
  *out = d->stats;
  out->elapsedUs = time_us_32() - d->stats.startUs;
}

void download_setDestination(const char *path) {
  snprintf(d->destination, sizeof(d->destination), "%s", path ? path : "");
}

const download_url_components_t *download_getUrlComponents() {
  return &d->components;
}

const char *download_getFilename() { return d->fileUrl.filename; }

download_err_t download_getError() { return d->downloadError; }

int download_getHttpStatus() { return d->httpStatus; }

int download_getHttpcResult() { return d->httpcResult; }

uint32_t download_getRetries() { return s_retries; }
