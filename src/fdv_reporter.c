/*
 * fdv_reporter.c  --  FreeDV Reporter client (qso.freedv.org), see reporter.h
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 */

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include "fdv_reporter.h"

#define MAX_MESSAGE (4 * 1024 * 1024)
#define OUTQ 8

// ---- shared with the GUI, protected by lock ----
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static reporter_config_t config;
static int      enabled;
static unsigned config_seq;
static uint64_t own_freq;
static char     own_sideband[4];
static char     own_mode[16] = "RADEV1";
static int      own_tx;
static char     own_msg[128];
static int      own_hidden = 1;
static unsigned freq_seq, tx_seq, msg_seq, hidden_seq;
static char     outq[OUTQ][512];
static int      outq_n;
static char     status[128] = "off";
static int      reporting;
static reporter_station_t stations[REPORTER_MAX_STATIONS];
static int      nstations;
static unsigned generation;
static reporter_qsy_t last_qsy;
static pthread_t thread;
static int      thread_started;

// ---- JSON (only what is needed; input is untrusted) ----
static const char *js_ws(const char *p) {
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',' || *p == ':') { p++; }

  return p;
}

// returns the position behind the value starting at p, NULL on error
static const char *js_skip(const char *p) {
  p = js_ws(p);
  int depth = 0;

  do {
    p = js_ws(p);

    if (*p == '"') {
      for (p++; *p && *p != '"'; p++) {
        if (*p == '\\' && p[1]) { p++; }
      }

      if (!*p) { return NULL; }

      p++;
    } else if (*p == '{' || *p == '[') {
      depth++;
      p++;
    } else if (*p == '}' || *p == ']') {
      depth--;
      p++;
    } else if (*p) {
      while (*p && !strchr(",:]} \t\r\n", *p)) { p++; }
    } else {
      return NULL;
    }
  } while (depth > 0);

  return p;
}

// decode a string value into out (UTF-8, no control characters)
static int js_string(const char *p, char *out, int len) {
  int n = 0;

  if (len > 0) { out[0] = 0; }

  if (p == NULL) { return 0; }

  p = js_ws(p);

  if (*p != '"') { return 0; }

  for (p++; *p && *p != '"'; p++) {
    unsigned c = (unsigned char) * p;
    char u[4];
    int  k = 1;
    u[0] = c;

    if (c == '\\') {
      p++;

      if (!*p) { break; }

      if (*p == 'u') {
        unsigned v = 0;

        if (sscanf(p + 1, "%4x", &v) != 1 || strlen(p) < 5) { break; }

        p += 4;

        if (v >= 0xD800 && v < 0xDC00 && p[1] == '\\' && p[2] == 'u') {
          unsigned w = 0;

          if (sscanf(p + 3, "%4x", &w) == 1 && w >= 0xDC00 && w < 0xE000) {
            v = 0x10000 + ((v - 0xD800) << 10) + (w - 0xDC00);
            p += 6;
          }
        }

        if (v >= 0xD800 && v < 0xE000) { v = '?'; }

        if (v < 0x80) { u[0] = v; }
        else if (v < 0x800) { u[0] = 0xC0 | (v >> 6); u[1] = 0x80 | (v & 63); k = 2; }
        else if (v < 0x10000) {
          u[0] = 0xE0 | (v >> 12); u[1] = 0x80 | ((v >> 6) & 63); u[2] = 0x80 | (v & 63); k = 3;
        } else {
          u[0] = 0xF0 | (v >> 18); u[1] = 0x80 | ((v >> 12) & 63);
          u[2] = 0x80 | ((v >> 6) & 63); u[3] = 0x80 | (v & 63); k = 4;
        }
      } else {
        u[0] = (*p == 'n' || *p == 't' || *p == 'r' || *p == 'b' || *p == 'f') ? ' ' : *p;
      }
    }

    if ((unsigned char)u[0] < 32) { u[0] = ' '; }

    if (n + k >= len) { break; }

    memcpy(out + n, u, k);
    n += k;
  }

  // drop an UTF-8 sequence cut off or broken at the end
  int i = 0;

  while (i < n) {
    unsigned char c = out[i];
    int k = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    int ok = k > 0 && i + k <= n;

    for (int j = 1; ok && j < k; j++) { ok = (out[i + j] & 0xC0) == 0x80; }

    if (ok) { i += k; } else if (i + k > n && k > 0) { break; } else { out[i] = '?'; i++; }
  }

  if (len > 0) { out[i] = 0; }

  return 1;
}

