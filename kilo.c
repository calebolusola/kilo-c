#define _DEFAULT_SOURCE
#define _BSD_SOURCE
#define _GNU_SOURCE

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

/* DEFINES */
#define CTRL_KEY(k) ((k) & 0x1f)

#define KILO_VERSION "0.0.1"

enum editorKey {
  ARROW_LEFT = 1000,
  ARROW_RIGHT,
  ARROW_UP,
  ARROW_DOWN,
  DEL_KEY,
  HOME_KEY,
  END_KEY,
  PAGE_UP,
  PAGE_DOWN,
};

/* DATA */

// `erow` (editor row) represents one line in the file we read
typedef struct erow {
  size_t size; // size of the row
  char *chars; // pointer to the character buffer that contains the row's text
} erow;

struct editorConfig {
  // Cursor coordinates.
  int cx, cy; // x and y positon of the cursor

  // Viewport offsets
  int rowoff; // Row offset, i.e., curr. document row at the top of the screen.
  int coloff; // Column offset

  // No. of visible terminal rows & columns.
  int screenrows;
  int screencols;

  int numrows; // number of valid editor rows currently stored
  erow *rows;  // pointer to the dynamically allocated array of editor rows

  struct termios orig_termios;
};

static struct editorConfig E;

/* TERMINAL */
static void die(const char *s) {
  // Clear the screen on program exit.
  write(STDOUT_FILENO, "\x1b[2J", 4);
  write(STDOUT_FILENO, "\x1b[H", 3);

  perror(s);
  exit(1);
}

static void disableRawMode(void) {
  // Reset the terminal config to original.
  // TCSAFLUSH waits for queued terminal output to finish transmitting. then
  // discards unread input.
  if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &E.orig_termios) == -1)
    die("tcsetattr");
}

static void enableRawMode(void) {
  // get the current terminal attributes
  if (tcgetattr(STDIN_FILENO, &E.orig_termios) == -1)
    die("tcgetattr");

  // restore original settings when the program exits normally
  atexit(disableRawMode);

  struct termios raw = E.orig_termios;
  // turn off misc. flags in accordance with `raw mode` conventions
  raw.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
  raw.c_oflag &= ~(OPOST);
  raw.c_cflag |= (CS8);
  // turn off canonical mode, terminal echo, and disable ctrl-c and ctrl-z
  raw.c_lflag &= ~(ECHO | ICANON | ISIG);

  raw.c_cc[VMIN] = 0; // minimum number of bytes required for read() to return
                      // (return as soon as there's VMIN byes of input to read)
  raw.c_cc[VTIME] =
      1; // max amount of time to wait before read() returns (set to 100ms)

  // set the updated terminal attributes.
  if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == -1)
    die("tcsetattr");
}

static int editorReadKey(void) {
  // Wait for one keypress and return it
  int nread;
  char c = '\0';
  // Keep retrying until it receives a byte
  while ((nread = read(STDIN_FILENO, &c, 1)) != 1) {
    if (nread == -1 && errno != EAGAIN)
      die("read");
  }

  if (c == '\x1b') {
    char seq[3];

    if (read(STDIN_FILENO, &seq[0], 1) != 1)
      return '\x1b';
    if (read(STDIN_FILENO, &seq[1], 1) != 1)
      return '\x1b';

    if (seq[0] == '[') {
      if (seq[1] >= '0' && seq[1] <= '9') {
        if (read(STDIN_FILENO, &seq[2], 1) != 1)
          return '\x1b';
        // The Home key could be sent as <esc>[1~, <esc>[7~, <esc>[H
        if (seq[2] == '~') {
          switch (seq[1]) {
          case '1':
            return HOME_KEY;
          case '3':
            return DEL_KEY;
          case '4':
            return END_KEY;
          case '5':
            return PAGE_UP;
          case '6':
            return PAGE_DOWN;
          case '7':
            return HOME_KEY;
          case '8':
            return END_KEY;
          default:;
          };
        }
      } else {
        switch (seq[1]) {
        case 'A':
          return ARROW_UP;
        case 'B':
          return ARROW_DOWN;
        case 'C':
          return ARROW_RIGHT;
        case 'D':
          return ARROW_LEFT;
        case 'H':
          return HOME_KEY;
        case 'F':
          return END_KEY;
        default:;
        }
      }
    } else if (seq[0] == 'O') {
      switch (seq[1]) {
      case 'H':
        return HOME_KEY;
      case 'F':
        return END_KEY;
      default:;
      }
    }
    return '\x1b';
  }
  return c;
}

