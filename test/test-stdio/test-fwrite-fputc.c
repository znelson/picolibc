/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright © 2026 Picolibc contributors
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above
 *    copyright notice, this list of conditions and the following
 *    disclaimer in the documentation and/or other materials provided
 *    with the distribution.
 *
 * 3. Neither the name of the copyright holder nor the names of its
 *    contributors may be used to endorse or promote products derived
 *    from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 * FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 * COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT,
 * INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
 * STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED
 * OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/*
 * Regression test for an off-by-one in __bufio_put.
 *
 * fwrite is permitted to exit with the internal bufio buffer exactly
 * full (bf->len == bf->size) -- it checks for a full buffer at loop
 * entry, not at loop exit. Before this was fixed, __bufio_put wrote
 * bf->buf[bf->len++] = c BEFORE checking for overflow, so an fputc
 * following such an fwrite would write one byte past the buffer.
 *
 * The on-disk file ends up the same size in both buggy and fixed
 * runs (the overflow byte is included in the flush instead of in
 * the next buffer), so we can't observe the bug by inspecting the
 * file. Instead we hand picolibc a buffer of our own via setvbuf
 * and place a sentinel byte immediately after it; the off-by-one
 * scribbles on the sentinel.
 *
 * Note: the bug only manifests when -Dfast-bufio=true is set. With
 * the default per-byte fwrite path, every byte goes through
 * __bufio_put, which flushes on the boundary that crosses bf->size,
 * so bf->len never lands exactly at bf->size on a subsequent call.
 * When fast-bufio is off this test prints a skip notice and exits 0.
 */

#define _DEFAULT_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#ifndef TEST_FILE_NAME
#define TEST_FILE_NAME "FWFP.TXT"
#endif

#define check(condition, message)                    \
    do {                                             \
        if (!(condition)) {                          \
            printf("%s: %s\n", message, #condition); \
            return 1;                                \
        }                                            \
    } while (0)

/*
 * Pick a small stdio buffer size for the test so the alignment is
 * easy to set up and the sentinel placement is unambiguous. The
 * buffer is allocated by us and handed to picolibc via setvbuf;
 * a guard byte sits at user_buf[TEST_BUF_SIZE].
 */
#define TEST_BUF_SIZE 64
/* Picked so no character written by either test ever coincides with the
 * sentinel value (avoids a false-pass when the off-by-one happens to
 * write a byte equal to SENTINEL on top of the sentinel itself). */
#define SENTINEL      0xCC

static int
test_fwrite_then_fputc(const char *file_name)
{
    /* user_buf has TEST_BUF_SIZE + 1 bytes; picolibc gets the first
     * TEST_BUF_SIZE, the last byte is our sentinel. */
    unsigned char user_buf[TEST_BUF_SIZE + 1];
    memset(user_buf, 0, sizeof(user_buf));
    user_buf[TEST_BUF_SIZE] = SENTINEL;

    FILE *f = fopen(file_name, "wb");
    check(f != NULL, "fopen wb");

    /* Use our buffer as the stdio buffer. _IOFBF + non-NULL buf +
     * explicit size makes picolibc use it directly. */
    check(setvbuf(f, (char *)user_buf, _IOFBF, TEST_BUF_SIZE) == 0,
          "setvbuf");

    char filler[TEST_BUF_SIZE];
    memset(filler, 'A', sizeof(filler));

    /* After this fwrite, bf->len == bf->size exactly. */
    size_t w = fwrite(filler, 1, TEST_BUF_SIZE, f);
    check(w == (size_t)TEST_BUF_SIZE, "fwrite full buffer");

    /* The next put-style call must flush first, then write into a
     * fresh buffer. Pre-fix, it writes user_buf[TEST_BUF_SIZE] = 'Z',
     * overwriting our sentinel. */
    int rc = fputc('Z', f);
    check(rc == 'Z', "fputc returns char");

    /* THE BUG-DETECTING CHECK: sentinel byte must still be SENTINEL.
     * If __bufio_put wrote past the buffer, it will be 'Z' instead. */
    check(user_buf[TEST_BUF_SIZE] == SENTINEL,
          "sentinel preserved -- off-by-one detected if this fails");

    check(fclose(f) == 0, "fclose");
    return 0;
}

/*
 * Repeat the same hazard across many fwrite calls of varying sizes,
 * each followed by an fputc. With TEST_BUF_SIZE = 64, alignment hits
 * the bf->len == bf->size case several times across the iterations.
 */
static int
test_alternating_pattern(const char *file_name)
{
    unsigned char user_buf[TEST_BUF_SIZE + 1];
    memset(user_buf, 0, sizeof(user_buf));
    user_buf[TEST_BUF_SIZE] = SENTINEL;

    FILE *f = fopen(file_name, "wb");
    check(f != NULL, "fopen wb 2");
    check(setvbuf(f, (char *)user_buf, _IOFBF, TEST_BUF_SIZE) == 0,
          "setvbuf 2");

    for (int i = 1; i < 200; i++) {
        char chunk[8];
        int  n = (i % 7) + 1; /* 1..7 bytes per fwrite */
        memset(chunk, 'a' + (i % 26), (size_t)n);
        check(fwrite(chunk, 1, (size_t)n, f) == (size_t)n, "fwrite chunk");
        check(fputc('!' + (i % 16), f) != EOF, "fputc after chunk");
        check(user_buf[TEST_BUF_SIZE] == SENTINEL,
              "sentinel preserved across alternating writes");
    }
    check(fclose(f) == 0, "fclose 2");
    return 0;
}

int
main(int argc, char **argv)
{
    const char *file_name = TEST_FILE_NAME;
    (void)argc;
    (void)argv;

#ifndef __FAST_BUFIO
    /*
     * The off-by-one only triggers via fwrite's memcpy-based fast
     * path. Without fast-bufio, fwrite per-byte through __bufio_put
     * which flushes correctly. Nothing to test here.
     */
    printf("skipped: requires -Dfast-bufio=true\n");
    return 0;
#else
    int status = 0;
    if (test_fwrite_then_fputc(file_name) != 0)
        status = 1;
    if (test_alternating_pattern(file_name) != 0)
        status = 1;

    (void)remove(file_name);
    return status;
#endif
}
