#if !defined(_WIN32)
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "repl/repl_term.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#else
#include <errno.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/time.h>
#include <termios.h>
#include <unistd.h>
#endif

static TZrBool g_zr_cli_repl_term_raw = ZR_FALSE;
static TZrBool g_zr_cli_repl_term_atexit = ZR_FALSE;
static TZrBool g_zr_cli_repl_term_capturing = ZR_FALSE;
static TZrUInt32 g_zr_cli_repl_term_rows = 0u;
static TZrUInt32 g_zr_cli_repl_term_columns = 0u;
#if !defined(_WIN32)
static volatile sig_atomic_t g_zr_cli_repl_term_winch = 0;
static void repl_term_on_winch(int signalNumber) {
    (void)signalNumber;
    g_zr_cli_repl_term_winch = 1;
}
#endif

#if defined(_WIN32)
static DWORD g_zr_cli_repl_term_in_mode = 0;
static DWORD g_zr_cli_repl_term_out_mode = 0;
static HANDLE g_zr_cli_repl_term_out = INVALID_HANDLE_VALUE;
static HANDLE g_zr_cli_repl_term_err = INVALID_HANDLE_VALUE;
static int g_zr_cli_repl_term_saved_out = -1;
static int g_zr_cli_repl_term_saved_err = -1;
static HANDLE g_zr_cli_repl_term_capture_read = INVALID_HANDLE_VALUE;
static HANDLE g_zr_cli_repl_term_capture_write = INVALID_HANDLE_VALUE;
static int g_zr_cli_repl_term_capture_write_fd = -1;
#else
static struct termios g_zr_cli_repl_term_orig;
static int g_zr_cli_repl_term_saved_out = -1;
static int g_zr_cli_repl_term_saved_err = -1;
static int g_zr_cli_repl_term_capture_read = -1;
#endif

static void repl_term_restore_atexit(void) {
    ZrCli_ReplTerm_CaptureEnd();
    ZrCli_ReplTerm_DisableRaw();
}

static void repl_term_register_atexit(void) {
    if (!g_zr_cli_repl_term_atexit) {
        atexit(repl_term_restore_atexit);
        g_zr_cli_repl_term_atexit = ZR_TRUE;
    }
}

TZrBool ZrCli_ReplTerm_IsInteractive(void) {
#if defined(_WIN32)
    DWORD mode = 0;
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    return (TZrBool)(_isatty(_fileno(stdin)) && _isatty(_fileno(stdout)) &&
                     input != INVALID_HANDLE_VALUE && output != INVALID_HANDLE_VALUE &&
                     GetConsoleMode(input, &mode) && GetConsoleMode(output, &mode));
#else
    return (TZrBool)(isatty(STDIN_FILENO) && isatty(STDOUT_FILENO));
#endif
}

TZrBool ZrCli_ReplTerm_GetSize(TZrUInt32 *rows, TZrUInt32 *columns) {
    if (rows != ZR_NULL) {
        *rows = 24u;
    }
    if (columns != ZR_NULL) {
        *columns = 80u;
    }
#if defined(_WIN32)
    {
        CONSOLE_SCREEN_BUFFER_INFO info;
        HANDLE output = g_zr_cli_repl_term_out != INVALID_HANDLE_VALUE ? g_zr_cli_repl_term_out
                                                                      : GetStdHandle(STD_OUTPUT_HANDLE);
        if (output == INVALID_HANDLE_VALUE || !GetConsoleScreenBufferInfo(output, &info)) {
            return ZR_FALSE;
        }
        if (rows != ZR_NULL) {
            *rows = (TZrUInt32)(info.srWindow.Bottom - info.srWindow.Top + 1);
        }
        if (columns != ZR_NULL) {
            *columns = (TZrUInt32)(info.srWindow.Right - info.srWindow.Left + 1);
        }
        return ZR_TRUE;
    }
#else
    {
        struct winsize size;
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) != 0 || size.ws_row == 0 || size.ws_col == 0) {
            return ZR_FALSE;
        }
        if (rows != ZR_NULL) {
            *rows = size.ws_row;
        }
        if (columns != ZR_NULL) {
            *columns = size.ws_col;
        }
        return ZR_TRUE;
    }
