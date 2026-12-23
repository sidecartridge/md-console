/**
 * Copyright (c) 2023 Raspberry Pi (Trading) Ltd.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "httpc.h"

// Print headers to stdout
err_t http_client_header_print_fn(__unused httpc_state_t *connection,
                                  __unused void *arg, struct pbuf *hdr,
                                  u16_t hdr_len, __unused u32_t content_len) {
  HTTP_INFO("\nheaders %u\n", hdr_len);
  u16_t offset = 0;
  while (offset < hdr->tot_len && offset < hdr_len) {
    char c = (char)pbuf_get_at(hdr, offset++);
    HTTP_INFOC(c);
  }
  return ERR_OK;
}

// Print body to stdout
err_t http_client_receive_print_fn(__unused void *arg,
                                   __unused struct altcp_pcb *conn,
                                   struct pbuf *p, err_t err) {
  //  HTTP_INFO("\ncontent err %d\n", err);
  u16_t offset = 0;
  while (offset < p->tot_len) {
    char c = (char)pbuf_get_at(p, offset++);
    //  HTTP_INFOC(c);
  }
  return ERR_OK;
}

static err_t internal_header_fn(httpc_state_t *connection, void *arg,
                                struct pbuf *hdr, u16_t hdr_len,
                                u32_t content_len) {
  assert(arg);
  HTTPC_REQUEST_T *req = (HTTPC_REQUEST_T *)arg;
  HTTP_DEBUG("header %p pbuf %p len %u content_len %u\n", arg, hdr, hdr_len,
             content_len);
  if (req->headers_fn) {
    return req->headers_fn(connection, req->callback_arg, hdr, hdr_len,
                           content_len);
  }
  return ERR_OK;
}

static err_t internal_recv_fn(void *arg, struct altcp_pcb *conn, struct pbuf *p,
                              err_t err) {
  assert(arg);
  HTTPC_REQUEST_T *req = (HTTPC_REQUEST_T *)arg;
  if (req->recv_fn) {
    return req->recv_fn(req->callback_arg, conn, p, err);
  }
  // Nobody wants the data: acknowledge and free it, or the pbufs leak and
  // the receive window closes.
  if (p != NULL) {
    altcp_recved(conn, p->tot_len);
    pbuf_free(p);
  }
  return ERR_OK;
}

static void internal_result_fn(void *arg, httpc_result_t httpc_result,
                               u32_t rx_content_len, u32_t srv_res, err_t err) {
  assert(arg);
  HTTPC_REQUEST_T *req = (HTTPC_REQUEST_T *)arg;
  HTTP_DEBUG("result %d len %u server_response %u err %d\n", httpc_result,
             rx_content_len, srv_res, err);
  req->complete = true;
  req->result = httpc_result;
  if (req->result_fn) {
    req->result_fn(req->callback_arg, httpc_result, rx_content_len, srv_res,
                   err);
  }
}

// Classify a URL scheme. Returns 1 for https, 0 for http, -1 for anything
// else. Case-insensitive, matching how browsers treat schemes.
int httpc_scheme_is_https(const char *protocol) {
  if (protocol == NULL) {
    return -1;
  }
  if (strcasecmp(protocol, "https") == 0) {
    return 1;
  }
  if (strcasecmp(protocol, "http") == 0) {
    return 0;
  }
  return -1;
}

// Make a http request, complete when req->complete returns true
int http_client_request_async(async_context_t *context, HTTPC_REQUEST_T *req) {
  const uint16_t default_port = 80;

  req->complete = false;
  req->settings.headers_done_fn = req->headers_fn ? internal_header_fn : NULL;
  req->settings.result_fn = internal_result_fn;
  async_context_acquire_lock_blocking(context);
  DPRINTF("HTTP Async connection to host: %s\n", req->hostname);
  DPRINTF("HTTP Async connection to port: %d\n",
          req->port ? req->port : default_port);
  DPRINTF("HTTP Async connection to url: %s\n", req->url);
  err_t ret =
      httpc_get_file_dns(req->hostname, req->port ? req->port : default_port,
                         req->url, &req->settings, internal_recv_fn, req, NULL);
  async_context_release_lock(context);
  if (ret != ERR_OK) {
    HTTP_ERROR("http request failed: %d", ret);
  }
  return ret;
}

// Make a http request and only return when it has completed. Returns true on
// success
int http_client_request_sync(async_context_t *context, HTTPC_REQUEST_T *req) {
  assert(req);
  int ret = http_client_request_async(context, req);
  if (ret != 0) {
    return ret;
  }
  while (!req->complete) {
    async_context_poll(context);
    async_context_wait_for_work_ms(context, 10);
  }
  return req->result;
}