// value of key in the object at p, NULL if not there
static const char *js_get(const char *p, const char *key) {
  if (p == NULL) { return NULL; }

  p = js_ws(p);

  if (*p != '{') { return NULL; }

  p++;

  for (;;) {
    p = js_ws(p);

    if (*p != '"') { return NULL; }

    char k[40];
    js_string(p, k, sizeof(k));
    p = js_skip(p);

    if (p == NULL) { return NULL; }

    p = js_ws(p);

    if (strcmp(k, key) == 0) { return p; }

    p = js_skip(p);

    if (p == NULL) { return NULL; }
  }
}

static void get_str(const char *obj, const char *key, char *out, int len) { js_string(js_get(obj, key), out, len); }

static double get_num(const char *obj, const char *key) {
  const char *p = js_get(obj, key);

  if (p == NULL) { return 0.0; }

  if (*p == '"') { p++; }

  double v = strtod(p, NULL);
  return (v > -1e13 && v < 1e13) ? v : 0.0;
}

static int get_bool(const char *obj, const char *key) {
  const char *p = js_get(obj, key);
  return p != NULL && strncmp(p, "true", 4) == 0;
}

static void js_escape(const char *in, char *out, int len) {
  int n = 0;

  for (; *in && n + 7 < len; in++) {
    unsigned char c = *in;

    if (c == '"' || c == '\\') { out[n++] = '\\'; out[n++] = c; }
    else if (c < 32) { out[n++] = ' '; }
    else { out[n++] = c; }
  }

  out[n] = 0;
}

// ---- station list (lock held) ----
static reporter_station_t *find_station(const char *sid, int add) {
  for (int i = 0; i < nstations; i++) {
    if (strcmp(stations[i].sid, sid) == 0) { return &stations[i]; }
  }

  if (!add || nstations >= REPORTER_MAX_STATIONS || sid[0] == 0) { return NULL; }

  reporter_station_t *s = &stations[nstations++];
  memset(s, 0, sizeof(*s));
  snprintf(s->sid, sizeof(s->sid), "%s", sid);
  return s;
}

static void set_status(const char *text) {
  pthread_mutex_lock(&lock);
  snprintf(status, sizeof(status), "%s", text);
  pthread_mutex_unlock(&lock);
}

