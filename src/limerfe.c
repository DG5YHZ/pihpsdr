/* Copyright (C) 2026 DG5YHZ
* Prototype integration for LimeRFE front-end support (written with AI assistance)
*
*   This program is free software: you can redistribute it and/or modify
*   it under the terms of the GNU General Public License as published by
*   the Free Software Foundation, either version 3 of the License, or
*   (at your option) any later version.
*
*   This program is distributed in the hope that it will be useful,
*   but WITHOUT ANY WARRANTY; without even the implied warranty of
*   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
*   GNU General Public License for more details.
*
*   You should have received a copy of the GNU General Public License
*   along with this program.  If not, see <https://www.gnu.org/licenses/>.
*
* Dependency-free LimeRFE serial control.
*
* Protocol reference: myriadrf/LimeSuite, src/limeRFE/limeRFE_cmd.cpp
* and limeRFE_constants.h (Apache-2.0). The LimeRFE speaks a very small
* fixed-frame protocol over its own USB-CDC virtual COM port at
* 9600 8N1, no LimeSuite/SoapySDR involvement required:
*
*   HELLO   (1 byte,  0x00)                  -> board echoes 0x00
*   CONFIG  (16 bytes, buf[0]=0xd2)          -> sets channel/port/mode/atten
*   MODE    (2 bytes,  buf[0]=0xd1)          -> fast RX/TX/NONE/TXRX switch
*   GET_INFO(16 bytes, buf[0]=0xe1)          -> fw/hw version + status
*
* All multi-byte frames are fixed size and zero-padded; the board's
* reply to CONFIG/MODE echoes the command byte in buf[0] and a result
* code in buf[1].
*
* ATTRIBUTION: the command codes, buffer sizes and frame layout follow
* myriadrf/LimeSuite (src/limeRFE/limeRFE_cmd.cpp, limeRFE_constants.h),
* which is distributed under the Apache License 2.0 (file COPYING of that
* repository; the two source files carry no header of their own). This file
* is an independent re-implementation; see THIRD_PARTY_NOTICES.md.
*
* STATUS: prototype, see limerfe.h (wired via Makefile LIMERFE=ON).
*/

// Needed for CRTSCTS (termios.h) and usleep() (unistd.h) under strict
// standards modes; matches the precedent set in saturndrivers.c.
#define _DEFAULT_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <termios.h>

#include "message.h"
#include "band.h"
#include "vfo.h"
#include "limerfe.h"

//
// ---- Wire protocol constants (mirrors LimeSuite's limeRFE_constants.h) ----
//
#define RFE_BUFFER_SIZE       16
#define RFE_BUFFER_SIZE_MODE   2

#define RFE_CMD_HELLO       0x00
#define RFE_CMD_MODE        0xd1
#define RFE_CMD_CONFIG      0xd2
#define RFE_CMD_CONFGPIO45  0xb1
#define RFE_CMD_SETGPIO45   0xb2
#define RFE_CMD_GET_INFO    0xe1
#define RFE_CMD_RESET       0xe2

// PTT-Ausgang: Auf der Hardware 1v31 kennt die Firmware nur GPIO0 und GPIO1
// (MCU-Pins 0/1, J12 Pin 1/2). Die Auswahl erfolgt pro Bandgruppe,
// siehe limerfe_ptt_sel[] weiter unten.
#define RFE_GPIO_DIR_OUT  0
#define RFE_GPIO_DIR_IN   1

// LimeRFE channel IDs (subset actually used below)
#define RFE_CID_WB_1000      1   // wideband <1 GHz - used as HF/general fallback
#define RFE_CID_WB_4000      2   // wideband 1-4 GHz
#define RFE_CID_HAM_0030     3   // HF, all bands below 30 MHz
#define RFE_CID_HAM_0070     4   // 4m
#define RFE_CID_HAM_0145     5   // 2m
#define RFE_CID_HAM_0220     6   // 1.25m
#define RFE_CID_HAM_0435     7   // 70cm
#define RFE_CID_HAM_0920     8   // 33cm
#define RFE_CID_HAM_1280     9   // 23cm
#define RFE_CID_HAM_2400    10   // 13cm