#endif
}

TZrBool ZrCli_ReplTerm_EnableRaw(void) {
    if (g_zr_cli_repl_term_raw) {
        return ZR_TRUE;
    }
    if (!ZrCli_ReplTerm_IsInteractive()) {
        return ZR_FALSE;
    }
    repl_term_register_atexit();

#if defined(_WIN32)
    {
        HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD inMode = 0;
        DWORD outMode = 0;
        if (!GetConsoleMode(input, &inMode) || !GetConsoleMode(output, &outMode)) {
            return ZR_FALSE;
        }
        g_zr_cli_repl_term_in_mode = inMode;
        g_zr_cli_repl_term_out_mode = outMode;
        g_zr_cli_repl_term_out = output;
        g_zr_cli_repl_term_err = GetStdHandle(STD_ERROR_HANDLE);
        if (!SetConsoleMode(input, (inMode | ENABLE_WINDOW_INPUT) &
                                           ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT))) {
            return ZR_FALSE;
        }
        (void)SetConsoleMode(output, outMode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        SetConsoleOutputCP(CP_UTF8);
        SetConsoleCP(CP_UTF8);
    }
#else
    if (tcgetattr(STDIN_FILENO, &g_zr_cli_repl_term_orig) != 0) {
        return ZR_FALSE;
    }
    {
        struct termios raw = g_zr_cli_repl_term_orig;
        raw.c_lflag &= (tcflag_t)~(ECHO | ICANON | IEXTEN | ISIG);
        raw.c_iflag &= (tcflag_t)~(IXON | ICRNL);
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) {
            return ZR_FALSE;
        }
    }
#endif
    g_zr_cli_repl_term_raw = ZR_TRUE;
#if !defined(_WIN32)
    (void)signal(SIGWINCH, repl_term_on_winch);
#endif
    (void)ZrCli_ReplTerm_PollResize(ZR_NULL, ZR_NULL);
    return ZR_TRUE;
}

void ZrCli_ReplTerm_DisableRaw(void) {
    if (!g_zr_cli_repl_term_raw) {
        return;
    }
#if defined(_WIN32)
    (void)SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), g_zr_cli_repl_term_in_mode);
    (void)SetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), g_zr_cli_repl_term_out_mode);
#else
    (void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_zr_cli_repl_term_orig);
    (void)signal(SIGWINCH, SIG_DFL);
#endif
    g_zr_cli_repl_term_raw = ZR_FALSE;
}

