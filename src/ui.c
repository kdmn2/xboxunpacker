#include "ui.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

enum key {
    KEY_NONE = 0,
    KEY_UP,
    KEY_DOWN,
    KEY_HOME,
    KEY_END,
    KEY_PGUP,
    KEY_PGDN,
    KEY_SPACE,
    KEY_ALL,
    KEY_NONE_SEL,
    KEY_ENTER,
    KEY_CANCEL,
    KEY_INTERRUPT
};

typedef struct {
    int in_fd;
    int out_fd;
    bool own_in;
    bool own_out;
    bool raw;
    struct termios saved;
    bool alt_screen;
} Ui;

static int write_text(int fd, const char *text)
{
    size_t len = strlen(text);
    size_t done = 0;

    while (done < len) {
        ssize_t n = write(fd, text + done, len - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        done += (size_t)n;
    }
    return 0;
}

static void ui_restore(Ui *ui)
{
    if (ui->alt_screen) {
        (void)write_text(ui->out_fd, "\x1b[?25h\x1b[?1049l");
        ui->alt_screen = false;
    }
    if (ui->raw) {
        (void)tcsetattr(ui->in_fd, TCSAFLUSH, &ui->saved);
        ui->raw = false;
    }
}

static void ui_close(Ui *ui)
{
    ui_restore(ui);
    if (ui->own_in && ui->in_fd >= 0)
        (void)close(ui->in_fd);
    if (ui->own_out && ui->out_fd >= 0 && ui->out_fd != ui->in_fd)
        (void)close(ui->out_fd);
    memset(ui, 0, sizeof(*ui));
    ui->in_fd = -1;
    ui->out_fd = -1;
}

static int ui_open(Ui *ui)
{
    int tty;

    memset(ui, 0, sizeof(*ui));
    ui->in_fd = -1;
    ui->out_fd = -1;
    tty = open("/dev/tty", O_RDWR | O_CLOEXEC);
    if (tty >= 0) {
        ui->in_fd = tty;
        ui->out_fd = tty;
        ui->own_in = true;
        return 0;
    }
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
        return -1;
    ui->in_fd = STDIN_FILENO;
    ui->out_fd = STDOUT_FILENO;
    return 0;
}

static int ui_raw(Ui *ui)
{
    struct termios raw;
    const char *term = getenv("TERM");

    if (term != NULL && strcmp(term, "dumb") == 0)
        return -1;
    if (tcgetattr(ui->in_fd, &ui->saved) != 0)
        return -1;
    raw = ui->saved;
    raw.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR |
                     ICRNL | IXON);
    raw.c_oflag &= ~OPOST;
    raw.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    raw.c_cflag &= ~(CSIZE | PARENB);
    raw.c_cflag |= CS8;
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(ui->in_fd, TCSAFLUSH, &raw) != 0)
        return -1;
    ui->raw = true;
    if (write_text(ui->out_fd, "\x1b[?1049h\x1b[?25l") == 0)
        ui->alt_screen = true;
    return 0;
}

static int read_byte(Ui *ui, unsigned char *out)
{
    for (;;) {
        struct pollfd pfd;
        int ready;
        ssize_t n;

        /*
         * Poll rather than block in read().  A signal can arrive after the
         * last g_interrupted check but before read() starts; polling bounds
         * that race so SIGINT/SIGTERM always restore the terminal promptly.
         */
        if (g_interrupted)
            return -2;
        pfd.fd = ui->in_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        ready = poll(&pfd, 1, 100);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (ready == 0)
            continue;
        n = read(ui->in_fd, out, 1);
        if (n == 1)
            return 0;
        if (n == 0)
            return -1;
        if (errno == EINTR) {
            if (g_interrupted)
                return -2;
            continue;
        }
        return -1;
    }
}

static int key_from_escape(Ui *ui)
{
    struct pollfd pfd;
    unsigned char c;

    pfd.fd = ui->in_fd;
    pfd.events = POLLIN;
    if (poll(&pfd, 1, 30) <= 0)
        return KEY_CANCEL;
    if (read_byte(ui, &c) != 0)
        return KEY_NONE;
    if (c == '[' || c == 'O') {
        if (read_byte(ui, &c) != 0)
            return KEY_NONE;
        switch (c) {
        case 'A':
            return KEY_UP;
        case 'B':
            return KEY_DOWN;
        case 'H':
            return KEY_HOME;
        case 'F':
            return KEY_END;
        case '1':
        case '7':
            (void)read_byte(ui, &c);
            return KEY_HOME;
        case '4':
        case '8':
            (void)read_byte(ui, &c);
            return KEY_END;
        case '5':
            (void)read_byte(ui, &c);
            return KEY_PGUP;
        case '6':
            (void)read_byte(ui, &c);
            return KEY_PGDN;
        default:
            return KEY_NONE;
        }
    }
    return KEY_NONE;
}

