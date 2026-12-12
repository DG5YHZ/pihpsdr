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
* This is a dependency-free re-implementation of the LimeRFE serial
* control protocol (as documented/implemented in myriadrf/LimeSuite,
* src/limeRFE/limeRFE_cmd.cpp, Apache-2.0 licensed). It talks directly
* to the LimeRFE's own USB-CDC virtual COM port at 9600 8N1 and does
* NOT link against LimeSuite/SoapySDR for this purpose - the LimeRFE
* is a self-contained MCU-controlled front end with its own command
* set, independent of whichever SDR (Pluto, LimeSDR, ...) is doing the
* actual RX/TX.
*
* STATUS: prototype. Build-flag-wired (Makefile LIMERFE=ON) and hooked into
* soapy_protocol.c/radio.c. GUI controls live in the PA menu (pa_menu.c).
*/

#ifndef _LIMERFE_H_
#define _LIMERFE_H_

//
// Compile-time enable happens via the LIMERFE Makefile flag (-DLIMERFE).
//
// have_limerfe is the PERSISTED user setting ("try to use a LimeRFE"),
// saved/restored like any other radio property (see radio.c). It is
// never cleared automatically on a failed probe - use limerfe_detected
// (below) to find out whether a LimeRFE is actually present right now.
//
extern int  have_limerfe;               // 1 if the user wants a LimeRFE driven
extern char limerfe_serial[128];        // e.g. "/dev/ttyUSB0" or "/dev/serial/by-id/..."

//
// Live status, updated by limerfe_init() (called at startup if
// have_limerfe, and again whenever the user hits "recheck" in the GUI
// or changes the serial port). This is what the GUI shows so the user
// has SOME indication the board was actually found, as opposed to just
// assuming it based on the enable checkbox.
//
extern int limerfe_detected;            // 1 if the last probe got a HELLO reply
extern int limerfe_fw_version;          // valid only if limerfe_detected
extern int limerfe_hw_version;          // valid only if limerfe_detected

//
// RFE_MODE_* / RFE_PORT_* / RFE_CID_* mirror the constants from
// LimeSuite's limeRFE.h so the mapping table in limerfe.c reads the
// same as Lime's own examples.
//
#define LIMERFE_MODE_RX    0
#define LIMERFE_MODE_TX    1
#define LIMERFE_MODE_NONE  2
#define LIMERFE_MODE_TXRX  3

// LimeRFE physical connectors. RX and TX can independently be routed to
// any of these (some antenna setups use e.g. J3 for RX/TX shared, others
// split RX and TX onto separate ports/filters) - selectable in the PA menu.
#define LIMERFE_PORT_1   1   // J3 - "TX/RX"
#define LIMERFE_PORT_2   2   // J4 - "TX" only
#define LIMERFE_PORT_3   3   // J5 - "30 MHz TX/RX"

//
// Port routing rules (LimeRFE hardware):
//  - HF up to 70 MHz (HAM_0030 and HAM_0070 channels, i.e. 160m..4m):
//    TX is ONLY possible on J5, there is no other route. RX can be on
//    J5 or on J3 -> limerfe_hf_rx_port (LIMERFE_PORT_3 = J5, or
//    LIMERFE_PORT_1 = J3), default J5.
//  - 144 MHz and above: TX on J3 (combined with RX) or on J4 (TX only,
//    RX stays on J3, e.g. to drive an external PA) -> limerfe_vhf_split
//    (0 = RX+TX on J3, 1 = RX on J3, TX on J4), default 0.
// The effective ports are chosen per band in limerfe_set_band().
//
extern int limerfe_hf_rx_port;          // LIMERFE_PORT_3 (J5, default) or LIMERFE_PORT_1 (J3)
extern int limerfe_vhf_split;           // 0 = RX+TX on J3 (default), 1 = RX J3 / TX J4

// Human-readable port name for GUI labels, e.g. "TX/RX (J3)".
const char *limerfe_port_name(int port);

//
// PTT-out: the LimeRFE can drive its GPIO0 / GPIO1 pins as PTT-out signals
// for external PAs, in sync with the internal RX/TX mode switch.
// Hardware 1v31: GPIO0 = J12 pin 1, GPIO1 = J12 pin 2.
//   GPIO1 drives RELAY_3 when jumper J22 is on 1-2.
//   GPIO0 drives RELAY_2 only after an external wire J12 pin 1 -> pin 5.
//
// The PTT-out is selected per band group (limerfe_ptt_sel[group]):
//   0 = off, 1 = GPIO0 (RELAY_2), 2 = GPIO1 (RELAY_3), 3 = both
// The group is taken from the band of the TX VFO at the moment of TX.
//
#define LIMERFE_PTT_GROUPS 9
// groups: 0 = 136 kHz..4 m, 1 = 2 m, 2 = 1.25 m, 3 = 70 cm, 4 = 33 cm,
//         5 = 23 cm, 6 = 13 cm, 7 = 9 cm, 8 = Gen / AIR / WWV / XVTR
extern int limerfe_ptt_sel[LIMERFE_PTT_GROUPS];
int limerfe_ptt_group(int band);                 // band enum -> group
const char *limerfe_ptt_group_name(int group);   // for GUI labels
void limerfe_set_ptt_sel(int group, int sel);    // call this instead of writing
                                                 // limerfe_ptt_sel[] directly - it
                                                 // also reconfigures the pins as
                                                 // outputs if the board is connected.

// (Re-)opens limerfe_serial, performs the HELLO handshake and reads
// board info. Safe to call repeatedly (e.g. from a GUI "recheck"
// button, or after the user edited the serial port string) - closes
// any previously open port first. Updates limerfe_detected/_fw_version/
// _hw_version. Returns 0 on success, -1 on error. Does NOT touch
// have_limerfe - call this only when have_limerfe is (about to be) set.
int  limerfe_init(void);
void limerfe_close(void);

// Fills buf with a short human-readable status, e.g.
// "erkannt (FW 3, HW 2)" or "nicht erkannt" - for GUI status labels.
void limerfe_status_string(char *buf, int buflen);

// Called once per "real" band change (see radio_apply_band_settings()).
// band is a piHPSDR _band_enum value (band.h).
void limerfe_set_band(int band);

// Called on every RX<->TX transition (see soapy_protocol_rxtx()/txrx()).
// ptt != 0 means "going to TX". Also drives the PTT-out GPIO (if
// configured) for an external PA, sequenced so the PA is keyed only
// after the RF path is already on TX, and unkeyed before the RF path
// reverts to RX.
void limerfe_set_ptt(int ptt);

#endif /* _LIMERFE_H_ */