// Port numbering matches LIMERFE_PORT_1/2/3 in limerfe.h (same values,
// used directly below - no separate internal constants needed).

//
// ---- Public state ----
//
int  have_limerfe = 0;
char limerfe_serial[128] = "/dev/ttyUSB0";

int limerfe_detected = 0;
int limerfe_fw_version = 0;
int limerfe_hw_version = 0;

int limerfe_hf_rx_port = LIMERFE_PORT_3;  // RX port for HF..70 MHz (J5 or J3); TX there is always J5
int limerfe_vhf_split = 0;                // >= 144 MHz: 0 = RX+TX on J3, 1 = RX J3 / TX J4
// PTT-Ausgang je Bandgruppe: 0 = aus, 1 = GPIO0 (RELAY_2), 2 = GPIO1 (RELAY_3), 3 = beide
int limerfe_ptt_sel[LIMERFE_PTT_GROUPS] = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };

//
// ---- Internal state ----
//
static int limerfe_fd = -1;
static int limerfe_ptt_active_mask = 0;   // Bits (0 = GPIO0, 1 = GPIO1), die gerade getastet sind

//
// ---- Band -> LimeRFE channel ID mapping ----
//
// This is deliberately a simple static table so it is easy to edit for
// your own setup. All HF bands share the RFE_CID_HAM_0030 channel since
// LimeRFE treats "HF" as a single wideband path below 30 MHz; VHF/UHF
// bands get their dedicated HAM channel IDs. Which physical port (J3/
// J4/J5) is used for RX and TX follows from limerfe_apply_ports() below:
// HF..70 MHz always transmits on J5 (RX on J5 or J3, GUI-selectable),
// 144 MHz and up use J3 combined or J3 RX / J4 TX (GUI-selectable).
//
typedef struct {
  int band;          // piHPSDR band enum (band.h)
  int channel_id;     // RFE_CID_*
} limerfe_band_map_t;

static const limerfe_band_map_t limerfe_band_map[] = {
  { band160,  RFE_CID_HAM_0030 },
  { band80,   RFE_CID_HAM_0030 },
  { band60,   RFE_CID_HAM_0030 },
  { band40,   RFE_CID_HAM_0030 },
  { band30,   RFE_CID_HAM_0030 },
  { band20,   RFE_CID_HAM_0030 },
  { band17,   RFE_CID_HAM_0030 },
  { band15,   RFE_CID_HAM_0030 },
  { band12,   RFE_CID_HAM_0030 },
  { band10,   RFE_CID_HAM_0030 },
  { band6,    RFE_CID_HAM_0070 },  // 6m: the HAM_0070 channel covers 50-70 MHz (6m and 4m)
  { band70,   RFE_CID_HAM_0070 },
  { band144,  RFE_CID_HAM_0145 },
  { band220,  RFE_CID_HAM_0220 },
  { band430,  RFE_CID_HAM_0435 },
  { band902,  RFE_CID_HAM_0920 },
  { band1240, RFE_CID_HAM_1280 },
  { band2300, RFE_CID_HAM_2400 },
  { band3400, RFE_CID_WB_4000  },  // above LimeRFE's dedicated HAM channels
};
#define LIMERFE_BAND_MAP_ENTRIES (sizeof(limerfe_band_map) / sizeof(limerfe_band_map[0]))

