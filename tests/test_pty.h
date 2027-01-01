/**
 * @file test_pty.h
 * @brief openpty() is declared in a different header on macOS.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @license MIT — see LICENSE for details.
 */
#ifndef ZYTERM_TEST_PTY_H_
#define ZYTERM_TEST_PTY_H_

#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif

#endif