// returns 1 for "connection_successful"
static int handle_event(const char *name, const char *args, int depth) {
  if (strcmp(name, "connection_successful") == 0) { return 1; }

  if (strcmp(name, "bulk_update") == 0) {
    int ok = 0;

    if (args == NULL || depth > 0) { return 0; }

    const char *p = js_ws(args);

    if (*p != '[') { return 0; }

    for (p = js_ws(p + 1); *p == '['; p = js_ws(p)) {
      char n[40];
      const char *q = js_ws(p + 1);
      js_string(q, n, sizeof(n));
      q = js_skip(q);
      ok |= handle_event(n, q ? js_ws(q) : NULL, depth + 1);
      p = js_skip(p);

      if (p == NULL) { break; }
    }

    return ok;
  }

  char sid[40];
  get_str(args, "sid", sid, sizeof(sid));
  pthread_mutex_lock(&lock);

  if (strcmp(name, "qsy_request") == 0) {
    get_str(args, "callsign", last_qsy.call, sizeof(last_qsy.call));
    get_str(args, "message", last_qsy.message, sizeof(last_qsy.message));
    get_str(args, "sideband", last_qsy.sideband, sizeof(last_qsy.sideband));
    last_qsy.freq = (uint64_t)get_num(args, "frequency");
    last_qsy.count++;
  } else if (strcmp(name, "remove_connection") == 0) {
    reporter_station_t *s = find_station(sid, 0);

    if (s != NULL) {
      *s = stations[--nstations];
      generation++;
    }
  } else if (strcmp(name, "new_connection") == 0 || strcmp(name, "tx_report") == 0
             || strcmp(name, "rx_report") == 0 || strcmp(name, "freq_change") == 0
             || strcmp(name, "message_update") == 0) {
    reporter_station_t *s = find_station(sid, strcmp(name, "message_update") != 0);

    if (s != NULL) {
      get_str(args, "last_update", s->last_update, sizeof(s->last_update));

      if (strcmp(name, "rx_report") == 0) {
        if (s->call[0] == 0) {
          get_str(args, "receiver_callsign", s->call, sizeof(s->call));
          get_str(args, "receiver_grid_square", s->grid, sizeof(s->grid));
        }

        get_str(args, "callsign", s->rx_call, sizeof(s->rx_call));
        get_str(args, "mode", s->rx_mode, sizeof(s->rx_mode));
        s->rx_snr = (int)get_num(args, "snr");
        s->has_rx = 1;
      } else if (strcmp(name, "message_update") == 0) {
        get_str(args, "message", s->msg, sizeof(s->msg));
      } else {
        get_str(args, "callsign", s->call, sizeof(s->call));
        get_str(args, "grid_square", s->grid, sizeof(s->grid));

        if (strcmp(name, "new_connection") == 0) {
          get_str(args, "version", s->version, sizeof(s->version));
          s->rx_only = get_bool(args, "rx_only");
        } else if (strcmp(name, "tx_report") == 0) {
          get_str(args, "mode", s->mode, sizeof(s->mode));
          s->transmitting = get_bool(args, "transmitting");
          get_str(args, "last_tx", s->last_tx, sizeof(s->last_tx));
        } else {
          s->freq = (uint64_t)get_num(args, "freq");
          get_str(args, "sideband", s->sideband, sizeof(s->sideband));
        }
      }

      generation++;
    }
  }

  pthread_mutex_unlock(&lock);
  return 0;
}

// ---- TCP / TLS / WebSocket ----
typedef struct {
  int      fd;
  SSL     *ssl;
  SSL_CTX *ctx;
  uint8_t *buf;          // received, not yet parsed
  size_t   len, cap;
  uint8_t *msg;          // message being assembled
  size_t   mlen;
} conn_t;

static int c_write(conn_t *c, const void *data, size_t n) {
  const uint8_t *p = data;

  while (n > 0) {
    int k = c->ssl ? SSL_write(c->ssl, p, (int)n) : (int)send(c->fd, p, n, 0);

    if (k <= 0) { return -1; }

    p += k;
    n -= k;
  }

  return 0;
}

// wait up to ms; returns bytes added, 0 = nothing, -1 = closed or error
static int c_read(conn_t *c, int ms) {
  if (c->ssl == NULL || SSL_pending(c->ssl) == 0) {
    struct pollfd pf = { c->fd, POLLIN, 0 };
    int r = poll(&pf, 1, ms);

    if (r == 0 || (r < 0 && errno == EINTR)) { return 0; }

    if (r < 0) { return -1; }
  }

  if (c->cap - c->len < 16384) {
    if (c->cap >= MAX_MESSAGE) { return -1; }

    size_t cap = c->cap ? c->cap * 2 : 65536;
    uint8_t *b = realloc(c->buf, cap + 1);

    if (b == NULL) { return -1; }

    c->buf = b;
    c->cap = cap;
  }

  int k = c->ssl ? SSL_read(c->ssl, c->buf + c->len, (int)(c->cap - c->len))
          : (int)recv(c->fd, c->buf + c->len, c->cap - c->len, 0);

  if (k <= 0) { return -1; }

  c->len += k;
  c->buf[c->len] = 0;
  return k;
}

static int ws_send(conn_t *c, int opcode, const void *data, size_t n) {
  uint8_t f[1400];
  size_t  h = 2;

  if (n > sizeof(f) - 8) { return -1; }

  f[0] = 0x80 | opcode;

  if (n < 126) { f[1] = 0x80 | n; }
  else { f[1] = 0x80 | 126; f[2] = n >> 8; f[3] = n & 255; h = 4; }

  if (RAND_bytes(f + h, 4) != 1) { return -1; }

  for (size_t i = 0; i < n; i++) { f[h + 4 + i] = ((const uint8_t *)data)[i] ^ f[h + (i & 3)]; }

  return c_write(c, f, h + 4 + n);
}

