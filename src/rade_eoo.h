/*
 * rade_eoo.h  --  own callsign for RADE V1 and V2, FreeDV wire formats
 *
 * C version of the encoder in rade_text.cpp, ldpc_encode.cpp and HRA_56_56.h
 * of freedv-backend (https://github.com/freedv/freedv-backend), so that
 * FreeDV can decode the callsign.
 * V1: end-of-over frame: CRC8 + 8 characters of 6 bit, LDPC(112,56),
 *     interleaved, 56 QPSK symbols.
 * V2: aux data channel, one bit per modem frame, repeated all over long
 *     (branch radev2-dev of freedv-backend, a development format): CRC8,
 *     block number, 8 characters base 38, LDPC(112,56), interleaved.
 *
 * Original code: Copyright (c) 2021-2026 Mooneer Salem. All rights reserved.
 * BSD-2-Clause-style notice (as in rade_text.cpp / ldpc_encode.cpp of freedv-backend):
 *
 * - Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 *
 * - Redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER
 * OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
 * LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 * NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#ifndef RADE_EOO_H
#define RADE_EOO_H

#include <stdint.h>
#include <string.h>

#define RADE_EOO_CHARS 8
#define RADE_EOO_SYMS  56

// information part of the parity check matrix, one row per word, bit j = column j
static const uint64_t rade_eoo_ha[RADE_EOO_SYMS] = {
  0x00010000002008ULL, 0x40200100000000ULL, 0x00404000200000ULL, 0x00080004000002ULL,
  0x80040000000040ULL, 0x00200000200800ULL, 0x000000000c4000ULL, 0x40110000000000ULL,
  0x00000000108020ULL, 0x00008000400002ULL, 0x00001040000080ULL, 0x18000000000008ULL,
  0x00000000001005ULL, 0x000000800000c0ULL, 0x0c000000080000ULL, 0x00000000201200ULL,
  0x000000c0000002ULL, 0x00000000800401ULL, 0x00080048000000ULL, 0x00020800000040ULL,
  0x01000000000404ULL, 0x00002009000000ULL, 0x00800020020000ULL, 0x00000000940000ULL,
  0x80002000010000ULL, 0x00800002004000ULL, 0x02020000000080ULL, 0x00004010001000ULL,
  0x00000002400100ULL, 0x02000100000800ULL, 0x20104000000000ULL, 0x00000002040020ULL,
  0x00001008010000ULL, 0x80008080000000ULL, 0x00000000002204ULL, 0x00000004400020ULL,
  0x00210000000200ULL, 0x00080001020000ULL, 0x00100010000008ULL, 0x00040a00000000ULL,
  0x10000010000001ULL, 0x09000000002000ULL, 0x0000a000000100ULL, 0x00000000100410ULL,
  0x04000020004000ULL, 0x00420000000800ULL, 0x00000020008010ULL, 0x02001400000000ULL,
  0x05000000000010ULL, 0x00040400010000ULL, 0x00000004028000ULL, 0x20400800000000ULL,
  0x10000000880000ULL, 0x00800001000100ULL, 0x60000200000000ULL, 0x00000700000000ULL,
};

// CRC8, polynomial 0x1D
static uint8_t rade_eoo_crc(const uint8_t *data, int len) {
  uint8_t crc = 0;

  for (int i = 0; i < len; i++) {
    crc ^= data[i];

    for (int k = 0; k < 8; k++) {
      crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x1D) : (uint8_t)(crc << 1);
    }
  }

  return crc;
}

// systematic LDPC(112,56): bit[0..55] = info, bit[56..111] = parity
static void rade_eoo_ldpc(uint64_t info, uint8_t *bit) {
  uint8_t parity = 0;

  for (int i = 0; i < RADE_EOO_SYMS; i++) {
    bit[i] = (info >> i) & 1;
    parity ^= (uint8_t)__builtin_parityll(info & rade_eoo_ha[i]);
    bit[RADE_EOO_SYMS + i] = parity;
  }
}

// FreeDV 6 bit character set; 0 = character not allowed
static int rade_eoo_code(char c) {
  if (c >= '&' && c <= '.') { return c - 37; }

  if (c == '/') { return 46; }

  if (c >= '0' && c <= '9') { return c - '0' + 10; }

  if (c >= 'A' && c <= 'Z') { return c - 'A' + 20; }

  if (c >= 'a' && c <= 'z') { return c - 'a' + 20; }

  return 0;
}

// Fill syms[0..n-1] (I,Q pairs, n = rade_n_eoo_bits()) for the callsign.
// Returns the number of characters encoded, 0 = nothing done.
static int rade_eoo_encode(const char *call, float *syms, int n) {
  uint8_t code[RADE_EOO_CHARS] = {0};
  uint8_t bit[2 * RADE_EOO_SYMS], air[2 * RADE_EOO_SYMS];
  int len = 0;

  if (n < 2 * RADE_EOO_SYMS) { return 0; }

  for (int i = 0; i < RADE_EOO_CHARS && call[i] != 0; i++) {
    int c = rade_eoo_code(call[i]);

    if (c != 0) { code[len++] = c; }
  }

  if (len == 0) { return 0; }

  uint64_t info = rade_eoo_crc(code, len);                     // 8 bit CRC + 8 * 6 bit, LSB first

  for (int i = 0; i < RADE_EOO_CHARS; i++) { info |= (uint64_t)code[i] << (8 + 6 * i); }

  rade_eoo_ldpc(info, bit);

  for (int i = 0; i < RADE_EOO_SYMS; i++) {   // interleave bit pairs
    int j = (37 * i) % RADE_EOO_SYMS;
    air[2 * j]     = bit[2 * i];
    air[2 * j + 1] = bit[2 * i + 1];
  }

  for (int i = 0; i < RADE_EOO_SYMS; i++) {
    int b0 = air[2 * i], b1 = air[2 * i + 1];
    syms[2 * i]     = (b0 == b1) ? (b0 ? -1.0f : 1.0f) : 0.0f;
    syms[2 * i + 1] = (b0 == b1) ? 0.0f : (b0 ? -1.0f : 1.0f);
  }

  for (int i = 2 * RADE_EOO_SYMS; i < n; i++) {   // unused symbols: known (1,0)
    syms[i] = (i % 2) ? 0.0f : 1.0f;
  }

  return len;
}

#define RADE_TEXT_BITS 112

// V2: fill bits[0..111] with the repeating block for the aux data channel
// (bit 1 = symbol -1). Returns the number of characters, 0 = nothing done.
static int rade_v2_text_encode(const char *call, uint8_t *bits) {
  uint8_t buf[1 + RADE_EOO_CHARS] = {4};      // block 0, last block
  uint8_t *code = &buf[1];
  uint8_t bit[RADE_TEXT_BITS];
  int len = 0;

  for (int i = 0; call[i] != 0 && len < RADE_EOO_CHARS; i++) {
    char c = call[i];

    if (c >= '0' && c <= '9') { code[len++] = c - '0' + 1; }
    else if (c >= 'A' && c <= 'Z') { code[len++] = c - 'A' + 11; }
    else if (c >= 'a' && c <= 'z') { code[len++] = c - 'a' + 11; }
    else if (c == '/') { code[len++] = 37; }
  }

  if (len == 0) { return 0; }

  uint64_t packed = 0;

  for (int i = 0; i < RADE_EOO_CHARS; i++) { packed = packed * 38 + code[i]; }

  // CRC (8), last block (1), block number (2), characters (42), 3 spare
  uint64_t info = rade_eoo_crc(buf, sizeof(buf)) | (1ULL << 8) | (packed << 11);
  rade_eoo_ldpc(info, bit);

  for (int i = 0; i < RADE_TEXT_BITS; i++) { bits[(37 * i) % RADE_TEXT_BITS] = bit[i]; }

  return len;
}

#endif