static int getCursorPosition(int *rows, int *cols) {
  char buf[32];
  unsigned int i = 0;

  // The CSI 6n requests a device status report containing the cursor position.
  // Giving it argument-6 queries for the current cursor position.
  if (write(STDOUT_FILENO, "\x1b[6n", 4) != 4)
    return -1;

  // Read the terminal's response until we encounter 'R', which terminates the
  // cursor position report. Then parse out the row & column values
  while (i < sizeof(buf) - 1) {
    if (read(STDIN_FILENO, &buf[i], 1) != 1)
      break;
    if (buf[i] == 'R')
      break;
    i++;
  }
  buf[i] = '\0';

  if (buf[0] != '\x1b' || buf[1] != '[')
    return -1;
  if (sscanf(&buf[2], "%d;%d", rows, cols) != 2)
    return -1;

  return 0;
}

static int getWindowSize(int *rows, int *cols) {
  struct winsize ws;

  // An ioctl call with a TIOCGWINSZ request places the rows & cols sizes into
  // the winsize struct
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == -1 || ws.ws_col == 0 ||
      ws.ws_row == 0) {
    // Fallback for terminals that don't have ioctl. We send the B command
    // (moves cursor down) and C command (moves cursor right), with large
    // arguments (999), to get the cursor to the bottom right of the screen,
    // then we query the cursor position and parse out the row & col values.
    if (write(STDOUT_FILENO, "\x1b[999C\x1b[999B", 12) != 12)
      return -1;
    return getCursorPosition(rows, cols);
  }
  *cols = ws.ws_col;
  *rows = ws.ws_row;
  return 0;
}

/* ROW OPERATIONS */
static void editorAppendRow(const char *s, const size_t len) {
  // Resize the row array to accommodate one additional erow structure
  erow *newRows = realloc(E.rows, sizeof(erow) * (E.numrows + 1));

  if (newRows == NULL) // realloc can fail
    die("realloc");

  E.rows = newRows;

  // Set `at` to the index of the new erow structure we want to initialize
  const int at = E.numrows;

  // Copy data about the line we read into the editor state object.
  E.rows[at].size = len;
  // allocate memory for the actual characters including '\0' terminator
  E.rows[at].chars = malloc(len + 1);
  if (E.rows[at].chars == NULL)
    die("malloc");
  // copy the characters we read to the buffer we created
  memcpy(E.rows[at].chars, s, len);
  E.rows[at].chars[len] = '\0'; // character terminator

  E.numrows++;
}

/* APPEND BUFFER  */
struct abuf {
  char *b;
  size_t len;
};

#define ABUF_INIT {NULL, 0}

static void abAppend(struct abuf *ab, const char *s, const size_t len) {
  if (len > SIZE_MAX - ab->len)
    die("buffer size overflow");

  // ask realloc for a memory block of size (original string + s)
  char *newb = realloc(ab->b, ab->len + len);

  // realloc returns NULL on allocation failure
  if (newb == NULL)
    die("realloc");

  memcpy(&newb[ab->len], s, len);
  ab->b = newb;
  ab->len += len;
}

static void abFree(const struct abuf *ab) { free(ab->b); }

static void writeAll(const int fd, const char *buf, const size_t len) {
  // Handle partial write edge case
  size_t written = 0;

  while (written < len) {
    const ssize_t n = write(fd, buf + written, len - written);

    if (n == -1) {
      if (errno == EINTR)
        continue;

      die("write");
    }

    if (n == 0)
      die("write");

    written += (size_t)n;
  }
}

/* FILE I/O */
static void editorOpen(const char *filename) {
  FILE *fp = fopen(filename, "r");
  if (!fp)
    die("fopen");

  char *line = NULL;
  size_t linecap = 0; // line capacity
  // getline automatically resizes the `line` buffer to contain the line we read
  ssize_t linelen;

  while ((linelen = getline(&line, &linecap, fp)) != -1) {
    // Strip newline and carriage return from the end of the line before copying
    while (linelen > 0 &&
           (line[linelen - 1] == '\n' || line[linelen - 1] == '\r'))
      linelen--;
    // append a row to the editor for every line we read from the file
    editorAppendRow(line, linelen);
  }

  free(line);
  fclose(fp);
}

/* INPUT */
static void editorMoveCursor(const int key) {
  switch (key) {
  case ARROW_LEFT:
    if (E.cx != 0) {
      E.cx--;
    }
    break;
  case ARROW_RIGHT:
    if (E.cx != E.screencols - 1) {
      E.cx++;
    }
    break;
  case ARROW_UP:
    if (E.cy != 0) {
      E.cy--;
    }
    break;
  case ARROW_DOWN:
    if (E.cy < E.numrows) {
      // allow the cursor to advance past the bottom of the screen
      E.cy++;
    }
    break;
  default:;
  }
}