//
// Chooses the RX and TX port for a channel. HAM_0030 (HF) and HAM_0070
// (50-70 MHz) can only transmit on J5; everything above uses J3/J4.
//
static void limerfe_apply_ports(int channel_id, int *rx, int *tx) {
  if (channel_id == RFE_CID_HAM_0030 || channel_id == RFE_CID_HAM_0070) {
    *tx = LIMERFE_PORT_3;                                  // J5, no alternative
    *rx = (limerfe_hf_rx_port == LIMERFE_PORT_1) ? LIMERFE_PORT_1 : LIMERFE_PORT_3;
  } else {
    *rx = LIMERFE_PORT_1;                                  // J3
    *tx = limerfe_vhf_split ? LIMERFE_PORT_2 : LIMERFE_PORT_1;  // J4 or J3
  }
}

//
// ---- Low-level serial I/O ----
//
static int limerfe_serial_open(const char *port) {
  int fd = open(port, O_RDWR | O_NOCTTY | O_NONBLOCK);
  if (fd < 0) {
    t_print("%s: cannot open %s: %s\n", __func__, port, strerror(errno));
    return -1;
  }

  // Clear O_NONBLOCK again: we want normal blocking reads with a timeout
  // controlled via VTIME/VMIN, matching LimeSuite's own limeRFE_cmd.cpp.
  int flags = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);

  struct termios tio;
  if (tcgetattr(fd, &tio) < 0) {
    t_print("%s: tcgetattr failed: %s\n", __func__, strerror(errno));
    close(fd);
    return -1;
  }

  cfsetispeed(&tio, B9600);
  cfsetospeed(&tio, B9600);

  tio.c_cflag &= ~PARENB;
  tio.c_cflag &= ~CSTOPB;
  tio.c_cflag &= ~CSIZE;
  tio.c_cflag |= CS8;
  tio.c_cflag &= ~CRTSCTS;
  tio.c_cflag |= CREAD | CLOCAL;

  tio.c_iflag &= ~(IXON | IXOFF | IXANY);
  tio.c_lflag &= ~(ICANON | ECHO | ECHOE | ISIG);
  tio.c_oflag &= ~OPOST;

  tio.c_cc[VMIN]  = 0;
  tio.c_cc[VTIME] = 5;  // 0.5s read timeout (deciseconds)

  if (tcsetattr(fd, TCSANOW, &tio) < 0) {
    t_print("%s: tcsetattr failed: %s\n", __func__, strerror(errno));
    close(fd);
    return -1;
  }

  tcflush(fd, TCIOFLUSH);
  return fd;
}

static int limerfe_write(const unsigned char *buf, int len) {
  if (limerfe_fd < 0) { return -1; }
  int n = write(limerfe_fd, buf, len);
  return (n == len) ? 0 : -1;
}

// Blocking-ish read of exactly len bytes, bounded by repeated VTIME
// timeouts (about 1s total), matching the retry style used elsewhere
// in this codebase for slow auxiliary devices.
static int limerfe_read(unsigned char *buf, int len) {
  if (limerfe_fd < 0) { return -1; }
  int received = 0;
  int rounds = 0;
  while (received < len && rounds < 20) {
    int n = read(limerfe_fd, buf + received, len - received);
    if (n > 0) { received += n; }
    rounds++;
  }
  return received;
}

//
// ---- Commands ----
//
static int limerfe_cmd_hello(void) {
  unsigned char buf[1];
  for (int attempt = 0; attempt < 10; attempt++) {
    buf[0] = RFE_CMD_HELLO;
    if (limerfe_write(buf, 1) != 0) { return -1; }
    usleep(200000);
    if (limerfe_read(buf, 1) == 1 && buf[0] == RFE_CMD_HELLO) {
      return 0;
    }
  }
  return -1;
}

