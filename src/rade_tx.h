// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 DG5YHZ  (see LIZENZ_DG5YHZ.md)
/*
 * rade_tx.h  --  RADE (FreeDV) transmit path for piHPSDR
 *
 * Takes microphone audio (48 kHz), encodes it with the RADE encoder
 * (rade_c, loaded at run time with dlopen) and returns the modem signal
 * (48 kHz) which is then sent through the normal SSB (DIGU/DIGL) TX chain.
 *
 * Threading: rade_tx_sample() is called from the TX audio thread, the
 * encoder runs in an own worker thread, all other functions are called
 * from the GUI thread.
 */

#ifndef RADE_TX_H
#define RADE_TX_H

// Own callsign sent with RADE V1 and V2, max. 8 characters,
// empty = none. Used from the next over on.
#define RADE_CALL_SIZE 9
extern char rade_callsign[RADE_CALL_SIZE];

// version = 1 or 2. Returns 0 on success, else -1 and a text in err.
int    rade_tx_start(int version, char *err, int errlen);
void   rade_tx_stop(void);

// One 48 kHz microphone sample in (+-1.0), one 48 kHz modem sample out.
// Returns silence if the encoder is not running.
double rade_tx_sample(double mic);

// End of over: encode what is left, append the end-of-over frame.
void   rade_tx_finish(void);

// 1 if everything after rade_tx_finish() has been fetched (or not running)
int    rade_tx_drained(void);

#endif
