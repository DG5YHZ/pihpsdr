// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 DG5YHZ  (see LIZENZ_DG5YHZ.md)
/*
 * fdv_reporter.h  --  FreeDV Reporter client (qso.freedv.org)
 *
 * Socket.IO v4 over WebSocket (TLS), protocol version 2, as in FreeDV
 * (freedv-backend: FreeDVReporter.cpp).  No GTK here: one network thread,
 * the GUI sets the own state and takes snapshots of the station list.
 */

#ifndef REPORTER_H
#define REPORTER_H

#include <stdint.h>

#define REPORTER_DEFAULT_HOST "qso.freedv.org"
#define REPORTER_MAX_STATIONS 1500

typedef struct {
  char host[128];       // host[:port], "ws://" prefix = no TLS; empty = default
  char call[16];
  char grid[12];
  char version[48];
  int  rx_only;
} reporter_config_t;

typedef struct {
  char      sid[40];
  char      call[24];
  char      grid[12];
  char      version[48];
  int       rx_only;
  uint64_t  freq;
  char      sideband[4];
  char      mode[16];
  int       transmitting;
  char      msg[128];
  char      last_tx[32];
  char      rx_call[24];
  char      rx_mode[16];
  int       rx_snr;
  int       has_rx;
  char      last_update[32];
} reporter_station_t;

typedef struct {
  char     call[24];
  uint64_t freq;
  char     sideband[4];
  char     message[128];
  unsigned count;       // number of requests received so far
} reporter_qsy_t;

// NULL = disconnect.  A changed configuration reconnects.
void reporter_configure(const reporter_config_t *cfg);

// own state; only changes are sent
void reporter_set_freq(uint64_t hz, const char *sideband);
void reporter_set_tx(const char *mode, int transmitting);
void reporter_set_message(const char *msg);
void reporter_set_hidden(int hidden);

// dropped when not connected (as FreeDV does)
void reporter_send_rx(const char *call, const char *mode, int snr);
void reporter_send_qsy(const char *dest_sid, uint64_t hz, const char *sideband, const char *msg);

void     reporter_status(char *text, int len);
int      reporter_is_reporting(void);                // connected with role "report"
unsigned reporter_generation(void);                  // changes with the station list
int      reporter_snapshot(reporter_station_t *out, int max);
void     reporter_last_qsy(reporter_qsy_t *q);

#endif