static int ws_text(conn_t *c, const char *s) { return ws_send(c, 1, s, strlen(s)); }

static void c_close(conn_t *c) {
  if (c->ssl) { SSL_free(c->ssl); }

  if (c->ctx) { SSL_CTX_free(c->ctx); }

  if (c->fd >= 0) { close(c->fd); }

  free(c->buf);
  free(c->msg);
  memset(c, 0, sizeof(*c));
  c->fd = -1;
}

static int tcp_connect(const char *host, const char *port) {
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof(hints));
  hints.ai_socktype = SOCK_STREAM;

  if (getaddrinfo(host, port, &hints, &res) != 0) { return -1; }

  int fd = -1;

  for (struct addrinfo *a = res; a != NULL; a = a->ai_next) {
    fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);

    if (fd < 0) { continue; }

    int fl = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int r = connect(fd, a->ai_addr, a->ai_addrlen);

    if (r != 0 && errno == EINPROGRESS) {
      struct pollfd pf = { fd, POLLOUT, 0 };
      int err = 0;
      socklen_t l = sizeof(err);

      if (poll(&pf, 1, 8000) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &l) == 0 && err == 0) { r = 0; }
    }

    if (r == 0) {
      struct timeval tv = { 10, 0 };
      fcntl(fd, F_SETFL, fl);
      setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
      setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
      break;
    }

    close(fd);
    fd = -1;
  }

  freeaddrinfo(res);
  return fd;
}

static const char *ws_open(conn_t *c, const char *spec) {
  char host[128], port[8];
  int  tls = 1;

  if (strncmp(spec, "ws://", 5) == 0) { tls = 0; spec += 5; }
  else if (strncmp(spec, "wss://", 6) == 0) { spec += 6; }

  snprintf(host, sizeof(host), "%s", spec);
  snprintf(port, sizeof(port), "%s", tls ? "443" : "80");
  char *colon = strrchr(host, ':');

  if (colon != NULL) {
    snprintf(port, sizeof(port), "%.7s", colon + 1);
    *colon = 0;
  }

  c->fd = tcp_connect(host, port);

  if (c->fd < 0) { return "server not reachable"; }

  if (tls) {
    c->ctx = SSL_CTX_new(TLS_client_method());

    if (c->ctx == NULL) { return "TLS setup failed"; }

    SSL_CTX_set_default_verify_paths(c->ctx);
    SSL_CTX_set_verify(c->ctx, SSL_VERIFY_PEER, NULL);
    c->ssl = SSL_new(c->ctx);

    if (c->ssl == NULL || SSL_set_tlsext_host_name(c->ssl, host) != 1 || SSL_set1_host(c->ssl, host) != 1
        || SSL_set_fd(c->ssl, c->fd) != 1 || SSL_connect(c->ssl) != 1) {
      return "TLS connection failed (certificate / clock?)";
    }
  }

  unsigned char raw[16];
  char key[32], req[512];

  if (RAND_bytes(raw, sizeof(raw)) != 1) { return "no random numbers"; }

  EVP_EncodeBlock((unsigned char *)key, raw, sizeof(raw));
  snprintf(req, sizeof(req),
           "GET /socket.io/?EIO=4&transport=websocket HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\n"
           "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n", host, key);

  if (c_write(c, req, strlen(req)) != 0) { return "send failed"; }

  for (int i = 0; i < 50; i++) {
    if (c_read(c, 200) < 0) { return "connection closed during handshake"; }

    char *end = c->buf ? strstr((char *)c->buf, "\r\n\r\n") : NULL;

    if (end != NULL) {
      if (strncmp((char *)c->buf, "HTTP/1.1 101", 12) != 0) { return "server refused the websocket"; }

      size_t used = (end + 4) - (char *)c->buf;
      c->len -= used;
      memmove(c->buf, c->buf + used, c->len);
      c->buf[c->len] = 0;
      return NULL;
    }
  }

  return "handshake timeout";
}