static int read_key(Ui *ui)
{
    unsigned char c;

    for (;;) {
        int rc = read_byte(ui, &c);

        if (rc == -2 || g_interrupted)
            return KEY_INTERRUPT;
        if (rc != 0)
            return KEY_CANCEL;
        switch (c) {
        case 3:
        case 26:
            return KEY_CANCEL;
        case '\r':
        case '\n':
            return KEY_ENTER;
        case ' ':
            return KEY_SPACE;
        case 'j':
        case 'J':
            return KEY_DOWN;
        case 'k':
        case 'K':
            return KEY_UP;
        case 'a':
        case 'A':
            return KEY_ALL;
        case 'n':
        case 'N':
            return KEY_NONE_SEL;
        case 'q':
        case 'Q':
            return KEY_CANCEL;
        case 27:
            return key_from_escape(ui);
        default:
            break;
        }
    }
}

static void get_size(Ui *ui, int *rows, int *cols)
{
    struct winsize ws;

    *rows = 24;
    *cols = 80;
    if (ioctl(ui->out_fd, TIOCGWINSZ, &ws) == 0) {
        if (ws.ws_row > 0)
            *rows = ws.ws_row;
        if (ws.ws_col > 0)
            *cols = ws.ws_col;
    }
}

static void render(Ui *ui, const CandidateList *list, const bool *selected,
                   size_t cursor, size_t top, const char *status)
{
    int rows;
    int cols;
    size_t visible;
    size_t i;
    size_t last;
    unsigned int count = 0;
    char line[1024];
    char sizebuf[32];

    get_size(ui, &rows, &cols);
    if (rows < 6)
        rows = 6;
    if (cols < 20)
        cols = 20;
    visible = (size_t)(rows - 4);
    if (top > cursor)
        top = cursor;
    if (cursor >= top + visible)
        top = cursor - visible + 1;
    if (top + visible > list->count)
        top = list->count > visible ? list->count - visible : 0;
    last = top + visible;
    if (last > list->count)
        last = list->count;
    for (i = 0; i < list->count; i++) {
        if (selected[i])
            count++;
    }

    (void)write_text(ui->out_fd, "\x1b[H\x1b[2J");
    (void)snprintf(line, sizeof(line),
                   "xboxunpacker - select games to extract   (%u of %zu "
                   "selected)\r\n",
                   count, list->count);
    (void)write_text(ui->out_fd, line);
    (void)write_text(ui->out_fd, "\r\n");

    for (i = top; i < last; i++) {
        const char *path = list->items[i].path;
        const char *prefix = i == cursor ? "> " : "  ";
        const char *mark = selected[i] ? "[x] " : "[ ] ";
        size_t prefix_len;
        size_t max_name;
        char truncated[1024];

        (void)format_size(list->items[i].size, sizebuf, sizeof(sizebuf));
        prefix_len = strlen(prefix) + strlen(mark) + strlen(sizebuf) + 4;
        max_name = (size_t)cols > prefix_len + 2 ? (size_t)cols - prefix_len : 8;
        /* A terminal can report a very large width; keep the stack copy safe. */
        if (max_name > sizeof(truncated) - 1)
            max_name = sizeof(truncated) - 1;
        if (strlen(path) > max_name) {
            memcpy(truncated, path, max_name);
            truncated[max_name] = '\0';
        } else {
            (void)snprintf(truncated, sizeof(truncated), "%s", path);
        }
        (void)snprintf(line, sizeof(line), "%.900s%.20s%.900s (%s)", prefix,
                       mark, truncated, sizebuf);
        if (i == cursor)
            (void)write_text(ui->out_fd, "\x1b[7m");
        (void)write_text(ui->out_fd, line);
        if (i == cursor)
            (void)write_text(ui->out_fd, "\x1b[0m");
        (void)write_text(ui->out_fd, "\r\n");
    }
    for (i = last; i < top + visible; i++)
        (void)write_text(ui->out_fd, "\r\n");

    (void)write_text(ui->out_fd, "\r\n");
    if (status != NULL && status[0] != '\0') {
        (void)write_text(ui->out_fd, status);
        (void)write_text(ui->out_fd, "\r\n");
    } else {
        (void)write_text(ui->out_fd, "\r\n");
    }
    (void)write_text(ui->out_fd,
                     "Space toggle  a all  n none  j/k or arrows move  "
                     "Enter extract  q cancel");
    (void)write_text(ui->out_fd, "\r\n");
}