// mode: LIMERFE_MODE_RX / TX / NONE / TXRX
static int limerfe_cmd_configure(int channel_id_rx, int channel_id_tx,
                                  int port_rx, int port_tx, int mode) {
  unsigned char buf[RFE_BUFFER_SIZE];
  memset(buf, 0, sizeof(buf));

  buf[0] = RFE_CMD_CONFIG;
  buf[1] = (unsigned char) channel_id_rx;
  buf[2] = (unsigned char) channel_id_tx;
  buf[3] = (unsigned char) port_rx;
  buf[4] = (unsigned char) port_tx;
  buf[5] = (unsigned char) mode;
  buf[6] = 0;  // notch off
  buf[7] = 0;  // attenuation 0 dB
  buf[8] = 0;  // SWR subsystem disabled
  buf[9] = 0;  // SWR source (irrelevant, disabled)

  if (limerfe_write(buf, RFE_BUFFER_SIZE) != 0) { return -1; }
  if (limerfe_read(buf, RFE_BUFFER_SIZE) != RFE_BUFFER_SIZE) { return -1; }
  return buf[1];  // result code, 0 == RFE_SUCCESS
}

static int limerfe_cmd_mode(int mode) {
  unsigned char buf[RFE_BUFFER_SIZE_MODE];
  memset(buf, 0, sizeof(buf));
  buf[0] = RFE_CMD_MODE;
  buf[1] = (unsigned char) mode;

  if (limerfe_write(buf, RFE_BUFFER_SIZE_MODE) != 0) { return -1; }
  if (limerfe_read(buf, RFE_BUFFER_SIZE_MODE) != RFE_BUFFER_SIZE_MODE) { return -1; }
  return buf[1];
}

// fw_ver/hw_ver out params may be NULL if not needed.
static int limerfe_cmd_get_info(int *fw_ver, int *hw_ver) {
  unsigned char buf[RFE_BUFFER_SIZE];
  memset(buf, 0, sizeof(buf));
  buf[0] = RFE_CMD_GET_INFO;

  if (limerfe_write(buf, RFE_BUFFER_SIZE) != 0) { return -1; }
  if (limerfe_read(buf, RFE_BUFFER_SIZE) != RFE_BUFFER_SIZE) { return -1; }
  if (fw_ver) { *fw_ver = buf[1]; }
  if (hw_ver) { *hw_ver = buf[2]; }
  return 0;
}

static int limerfe_cmd_confgpio(int gpio, int direction) {
  if (gpio != 0 && gpio != 1) { return -1; }
  unsigned char buf[RFE_BUFFER_SIZE];
  memset(buf, 0, sizeof(buf));
  buf[0] = RFE_CMD_CONFGPIO45;
  buf[1] = (unsigned char) gpio;
  buf[2] = (unsigned char) direction;

  if (limerfe_write(buf, RFE_BUFFER_SIZE) != 0) {
    t_print("%s: GPIO%d write failed\n", __func__, gpio);
    return -1;
  }
  if (limerfe_read(buf, RFE_BUFFER_SIZE) != RFE_BUFFER_SIZE) { return -1; }
  return 0;
}

static int limerfe_cmd_setgpio(int gpio, int val) {
  if (gpio != 0 && gpio != 1) { return -1; }
  unsigned char buf[RFE_BUFFER_SIZE];
  memset(buf, 0, sizeof(buf));
  buf[0] = RFE_CMD_SETGPIO45;
  buf[1] = (unsigned char) gpio;
  buf[2] = (unsigned char) val;

  if (limerfe_write(buf, RFE_BUFFER_SIZE) != 0) {
    t_print("%s: GPIO%d write failed\n", __func__, gpio);
    return -1;
  }
  if (limerfe_read(buf, RFE_BUFFER_SIZE) != RFE_BUFFER_SIZE) { return -1; }
  return 0;
}

//
// ---- PTT-out: Bandgruppen und Pin-Masken ----
//
int limerfe_ptt_group(int band) {
  if (band >= band136 && band <= band70) { return 0; }    // 136 kHz .. 4 m
  switch (band) {
  case band144:  return 1;
  case band220:  return 2;
  case band430:  return 3;
  case band902:  return 4;
  case band1240: return 5;
  case band2300: return 6;
  case band3400: return 7;
  default:       return 8;                                // bandGen, bandAIR, bandWWV, XVTR
  }
}