// next complete text message from the buffer: 1 = *out, 0 = need more, -1 = close
static int ws_next(conn_t *c, char **out) {
  for (;;) {
    if (c->len < 2) { return 0; }

    int      fin = c->buf[0] & 0x80, op = c->buf[0] & 15, masked = c->buf[1] & 0x80;
    uint64_t n = c->buf[1] & 127;
    size_t   h = 2;

    if (n == 126) {
      if (c->len < 4) { return 0; }

      n = (c->buf[2] << 8) | c->buf[3];
      h = 4;
    } else if (n == 127) {
      if (c->len < 10) { return 0; }

      n = 0;

      for (int i = 2; i < 10; i++) { n = (n << 8) | c->buf[i]; }

      h = 10;
    }

    if (masked || n > MAX_MESSAGE - 16) { return -1; }

    if (c->len < h + n) { return 0; }

    int done = 0;

    if (op == 8) { return -1; }

    if (op == 9) {
      if (ws_send(c, 10, c->buf + h, n) != 0) { return -1; }
    } else if (op == 0 || op == 1) {
      if (op == 1) { c->mlen = 0; }

      if (c->mlen + n > MAX_MESSAGE) { return -1; }

      uint8_t *m = realloc(c->msg, c->mlen + n + 1);

      if (m == NULL) { return -1; }

      c->msg = m;
      memcpy(c->msg + c->mlen, c->buf + h, n);
      c->mlen += n;
      c->msg[c->mlen] = 0;
      done = fin != 0;
    }

    c->len -= h + n;
    memmove(c->buf, c->buf + h + n, c->len);

    if (done) {
      *out = (char *)c->msg;
      c->mlen = 0;
      return 1;
    }
  }
}