static void editorProcessKeypress(void) {
  const int c = editorReadKey();

  switch (c) {
  case CTRL_KEY('q'):
    write(STDOUT_FILENO, "\x1b[2J", 4);
    write(STDOUT_FILENO, "\x1b[H", 3);
    exit(0);

  case HOME_KEY:
    E.cx = 0;
    break;
  case END_KEY:
    E.cx = E.screencols - 1;
    break;
  // TODO: handle PG_DOWN properly for docs longer than terminal screen
  case PAGE_UP:
  case PAGE_DOWN: {
    int times = E.screenrows;
    while (times--) {
      editorMoveCursor(c == PAGE_UP ? ARROW_UP : ARROW_DOWN);
    }
  } break;

  case ARROW_DOWN:
  case ARROW_UP:
  case ARROW_LEFT:
  case ARROW_RIGHT:
    editorMoveCursor(c);
    break;
  default:;
  }
}

/* OUTPUT */
static void editorDrawRows(struct abuf *ab) {
  for (int y = 0; y < E.screenrows; y++) {
    const int filerow = y + E.rowoff;
    if (filerow >= E.numrows) {
      // Draw a welcome prompt on the screen if no file is open
      if (E.numrows == 0 && y == E.screenrows / 3) {
        char welcome[80];
        int welcomelen = snprintf(welcome, sizeof(welcome),
                                  "Kilo editor -- version %s", KILO_VERSION);
        if (welcomelen > E.screencols)
          welcomelen = E.screencols;

        // Center the prompt on the screen
        int padding = (E.screencols - welcomelen) / 2;
        if (padding > 0) {
          // Draw tilde on the left of each line
          abAppend(ab, "~", 1);
          padding--;
        }
        while (padding-- > 0)
          abAppend(ab, " ", 1);

        abAppend(ab, welcome, welcomelen);
      } else {
        abAppend(ab, "~", 1);
      }
    } else {
      size_t len = E.rows[filerow].size - E.coloff;
      if (len < 0)
        len = 0;
      // Viewport boundary handling
      if (len > (size_t)E.screencols)
        len = (size_t)E.screencols;
      abAppend(ab, &E.rows[filerow].chars[E.coloff], len);
    }

    // Clear each line as we redraw it using the K command (erase inline)
    abAppend(ab, "\x1b[K", 3);

    if (y < E.screenrows - 1) {
      abAppend(ab, "\r\n", 2);
    }
  };
}

static void editorScroll(void) {
  if (E.cy < E.rowoff) {
    // Check if the cursor is above the visible window. If so, scroll up to
    // where the cursor is
    E.rowoff = E.cy;
  }
  // Check if the cursor has moved past the bottom of the visible window
  if (E.cy >= E.rowoff + E.screenrows) {
    E.rowoff = E.cy - E.screenrows + 1;
  }
  // Handle horizontal scrolling
  if (E.cx < E.coloff) {
    E.coloff = E.cx;
  }
  if (E.cx >= E.coloff + E.screencols) {
    E.coloff = E.cx - E.screencols + 1;
  }
}

static void editorRefreshScreen(void) {
  editorScroll();

  struct abuf ab = ABUF_INIT;
  // The escape character (\x1b[), and erase in display command with clear

  // h & l (set and reset) commands with ?25 argument to show/hide cursor.
  // Prevents cursor flickering l command to hide cursor
  abAppend(&ab, "\x1b[?25l", 6);

  // The escape character (\x1b[) and reposition cursor command (H).
  abAppend(&ab, "\x1b[H", 3);

  editorDrawRows(&ab);

  char buf[32];
  //  Move the cursor to position %d;%dH. The terminal uses 1-based indexing
  snprintf(buf, sizeof(buf), "\x1b[%d;%dH", (E.cy - E.rowoff) + 1, E.cx + 1);
  abAppend(&ab, buf, strlen(buf));

  // h command to show cursor after the draw is completed (prevents flickering)
  abAppend(&ab, "\x1b[?25h", 6);

  // Write the AppendBuffer output to stdout all at once rather than doing lots
  // of small writes.
  writeAll(STDOUT_FILENO, ab.b, ab.len);
  abFree(&ab);
}

/* INIT */
static void initEditor(void) {
  E.cx = 0;
  E.cy = 0;
  E.rowoff = 0;
  E.coloff = 0;
  E.numrows = 0;
  E.rows = NULL;

  if (getWindowSize(&E.screenrows, &E.screencols) == -1)
    die("getWindowSize");
}

int main(const int argc, char *argv[]) {
  enableRawMode();
  initEditor();

  // If a file was passed, open the file in the editor, else open a blank editor
  if (argc >= 2) {
    editorOpen(argv[1]);
  }

  while (1) {
    editorRefreshScreen();
    editorProcessKeypress();
  }
}