const char *limerfe_ptt_group_name(int group) {
  static const char *names[LIMERFE_PTT_GROUPS] = {
    "HF bis 4 m", "2 m", "1,25 m", "70 cm", "33 cm", "23 cm", "13 cm", "9 cm", "Gen / Sonstige"
  };
  return (group >= 0 && group < LIMERFE_PTT_GROUPS) ? names[group] : "?";
}

// Auswahl (0..3) -> Bitmaske der GPIO-Pins (Bit0 = GPIO0, Bit1 = GPIO1)
static int limerfe_sel_to_mask(int sel) {
  return (sel >= 1 && sel <= 3) ? sel : 0;
}

// Alle Pins, die in irgendeiner Gruppe benutzt werden
static int limerfe_ptt_used_mask(void) {
  int m = 0;
  for (int g = 0; g < LIMERFE_PTT_GROUPS; g++) { m |= limerfe_sel_to_mask(limerfe_ptt_sel[g]); }
  return m;
}

static void limerfe_ptt_set_pins(int mask, int val) {
  for (int pin = 0; pin < 2; pin++) {
    if (mask & (1 << pin)) { limerfe_cmd_setgpio(pin, val); }
  }
}

// Benutzte Pins als Ausgang konfigurieren und auf low (= nicht getastet) setzen.
static void limerfe_ptt_pins_init(void) {
  int used = limerfe_ptt_used_mask();
  for (int pin = 0; pin < 2; pin++) {
    if (used & (1 << pin)) {
      limerfe_cmd_confgpio(pin, RFE_GPIO_DIR_OUT);
      limerfe_cmd_setgpio(pin, 0);
    }
  }
  limerfe_ptt_active_mask = 0;
}

//
// ---- Public API ----
//
int limerfe_init(void) {
  // Unlike have_limerfe (a persisted user preference), limerfe_detected
  // is always recomputed here and never left stale.
  limerfe_detected = 0;

  if (limerfe_fd >= 0) {
    // Re-init (e.g. GUI "recheck", or the serial port string changed):
    // close whatever we had open first.
    close(limerfe_fd);
    limerfe_fd = -1;
  }

  limerfe_fd = limerfe_serial_open(limerfe_serial);
  if (limerfe_fd < 0) {
    t_print("%s: could not open LimeRFE on %s\n", __func__, limerfe_serial);
    return -1;
  }

  if (limerfe_cmd_hello() != 0) {
    t_print("%s: LimeRFE did not answer HELLO on %s\n", __func__, limerfe_serial);
    close(limerfe_fd);
    limerfe_fd = -1;
    return -1;
  }

  limerfe_fw_version = 0;
  limerfe_hw_version = 0;
  limerfe_cmd_get_info(&limerfe_fw_version, &limerfe_hw_version);
  limerfe_detected = 1;
  t_print("%s: LimeRFE connected on %s (FW %d, HW %d)\n", __func__, limerfe_serial,
          limerfe_fw_version, limerfe_hw_version);

  // Start in RX with the general HF channel and the configured ports,
  // until the first band change picks something more specific.
  {
    int rx_port, tx_port;
    limerfe_apply_ports(RFE_CID_HAM_0030, &rx_port, &tx_port);
    limerfe_cmd_configure(RFE_CID_HAM_0030, RFE_CID_HAM_0030,
                           rx_port, tx_port, LIMERFE_MODE_RX);
  }

  // (Re-)establish the PTT-out GPIOs as outputs, low (= not keyed).
  limerfe_ptt_pins_init();
  return 0;
}

void limerfe_close(void) {
  if (limerfe_fd >= 0) {
    // Leave the board in a safe RX-only state (and PA unkeyed) before
    // disconnecting.
    limerfe_ptt_set_pins(limerfe_ptt_used_mask() | limerfe_ptt_active_mask, 0);
    limerfe_ptt_active_mask = 0;
    limerfe_cmd_mode(LIMERFE_MODE_RX);
    close(limerfe_fd);
    limerfe_fd = -1;
  }
  limerfe_detected = 0;
}