// ---- session ----
static int64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void session(const reporter_config_t *cfg, unsigned seq, int *viewer_only) {
  conn_t c;
  memset(&c, 0, sizeof(c));
  c.fd = -1;
  const char *host = cfg->host[0] ? cfg->host : REPORTER_DEFAULT_HOST;
  int report = cfg->call[0] && cfg->grid[0] && !*viewer_only;
  set_status("connecting ...");
  const char *err = ws_open(&c, host);

  if (err != NULL) {
    fprintf(stderr, "reporter: %s: %s\n", host, err);
    set_status(err);
    c_close(&c);
    return;
  }

  int     full = 0;
  int64_t last_rx = now_ms(), timeout = 60000;
  unsigned s_freq = 0, s_tx = 0, s_msg = 0, s_hidden = 0;

  for (;;) {
    pthread_mutex_lock(&lock);
    int stop = !enabled || seq != config_seq;
    pthread_mutex_unlock(&lock);

    if (stop) { break; }

    if (c_read(&c, 200) < 0) { break; }

    char *m;
    int r, bad = 0;

    while (!bad && (r = ws_next(&c, &m)) != 0) {
      if (r < 0) { bad = 1; break; }

      last_rx = now_ms();

      if (m[0] == '0') {                        // Engine.IO open
        double t = get_num(m + 1, "pingInterval") + get_num(m + 1, "pingTimeout");

        if (t >= 1000 && t < 600000) { timeout = (int64_t)t; }

        char out[600], call[40], grid[32], ver[100];
        js_escape(cfg->call, call, sizeof(call));
        js_escape(cfg->grid, grid, sizeof(grid));
        js_escape(cfg->version, ver, sizeof(ver));

        if (report) {
          snprintf(out, sizeof(out), "40{\"role\":\"report\",\"callsign\":\"%s\",\"grid_square\":\"%s\","
                   "\"version\":\"%s\",\"rx_only\":%s,\"os\":\"linux\",\"protocol_version\":2}",
                   call, grid, ver, cfg->rx_only ? "true" : "false");
        } else {
          snprintf(out, sizeof(out), "40{\"role\":\"view\",\"protocol_version\":2}");
        }

        bad = ws_text(&c, out) != 0;
      } else if (m[0] == '2') {                 // ping
        bad = ws_text(&c, "3") != 0;
      } else if (m[0] == '4' && (m[1] == '1' || m[1] == '4')) {
        fprintf(stderr, "reporter: refused by server: %.200s\n", m);
        set_status("refused by server (check callsign / locator)");

        if (report) { *viewer_only = 1; }

        bad = 1;
      } else if (m[0] == '4' && m[1] == '2' && m[2] == '[') {
        char name[40];
        const char *p = js_ws(m + 3);
        js_string(p, name, sizeof(name));
        p = js_skip(p);

        if (handle_event(name, p ? js_ws(p) : NULL, 0) && !full) {
          full = 1;
          s_freq = s_tx = s_msg = s_hidden = ~0u;   // send everything
          pthread_mutex_lock(&lock);
          reporting = report;
          outq_n = 0;
          snprintf(status, sizeof(status), "%s", report ? "connected, reporting"
                   : "connected, view only (set callsign and locator to report)");
          pthread_mutex_unlock(&lock);
          fprintf(stderr, "reporter: connected to %s (%s)\n", host, report ? "report" : "view");
        }
      }
    }

    if (bad) { break; }

    if (now_ms() - last_rx > timeout) { break; }

    if (!full || !report) { continue; }

    // collect what has changed, send without holding the lock
    char out[OUTQ + 5][512];
    int  n = 0;
    pthread_mutex_lock(&lock);

    if (hidden_seq != s_hidden) {
      s_hidden = hidden_seq;
      snprintf(out[n++], 512, "42[\"%s\"]", own_hidden ? "hide_self" : "show_self");

      if (!own_hidden) { s_freq = s_tx = s_msg = ~0u; }
    }

    if (!own_hidden) {
      if (freq_seq != s_freq && own_freq > 0) {
        s_freq = freq_seq;
        snprintf(out[n++], 512, "42[\"freq_change\",{\"freq\":%llu,\"sideband\":\"%s\"}]",
                 (unsigned long long)own_freq, own_sideband);
      }

      if (tx_seq != s_tx) {
        s_tx = tx_seq;
        snprintf(out[n++], 512, "42[\"tx_report\",{\"mode\":\"%s\",\"transmitting\":%s}]",
                 own_mode, own_tx ? "true" : "false");
      }

      if (msg_seq != s_msg) {
        char e[300];
        s_msg = msg_seq;
        js_escape(own_msg, e, sizeof(e));
        snprintf(out[n++], 512, "42[\"message_update\",{\"message\":\"%s\"}]", e);
      }
    }

    for (int i = 0; i < outq_n; i++) { memcpy(out[n++], outq[i], 512); }

    outq_n = 0;
    pthread_mutex_unlock(&lock);

    for (int i = 0; i < n && !bad; i++) { bad = ws_text(&c, out[i]) != 0; }

    if (bad) { break; }
  }

  c_close(&c);
  pthread_mutex_lock(&lock);
  reporting = 0;
  outq_n = 0;
  nstations = 0;
  generation++;

  if (strncmp(status, "refused", 7) != 0) { snprintf(status, sizeof(status), "disconnected"); }

  pthread_mutex_unlock(&lock);
}

static void *worker(void *arg) {
  (void)arg;
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &set, NULL);
  unsigned seen = 0;
  int viewer_only = 0, wait = 0, delay = 5;

  for (;;) {
    pthread_mutex_lock(&lock);
    int on = enabled;
    unsigned seq = config_seq;
    reporter_config_t cfg = config;

    if (!on) { snprintf(status, sizeof(status), "off"); }

    pthread_mutex_unlock(&lock);

    if (seq != seen) { seen = seq; viewer_only = 0; wait = 0; delay = 5; }

    if (on && wait <= 0) {
      int64_t t0 = now_ms();
      session(&cfg, seq, &viewer_only);

      if (now_ms() - t0 > 120000) { delay = 5; }

      wait = delay * 5;                          // in 200 ms steps

      if (delay < 60) { delay *= 2; }
    } else {
      struct timespec ts = { 0, 200000000 };
      nanosleep(&ts, NULL);

      if (wait > 0) { wait--; }
    }
  }

  return NULL;
}