static int interactive_select(const CandidateList *list, bool **selected_out,
                              XErr *err)
{
    Ui ui;
    bool *selected;
    size_t cursor = 0;
    size_t top = 0;
    int result = 1;
    char status[128];

    (void)err;
    if (ui_open(&ui) != 0 || ui_raw(&ui) != 0) {
        ui_close(&ui);
        return -2; /* caller falls back */
    }
    selected = xcalloc(list->count, sizeof(selected[0]));
    status[0] = '\0';

    for (;;) {
        int key;

        render(&ui, list, selected, cursor, top, status);
        key = read_key(&ui);
        switch (key) {
        case KEY_UP:
            if (cursor > 0)
                cursor--;
            status[0] = '\0';
            break;
        case KEY_DOWN:
            if (cursor + 1 < list->count)
                cursor++;
            status[0] = '\0';
            break;
        case KEY_HOME:
            cursor = 0;
            break;
        case KEY_END:
            if (list->count > 0)
                cursor = list->count - 1;
            break;
        case KEY_PGUP: {
            int rows;
            int cols;
            get_size(&ui, &rows, &cols);
            if (rows > 4 && cursor > (size_t)(rows - 4))
                cursor -= (size_t)(rows - 4);
            else
                cursor = 0;
            break;
        }
        case KEY_PGDN: {
            int rows;
            int cols;
            get_size(&ui, &rows, &cols);
            if (rows > 4 && cursor + (size_t)(rows - 4) < list->count)
                cursor += (size_t)(rows - 4);
            else
                cursor = list->count > 0 ? list->count - 1 : 0;
            break;
        }
        case KEY_SPACE:
            selected[cursor] = !selected[cursor];
            if (cursor + 1 < list->count)
                cursor++;
            status[0] = '\0';
            break;
        case KEY_ALL: {
            size_t i;
            for (i = 0; i < list->count; i++)
                selected[i] = true;
            status[0] = '\0';
            break;
        }
        case KEY_NONE_SEL: {
            size_t i;
            for (i = 0; i < list->count; i++)
                selected[i] = false;
            status[0] = '\0';
            break;
        }
        case KEY_ENTER: {
            size_t i;
            bool any = false;
            for (i = 0; i < list->count; i++) {
                if (selected[i])
                    any = true;
            }
            if (!any) {
                (void)snprintf(status, sizeof(status),
                               "Select at least one item before extracting.");
                break;
            }
            result = 0;
            goto done;
        }
        case KEY_CANCEL:
        case KEY_INTERRUPT:
            result = 1;
            goto done;
        default:
            break;
        }
        if (g_interrupted) {
            result = 1;
            goto done;
        }
    }

done:
    ui_restore(&ui);
    ui_close(&ui);
    if (result == 0) {
        *selected_out = selected;
    } else {
        free(selected);
    }
    return result;
}

static bool parse_selection(const char *line, const CandidateList *list,
                            bool *selected)
{
    char buf[1024];
    char *token;
    char *save = NULL;

    if (strlen(line) >= sizeof(buf))
        return false;
    (void)snprintf(buf, sizeof(buf), "%s", line);
    token = strtok_r(buf, ",", &save);
    if (token == NULL)
        return false;
    if (str_ieq(token, "all")) {
        size_t i;
        for (i = 0; i < list->count; i++)
            selected[i] = true;
        return true;
    }
    if (str_ieq(token, "none"))
        return true;
    while (token != NULL) {
        char *dash;
        long a;
        long b;
        long i;

        while (*token == ' ' || *token == '\t')
            token++;
        dash = strchr(token, '-');
        if (dash != NULL) {
            *dash = '\0';
            a = strtol(token, NULL, 10);
            b = strtol(dash + 1, NULL, 10);
        } else {
            a = strtol(token, NULL, 10);
            b = a;
        }
        if (a < 1 || b < a || (size_t)b > list->count)
            return false;
        for (i = a; i <= b; i++)
            selected[i - 1] = true;
        token = strtok_r(NULL, ",", &save);
    }
    return true;
}

static int fallback_select(const CandidateList *list, bool **selected_out,
                           XErr *err)
{
    bool *selected = xcalloc(list->count, sizeof(selected[0]));
    char line[1024];
    size_t i;

    for (i = 0; i < list->count; i++) {
        char sizebuf[32];
        (void)format_size(list->items[i].size, sizebuf, sizeof(sizebuf));
        printf("  %zu) [%s] %s\n", i + 1, sizebuf, list->items[i].path);
    }
    printf("Select entries (for example 1,3-5 or all/none; empty cancels): ");
    fflush(stdout);
    if (fgets(line, sizeof(line), stdin) == NULL) {
        free(selected);
        return 1;
    }
    line[strcspn(line, "\r\n")] = '\0';
    if (line[0] == '\0') {
        free(selected);
        return 1;
    }
    if (!parse_selection(line, list, selected)) {
        xerr_set(err, "invalid selection: %s", line);
        free(selected);
        return -1;
    }
    {
        size_t any = 0;

        for (i = 0; i < list->count; i++) {
            if (selected[i])
                any++;
        }
        if (any == 0) {
            free(selected);
            return 1;
        }
    }
    *selected_out = selected;
    return 0;
}

int ui_select(const CandidateList *list, bool **selected_out, XErr *err)
{
    int rc;

    *selected_out = NULL;
    if (list->count == 0)
        return 1;
    rc = interactive_select(list, selected_out, err);
    if (rc == -2)
        rc = fallback_select(list, selected_out, err);
    return rc;
}