static void repl_term_write_bytes(const TZrChar *text, TZrSize length) {
    if (text == ZR_NULL || length == 0u) {
        return;
    }
#if defined(_WIN32)
    {
        HANDLE output = g_zr_cli_repl_term_capturing && g_zr_cli_repl_term_out != INVALID_HANDLE_VALUE
                                ? g_zr_cli_repl_term_out
                                : GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD written = 0;
        if (output != INVALID_HANDLE_VALUE && GetFileType(output) == FILE_TYPE_CHAR) {
            (void)WriteFile(output, text, (DWORD)length, &written, ZR_NULL);
            return;
        }
    }
    if (g_zr_cli_repl_term_saved_out >= 0) {
        (void)_write(g_zr_cli_repl_term_saved_out, text, (unsigned int)length);
        return;
    }
    fwrite(text, 1, length, stdout);
    fflush(stdout);
#else
    {
        int fd = g_zr_cli_repl_term_saved_out >= 0 ? g_zr_cli_repl_term_saved_out : STDOUT_FILENO;
        while (length > 0u) {
            ssize_t written = write(fd, text, length);
            if (written < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (written == 0) {
                break;
            }
            text += written;
            length -= (TZrSize)written;
        }
    }
#endif
}

void ZrCli_ReplTerm_Write(const TZrChar *text) {
    if (text != ZR_NULL) {
        repl_term_write_bytes(text, strlen(text));
    }
}

void ZrCli_ReplTerm_Writef(const TZrChar *format, ...) {
    va_list args;
    va_list copy;
    int needed;
    char stackBuffer[512];
    char *heapBuffer = ZR_NULL;
    char *message = stackBuffer;

    if (format == ZR_NULL) {
        return;
    }
    va_start(args, format);
    va_copy(copy, args);
    needed = vsnprintf(stackBuffer, sizeof(stackBuffer), format, copy);
    va_end(copy);
    if (needed < 0) {
        va_end(args);
        return;
    }
    if ((TZrSize)needed >= sizeof(stackBuffer)) {
        heapBuffer = (char *)malloc((TZrSize)needed + 1u);
        if (heapBuffer == ZR_NULL) {
            va_end(args);
            return;
        }
        vsnprintf(heapBuffer, (TZrSize)needed + 1u, format, args);
        message = heapBuffer;
    }
    va_end(args);
    ZrCli_ReplTerm_Write(message);
    free(heapBuffer);
}

#if defined(_WIN32)
static int repl_term_encode_utf8(wchar_t ch, TZrChar *out) {
    if (ch < 0x80) {
        out[0] = (TZrChar)ch;
        return 1;
    }
    if (ch < 0x800) {
        out[0] = (TZrChar)(0xC0 | (ch >> 6));
        out[1] = (TZrChar)(0x80 | (ch & 0x3F));
        return 2;
    }
    out[0] = (TZrChar)(0xE0 | (ch >> 12));
    out[1] = (TZrChar)(0x80 | ((ch >> 6) & 0x3F));
    out[2] = (TZrChar)(0x80 | (ch & 0x3F));
    return 3;
}

static TZrBool repl_term_read_key_windows(SZrCliReplKey *key) {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    for (;;) {
        INPUT_RECORD record;
        DWORD readCount = 0;
        if (!ReadConsoleInputW(input, &record, 1, &readCount) || readCount == 0) {
            key->kind = ZR_CLI_REPL_KEY_EOF;
            return ZR_TRUE;
        }
        if (record.EventType == WINDOW_BUFFER_SIZE_EVENT) {
            key->kind = ZR_CLI_REPL_KEY_RESIZE;
            return ZR_TRUE;
        }
        if (record.EventType != KEY_EVENT || !record.Event.KeyEvent.bKeyDown) {
            continue;
        }
        switch (record.Event.KeyEvent.wVirtualKeyCode) {
            case VK_RETURN:
                key->kind = ZR_CLI_REPL_KEY_ENTER;
                return ZR_TRUE;
            case VK_BACK:
                key->kind = ZR_CLI_REPL_KEY_BACKSPACE;
                return ZR_TRUE;
            case VK_DELETE:
                key->kind = ZR_CLI_REPL_KEY_DELETE;
                return ZR_TRUE;
            case VK_LEFT:
                key->kind = ZR_CLI_REPL_KEY_LEFT;
                return ZR_TRUE;
            case VK_RIGHT:
                key->kind = ZR_CLI_REPL_KEY_RIGHT;
                return ZR_TRUE;
            case VK_UP:
                key->kind = ZR_CLI_REPL_KEY_UP;
                return ZR_TRUE;
            case VK_DOWN:
                key->kind = ZR_CLI_REPL_KEY_DOWN;
                return ZR_TRUE;
            case VK_HOME:
                key->kind = ZR_CLI_REPL_KEY_HOME;
                return ZR_TRUE;
            case VK_END:
                key->kind = ZR_CLI_REPL_KEY_END;
                return ZR_TRUE;
            case VK_TAB:
                key->kind = ZR_CLI_REPL_KEY_TAB;
                return ZR_TRUE;
            case VK_PRIOR:
                key->kind = ZR_CLI_REPL_KEY_PAGE_UP;
                return ZR_TRUE;
            case VK_NEXT:
                key->kind = ZR_CLI_REPL_KEY_PAGE_DOWN;
                return ZR_TRUE;
            case VK_ESCAPE:
                key->kind = ZR_CLI_REPL_KEY_ESCAPE;
                return ZR_TRUE;
            case VK_F1:
                key->kind = ZR_CLI_REPL_KEY_F1;
                return ZR_TRUE;
            case VK_F2:
                key->kind = ZR_CLI_REPL_KEY_F2;
                return ZR_TRUE;
            case VK_F3:
                key->kind = ZR_CLI_REPL_KEY_F3;
                return ZR_TRUE;
            case VK_F4:
                key->kind = ZR_CLI_REPL_KEY_F4;
                return ZR_TRUE;
            default:
                break;
        }
        if (record.Event.KeyEvent.uChar.UnicodeChar == 3) {
            key->kind = ZR_CLI_REPL_KEY_INTERRUPT;
            return ZR_TRUE;
        }
        if (record.Event.KeyEvent.uChar.UnicodeChar == 4) {
            key->kind = ZR_CLI_REPL_KEY_EOF;
            return ZR_TRUE;
        }
        if (record.Event.KeyEvent.uChar.UnicodeChar == 12) {
            key->kind = ZR_CLI_REPL_KEY_CLEAR;
            return ZR_TRUE;
        }
        if (record.Event.KeyEvent.uChar.UnicodeChar >= 1 && record.Event.KeyEvent.uChar.UnicodeChar <= 26) {
            key->kind = ZR_CLI_REPL_KEY_CTRL;
            key->ctrl = (TZrChar)('a' + record.Event.KeyEvent.uChar.UnicodeChar - 1);
            return ZR_TRUE;
        }
        if (record.Event.KeyEvent.uChar.UnicodeChar >= 32) {
            int length = repl_term_encode_utf8(record.Event.KeyEvent.uChar.UnicodeChar, key->text);
            key->text[length] = '\0';
            key->kind = ZR_CLI_REPL_KEY_CHAR;
            return ZR_TRUE;
        }
    }
}
#else
static int repl_term_read_byte_timeout(unsigned char *byte, TZrUInt32 timeoutMs) {
    if (timeoutMs != 0xFFFFFFFFu) {
        fd_set fds;
        struct timeval timeout;
        int ready;
        FD_ZERO(&fds);
        FD_SET(STDIN_FILENO, &fds);
        timeout.tv_sec = (time_t)(timeoutMs / 1000u);
        timeout.tv_usec = (suseconds_t)((timeoutMs % 1000u) * 1000u);
        ready = select(STDIN_FILENO + 1, &fds, ZR_NULL, ZR_NULL, &timeout);
        if (ready == 0) {
            return -3;
        }
        if (ready < 0) {
            return errno == EINTR ? -2 : -1;
        }
    }
    {
        ssize_t nread = read(STDIN_FILENO, byte, 1);
        if (nread == 0) {
            return 0;
        }
        if (nread < 0) {
            return errno == EINTR ? -2 : -1;
        }
    }
    return 1;
}

static int repl_term_read_byte(unsigned char *byte) {
    return repl_term_read_byte_timeout(byte, 0xFFFFFFFFu);
}

static TZrBool repl_term_read_key_unix(SZrCliReplKey *key) {
    unsigned char byte = 0;
    int status = repl_term_read_byte(&byte);
    if (status <= 0) {
        key->kind = ZR_CLI_REPL_KEY_EOF;
        return ZR_TRUE;
    }
    if (byte == 3) {
        key->kind = ZR_CLI_REPL_KEY_INTERRUPT;
        return ZR_TRUE;
    }
    if (byte == 4) {
        key->kind = ZR_CLI_REPL_KEY_EOF;
        return ZR_TRUE;
    }
    if (byte == 9) {
        key->kind = ZR_CLI_REPL_KEY_TAB;
        return ZR_TRUE;
    }
    if (byte == 10 || byte == 13) {
        key->kind = ZR_CLI_REPL_KEY_ENTER;
        return ZR_TRUE;
    }
    if (byte == 12) {
        key->kind = ZR_CLI_REPL_KEY_CLEAR;
        return ZR_TRUE;
    }
    if (byte == 127 || byte == 8) {
        key->kind = ZR_CLI_REPL_KEY_BACKSPACE;
        return ZR_TRUE;
    }
    if (byte == 27) {
        unsigned char next = 0;
        int nextStatus = repl_term_read_byte_timeout(&next, 40u);
        if (nextStatus <= 0) {
            key->kind = ZR_CLI_REPL_KEY_ESCAPE;
            return ZR_TRUE;
        }
        if (next == '[' || next == 'O') {
            unsigned char code = 0;
            if (repl_term_read_byte_timeout(&code, 40u) <= 0) {
                key->kind = ZR_CLI_REPL_KEY_ESCAPE;
                return ZR_TRUE;
            }
            if (code == 'A') {
                key->kind = ZR_CLI_REPL_KEY_UP;
            } else if (code == 'B') {
                key->kind = ZR_CLI_REPL_KEY_DOWN;
            } else if (code == 'C') {
                key->kind = ZR_CLI_REPL_KEY_RIGHT;
            } else if (code == 'D') {
                key->kind = ZR_CLI_REPL_KEY_LEFT;
            } else if (code == 'H') {
                key->kind = ZR_CLI_REPL_KEY_HOME;
            } else if (code == 'F') {
                key->kind = ZR_CLI_REPL_KEY_END;
            } else if (code == 'P') {
                key->kind = ZR_CLI_REPL_KEY_F1;
            } else if (code == 'Q') {
                key->kind = ZR_CLI_REPL_KEY_F2;
            } else if (code == 'R') {
                key->kind = ZR_CLI_REPL_KEY_F3;
            } else if (code == 'S') {
                key->kind = ZR_CLI_REPL_KEY_F4;
            } else if (code >= '0' && code <= '9') {
                unsigned char tail = 0;
                unsigned char extra = 0;
                (void)repl_term_read_byte_timeout(&tail, 40u);
                if (code == '1' && tail >= '0' && tail <= '9') {
                    (void)repl_term_read_byte_timeout(&extra, 40u);
                    if (tail == '1') {
                        key->kind = ZR_CLI_REPL_KEY_F1;
                    } else if (tail == '2') {
                        key->kind = ZR_CLI_REPL_KEY_F2;
                    } else if (tail == '3') {
                        key->kind = ZR_CLI_REPL_KEY_F3;
                    } else if (tail == '4') {
                        key->kind = ZR_CLI_REPL_KEY_F4;
                    } else {
                        key->kind = ZR_CLI_REPL_KEY_NONE;
                    }
                } else if (code == '1' || code == '7') {
                    key->kind = ZR_CLI_REPL_KEY_HOME;
                } else if (code == '4' || code == '8') {
                    key->kind = ZR_CLI_REPL_KEY_END;
                } else if (code == '3') {
                    key->kind = ZR_CLI_REPL_KEY_DELETE;
                } else if (code == '5') {
                    key->kind = ZR_CLI_REPL_KEY_PAGE_UP;
                } else if (code == '6') {
                    key->kind = ZR_CLI_REPL_KEY_PAGE_DOWN;
                } else {
                    key->kind = ZR_CLI_REPL_KEY_NONE;
                }
            } else {
                key->kind = ZR_CLI_REPL_KEY_NONE;
            }
            return ZR_TRUE;
        }
        key->kind = ZR_CLI_REPL_KEY_ESCAPE;
        return ZR_TRUE;
    }
    if (byte >= 1 && byte <= 26) {
        key->kind = ZR_CLI_REPL_KEY_CTRL;
        key->ctrl = (TZrChar)('a' + byte - 1);
        return ZR_TRUE;
    }
    if (byte < 32) {
        key->kind = ZR_CLI_REPL_KEY_NONE;
        return ZR_TRUE;
    }
    key->text[0] = (TZrChar)byte;
    key->text[1] = '\0';
    if ((byte & 0x80) != 0) {
        TZrSize need = ((byte & 0xE0) == 0xC0) ? 1u : ((byte & 0xF0) == 0xE0) ? 2u : 3u;
        TZrSize index;
        for (index = 0u; index < need; index++) {
            unsigned char cont = 0;
            if (repl_term_read_byte(&cont) <= 0) {
                break;
            }
            key->text[index + 1u] = (TZrChar)cont;
        }
        key->text[need + 1u] = '\0';
    }
    key->kind = ZR_CLI_REPL_KEY_CHAR;
    return ZR_TRUE;
}
#endif

TZrBool ZrCli_ReplTerm_ReadKey(SZrCliReplKey *key) {
    return ZrCli_ReplTerm_ReadKeyTimeout(key, 0xFFFFFFFFu);
}

TZrBool ZrCli_ReplTerm_ReadKeyTimeout(SZrCliReplKey *key, TZrUInt32 timeoutMs) {
    if (key == ZR_NULL) {
        return ZR_FALSE;
    }
    memset(key, 0, sizeof(*key));
#if defined(_WIN32)
    {
        HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        DWORD wait;
        if (timeoutMs != 0xFFFFFFFFu) {
            wait = WaitForSingleObject(input, timeoutMs);
            if (wait == WAIT_TIMEOUT) {
                key->kind = ZR_CLI_REPL_KEY_NONE;
                return ZR_FALSE;
            }
        }
        return repl_term_read_key_windows(key);
    }
#else
    {
        fd_set fds;
        struct timeval timeout;
        int ready;
        if (g_zr_cli_repl_term_winch) {
            g_zr_cli_repl_term_winch = 0;
            key->kind = ZR_CLI_REPL_KEY_RESIZE;
            return ZR_TRUE;
        }
        FD_ZERO(&fds);
        FD_SET(STDIN_FILENO, &fds);
        if (timeoutMs == 0xFFFFFFFFu) {
            ready = select(STDIN_FILENO + 1, &fds, ZR_NULL, ZR_NULL, ZR_NULL);
        } else {
            timeout.tv_sec = (time_t)(timeoutMs / 1000u);
            timeout.tv_usec = (suseconds_t)((timeoutMs % 1000u) * 1000u);
            ready = select(STDIN_FILENO + 1, &fds, ZR_NULL, ZR_NULL, &timeout);
        }
        if (ready == 0) {
            if (g_zr_cli_repl_term_winch) {
                g_zr_cli_repl_term_winch = 0;
                key->kind = ZR_CLI_REPL_KEY_RESIZE;
                return ZR_TRUE;
            }
            key->kind = ZR_CLI_REPL_KEY_NONE;
            return ZR_FALSE;
        }
        if (ready < 0) {
            key->kind = ZR_CLI_REPL_KEY_NONE;
            return ZR_FALSE;
        }
        return repl_term_read_key_unix(key);
    }
#endif
}

TZrBool ZrCli_ReplTerm_PollResize(TZrUInt32 *rows, TZrUInt32 *columns) {
    TZrUInt32 nextRows = 24u;
    TZrUInt32 nextColumns = 80u;
    TZrBool changed;

    (void)ZrCli_ReplTerm_GetSize(&nextRows, &nextColumns);
    changed = (TZrBool)(g_zr_cli_repl_term_rows != nextRows || g_zr_cli_repl_term_columns != nextColumns);
    g_zr_cli_repl_term_rows = nextRows;
    g_zr_cli_repl_term_columns = nextColumns;
    if (rows != ZR_NULL) {
        *rows = nextRows;
    }
    if (columns != ZR_NULL) {
        *columns = nextColumns;
    }
    return changed;
}

TZrBool ZrCli_ReplTerm_CaptureBegin(void) {
    if (g_zr_cli_repl_term_capturing) {
        return ZR_TRUE;
    }
    repl_term_register_atexit();
#if defined(_WIN32)
    {
        SECURITY_ATTRIBUTES attributes;
        memset(&attributes, 0, sizeof(attributes));
        attributes.nLength = sizeof(attributes);
        attributes.bInheritHandle = TRUE;
        g_zr_cli_repl_term_out = GetStdHandle(STD_OUTPUT_HANDLE);
        g_zr_cli_repl_term_err = GetStdHandle(STD_ERROR_HANDLE);
        g_zr_cli_repl_term_saved_out = _dup(_fileno(stdout));
        g_zr_cli_repl_term_saved_err = _dup(_fileno(stderr));
        if (g_zr_cli_repl_term_saved_out < 0 || g_zr_cli_repl_term_saved_err < 0 ||
            !CreatePipe(&g_zr_cli_repl_term_capture_read, &g_zr_cli_repl_term_capture_write, &attributes, 0)) {
            ZrCli_ReplTerm_CaptureEnd();
            return ZR_FALSE;
        }
        {
            g_zr_cli_repl_term_capture_write_fd =
                    _open_osfhandle((intptr_t)g_zr_cli_repl_term_capture_write, 0);
            if (g_zr_cli_repl_term_capture_write_fd < 0 ||
                _dup2(g_zr_cli_repl_term_capture_write_fd, _fileno(stdout)) != 0 ||
                _dup2(g_zr_cli_repl_term_capture_write_fd, _fileno(stderr)) != 0) {
                ZrCli_ReplTerm_CaptureEnd();
                return ZR_FALSE;
            }
        }
        SetStdHandle(STD_OUTPUT_HANDLE, g_zr_cli_repl_term_capture_write);
        SetStdHandle(STD_ERROR_HANDLE, g_zr_cli_repl_term_capture_write);
        setvbuf(stdout, ZR_NULL, _IONBF, 0);
        setvbuf(stderr, ZR_NULL, _IONBF, 0);
    }
#else
    {
        int pipes[2];
        g_zr_cli_repl_term_saved_out = dup(STDOUT_FILENO);
        g_zr_cli_repl_term_saved_err = dup(STDERR_FILENO);
        if (g_zr_cli_repl_term_saved_out < 0 || g_zr_cli_repl_term_saved_err < 0 || pipe(pipes) != 0) {
            ZrCli_ReplTerm_CaptureEnd();
            return ZR_FALSE;
        }
        g_zr_cli_repl_term_capture_read = pipes[0];
        if (dup2(pipes[1], STDOUT_FILENO) < 0 || dup2(pipes[1], STDERR_FILENO) < 0) {
            close(pipes[1]);
            ZrCli_ReplTerm_CaptureEnd();
            return ZR_FALSE;
        }
        close(pipes[1]);
        {
            int flags = fcntl(g_zr_cli_repl_term_capture_read, F_GETFL, 0);
            if (flags >= 0) {
                (void)fcntl(g_zr_cli_repl_term_capture_read, F_SETFL, flags | O_NONBLOCK);
            }
        }
        setvbuf(stdout, ZR_NULL, _IONBF, 0);
        setvbuf(stderr, ZR_NULL, _IONBF, 0);
    }
#endif
    g_zr_cli_repl_term_capturing = ZR_TRUE;
    return ZR_TRUE;
}

TZrSize ZrCli_ReplTerm_CaptureRead(TZrChar *buffer, TZrSize bufferSize) {
    if (!g_zr_cli_repl_term_capturing || buffer == ZR_NULL || bufferSize == 0u) {
        return 0u;
    }
#if defined(_WIN32)
    {
        DWORD available = 0;
        DWORD readCount = 0;
        if (g_zr_cli_repl_term_capture_read == INVALID_HANDLE_VALUE ||
            !PeekNamedPipe(g_zr_cli_repl_term_capture_read, ZR_NULL, 0, ZR_NULL, &available, ZR_NULL) ||
            available == 0) {
            return 0u;
        }
        if (available > bufferSize) {
            available = (DWORD)bufferSize;
        }
        if (!ReadFile(g_zr_cli_repl_term_capture_read, buffer, available, &readCount, ZR_NULL)) {
            return 0u;
        }
        return (TZrSize)readCount;
    }
#else
    {
        ssize_t nread;
        fd_set fds;
        struct timeval timeout;
        FD_ZERO(&fds);
        FD_SET(g_zr_cli_repl_term_capture_read, &fds);
        timeout.tv_sec = 0;
        timeout.tv_usec = 0;
        if (select(g_zr_cli_repl_term_capture_read + 1, &fds, ZR_NULL, ZR_NULL, &timeout) <= 0) {
            return 0u;
        }
        nread = read(g_zr_cli_repl_term_capture_read, buffer, bufferSize);
        return nread > 0 ? (TZrSize)nread : 0u;
    }
#endif
}

void ZrCli_ReplTerm_CaptureEnd(void) {
    if (!g_zr_cli_repl_term_capturing && g_zr_cli_repl_term_saved_out < 0 &&
        g_zr_cli_repl_term_saved_err < 0) {
        return;
    }
    fflush(stdout);
    fflush(stderr);
#if defined(_WIN32)
    if (g_zr_cli_repl_term_saved_out >= 0) {
        (void)_dup2(g_zr_cli_repl_term_saved_out, _fileno(stdout));
        _close(g_zr_cli_repl_term_saved_out);
        g_zr_cli_repl_term_saved_out = -1;
    }
    if (g_zr_cli_repl_term_saved_err >= 0) {
        (void)_dup2(g_zr_cli_repl_term_saved_err, _fileno(stderr));
        _close(g_zr_cli_repl_term_saved_err);
        g_zr_cli_repl_term_saved_err = -1;
    }
    if (g_zr_cli_repl_term_out != INVALID_HANDLE_VALUE) {
        SetStdHandle(STD_OUTPUT_HANDLE, g_zr_cli_repl_term_out);
    }
    if (g_zr_cli_repl_term_err != INVALID_HANDLE_VALUE) {
        SetStdHandle(STD_ERROR_HANDLE, g_zr_cli_repl_term_err);
    }
    if (g_zr_cli_repl_term_capture_write_fd >= 0) {
        _close(g_zr_cli_repl_term_capture_write_fd);
        g_zr_cli_repl_term_capture_write_fd = -1;
        g_zr_cli_repl_term_capture_write = INVALID_HANDLE_VALUE;
    } else if (g_zr_cli_repl_term_capture_write != INVALID_HANDLE_VALUE) {
        CloseHandle(g_zr_cli_repl_term_capture_write);
        g_zr_cli_repl_term_capture_write = INVALID_HANDLE_VALUE;
    }
    if (g_zr_cli_repl_term_capture_read != INVALID_HANDLE_VALUE) {
        CloseHandle(g_zr_cli_repl_term_capture_read);
        g_zr_cli_repl_term_capture_read = INVALID_HANDLE_VALUE;
    }
#else
    if (g_zr_cli_repl_term_saved_out >= 0) {
        dup2(g_zr_cli_repl_term_saved_out, STDOUT_FILENO);
        close(g_zr_cli_repl_term_saved_out);
        g_zr_cli_repl_term_saved_out = -1;
    }
    if (g_zr_cli_repl_term_saved_err >= 0) {
        dup2(g_zr_cli_repl_term_saved_err, STDERR_FILENO);
        close(g_zr_cli_repl_term_saved_err);
        g_zr_cli_repl_term_saved_err = -1;
    }
    if (g_zr_cli_repl_term_capture_read >= 0) {
        close(g_zr_cli_repl_term_capture_read);
        g_zr_cli_repl_term_capture_read = -1;
    }
#endif
    g_zr_cli_repl_term_capturing = ZR_FALSE;
}