// ---- interface ----
void reporter_configure(const reporter_config_t *cfg) {
  pthread_mutex_lock(&lock);

  if (cfg == NULL) {
    enabled = 0;
  } else if (!enabled || memcmp(cfg, &config, sizeof(config)) != 0) {
    config = *cfg;
    enabled = 1;
    config_seq++;
  }

  if (enabled && !thread_started) {
    thread_started = pthread_create(&thread, NULL, worker, NULL) == 0;
  }

  pthread_mutex_unlock(&lock);
}

void reporter_set_freq(uint64_t hz, const char *sideband) {
  pthread_mutex_lock(&lock);

  if (hz != own_freq || strcmp(sideband, own_sideband) != 0) {
    own_freq = hz;
    snprintf(own_sideband, sizeof(own_sideband), "%s", sideband);
    freq_seq++;
  }

  pthread_mutex_unlock(&lock);
}

void reporter_set_tx(const char *mode, int transmitting) {
  pthread_mutex_lock(&lock);

  if (transmitting != own_tx || strcmp(mode, own_mode) != 0) {
    own_tx = transmitting;
    snprintf(own_mode, sizeof(own_mode), "%s", mode);
    tx_seq++;
  }

  pthread_mutex_unlock(&lock);
}

void reporter_set_message(const char *msg) {
  pthread_mutex_lock(&lock);

  if (strcmp(msg, own_msg) != 0) {
    snprintf(own_msg, sizeof(own_msg), "%s", msg);
    msg_seq++;
  }

  pthread_mutex_unlock(&lock);
}

void reporter_set_hidden(int hidden) {
  pthread_mutex_lock(&lock);

  if (hidden != own_hidden) {
    own_hidden = hidden;
    hidden_seq++;
  }

  pthread_mutex_unlock(&lock);
}

static void queue(const char *s) {
  pthread_mutex_lock(&lock);

  if (reporting && outq_n < OUTQ) { snprintf(outq[outq_n++], sizeof(outq[0]), "%s", s); }

  pthread_mutex_unlock(&lock);
}

void reporter_send_rx(const char *call, const char *mode, int snr) {
  char c[100], out[512];
  js_escape(call, c, sizeof(c));
  snprintf(out, sizeof(out), "42[\"rx_report\",{\"callsign\":\"%s\",\"mode\":\"%s\",\"snr\":%d}]", c, mode, snr);
  pthread_mutex_lock(&lock);
  int hidden = own_hidden;
  pthread_mutex_unlock(&lock);

  if (!hidden) { queue(out); }
}

void reporter_send_qsy(const char *dest_sid, uint64_t hz, const char *sideband, const char *msg) {
  char s[90], m[160], out[512];
  js_escape(dest_sid, s, sizeof(s));
  js_escape(msg, m, sizeof(m));
  snprintf(out, sizeof(out), "42[\"qsy_request\",{\"dest_sid\":\"%s\",\"message\":\"%s\",\"frequency\":%llu,"
           "\"sideband\":\"%s\"}]", s, m, (unsigned long long)hz, sideband);
  queue(out);
}

void reporter_status(char *text, int len) {
  pthread_mutex_lock(&lock);
  snprintf(text, len, "%s", status);
  pthread_mutex_unlock(&lock);
}

int reporter_is_reporting(void) {
  pthread_mutex_lock(&lock);
  int r = reporting;
  pthread_mutex_unlock(&lock);
  return r;
}

unsigned reporter_generation(void) {
  pthread_mutex_lock(&lock);
  unsigned g = generation;
  pthread_mutex_unlock(&lock);
  return g;
}

int reporter_snapshot(reporter_station_t *out, int max) {
  pthread_mutex_lock(&lock);
  int n = nstations < max ? nstations : max;
  memcpy(out, stations, n * sizeof(*out));
  pthread_mutex_unlock(&lock);
  return n;
}

void reporter_last_qsy(reporter_qsy_t *q) {
  pthread_mutex_lock(&lock);
  *q = last_qsy;
  pthread_mutex_unlock(&lock);
}