const char *limerfe_port_name(int port) {
  switch (port) {
  case LIMERFE_PORT_1: return "TX/RX (J3)";
  case LIMERFE_PORT_2: return "TX (J4)";
  case LIMERFE_PORT_3: return "30 MHz TX/RX (J5)";
  default:             return "?";
  }
}

void limerfe_set_ptt_sel(int group, int sel) {
  if (group < 0 || group >= LIMERFE_PTT_GROUPS) { return; }
  if (sel < 0 || sel > 3) { sel = 0; }
  // Vorher getastete Pins sicher loslassen, dann neu konfigurieren.
  if (limerfe_fd >= 0) {
    limerfe_ptt_set_pins(limerfe_ptt_used_mask() | limerfe_ptt_active_mask, 0);
  }
  limerfe_ptt_sel[group] = sel;
  if (limerfe_fd >= 0) { limerfe_ptt_pins_init(); }
}

void limerfe_status_string(char *buf, int buflen) {
  if (limerfe_detected) {
    snprintf(buf, buflen, "erkannt (FW %d, HW %d)", limerfe_fw_version, limerfe_hw_version);
  } else {
    snprintf(buf, buflen, "nicht erkannt");
  }
}

void limerfe_set_band(int band) {
  if (!have_limerfe || limerfe_fd < 0) { return; }

  const limerfe_band_map_t *entry = NULL;
  for (unsigned int i = 0; i < LIMERFE_BAND_MAP_ENTRIES; i++) {
    if (limerfe_band_map[i].band == band) {
      entry = &limerfe_band_map[i];
      break;
    }
  }
  if (entry == NULL) {
    // No mapping (e.g. bandGen/bandAIR/bandWWV/an XVTR band): leave the
    // LimeRFE on whatever channel was last configured rather than
    // guessing.
    t_print("%s: no LimeRFE mapping for band %d, leaving unchanged\n", __func__, band);
    return;
  }

  int rx_port, tx_port;
  limerfe_apply_ports(entry->channel_id, &rx_port, &tx_port);
  t_print("%s: band=%d -> channel=%d rx_port=%d tx_port=%d\n", __func__, band,
          entry->channel_id, rx_port, tx_port);
  int rc = limerfe_cmd_configure(entry->channel_id, entry->channel_id,
                                  rx_port, tx_port, LIMERFE_MODE_RX);
  if (rc != 0) {
    t_print("%s: CONFIG failed, result=%d\n", __func__, rc);
  }
}

void limerfe_set_ptt(int ptt) {
  if (!have_limerfe || limerfe_fd < 0) { return; }

  if (ptt) {
    // RX -> TX: switch the RF path to TX first, THEN key the external PA(s)
    // of the band group of the TX VFO, so the PA never sees a mid-switch
    // transient.
    int rc = limerfe_cmd_mode(LIMERFE_MODE_TX);
    if (rc != 0) {
      t_print("%s: MODE(TX) failed, result=%d\n", __func__, rc);
    }
    int group = limerfe_ptt_group(vfo[vfo_get_tx_vfo()].band);
    limerfe_ptt_active_mask = limerfe_sel_to_mask(limerfe_ptt_sel[group]);
    limerfe_ptt_set_pins(limerfe_ptt_active_mask, 1);
  } else {
    // TX -> RX: un-key exactly the pins that were keyed (even if the band
    // changed meanwhile) FIRST, then switch the RF path back to RX, so we
    // never revert the path while a PA is still on.
    limerfe_ptt_set_pins(limerfe_ptt_active_mask, 0);
    limerfe_ptt_active_mask = 0;
    int rc = limerfe_cmd_mode(LIMERFE_MODE_RX);
    if (rc != 0) {
      t_print("%s: MODE(RX) failed, result=%d\n", __func__, rc);
    }
  }
}
