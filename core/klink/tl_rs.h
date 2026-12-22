// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Kerchunk Deck Authors
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
//
// Reed-Solomon over GF(256): field polynomial 0x11D, generator roots alpha^0 .. alpha^(nroots-1). Codes are shortened
// from (255, 255 - nroots): a codeword is k data bytes then nroots parity bytes, k + nroots <= 255. Decoding takes
// erasures (positions known to be bad, from Manchester violations) and corrects e errors and f erasures while
// 2e + f <= nroots.
#ifndef TL_RS_H
#define TL_RS_H

#include <stdint.h>
#include <stddef.h>

#define TL_RS_MAX_ROOTS 32

// parity[0..nroots) for data[0..k)
void tl_rs_encode(const uint8_t *data, size_t k, uint8_t *parity, unsigned nroots);
// Corrects cw[0..n) in place (n = k + nroots). eras[]: positions (0 = first byte) known bad, neras of them.
// Returns the number of bytes corrected (0: it was clean), or -1 when it can't be corrected.
int tl_rs_decode(uint8_t *cw, size_t n, unsigned nroots, const uint16_t *eras, unsigned neras);

#endif
