#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#define CTRL_KEY(k) ((k) & 0x1f)

/* DATA */
struct editorConfig {
  int screenrows;
  int screencols;
  struct termios orig_termios;
};

struct editorConfig E;

/* TERMINAL */
void die(const char *s) {
  // Clear the screen on program exit.
  write(STDOUT_FILENO, "\x1b[2J", 4);
  write(STDOUT_FILENO, "\x1b[H", 3);

  perror(s);
  exit(1);
}

void disableRawMode(void) {
  // Reset the terminal config to original.
  // TCSAFLUSH wairs for queued terminal output to finish transmitting. then
  // discards unread input.
  if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &E.orig_termios) == -1)
    die("tcsetattr");
}

void enableRawMode(void) {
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

  raw.c_cc[VMIN] = 0; // min bytes of input needed before read() can return to 0
                      // (return as soon as there's any input to read)
  raw.c_cc[VTIME] =
      1; // max amount of time to wait before read() returns (set to 100ms)

  // set the updated terminal attributes.
  if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == -1)
    die("tcsetattr");
}

char editorReadKey(void) {
  // Wait for one keypress and return it
  int nread;
  char c = '\0';
  while ((nread = read(STDIN_FILENO, &c, 1)) != 1) {
    if (nread == -1 && errno != EAGAIN)
      die("read");
  }
  return c;
}

// TODO: BETTER COMMENTS
int getCursorPosition(int *rows, int *cols) {
  char buf[32];
  unsigned int i = 0;

  // The n command gives us device status report. Giving it argument-6 queries
  // for the current cursor position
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

int getWindowSize(int *rows, int *cols) {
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
  } else {
    *cols = ws.ws_col;
    *rows = ws.ws_row;
    return 0;
  }
}

/* INPUT */
void editorProcessKeypress(void) {
  char c = editorReadKey();

  switch (c) {
  case CTRL_KEY('q'):
    write(STDOUT_FILENO, "\x1b[2J", 4);
    write(STDOUT_FILENO, "\x1b[H", 3);
    exit(0);
    break;
  }
}

/* OUTPUT */
void editorDrawRows(void) {
  int y;
  for (y = 0; y < E.screenrows; y++) {
    write(STDOUT_FILENO, "~\r\n", 3);
  };
}

void editorRefreshScreen(void) {
  // The escape character (\x1b[), and erase in display command with clear
  // entire screen argument (2J).
  write(STDOUT_FILENO, "\x1b[2J", 4);
  // The escape character (\x1b[) and reposition cursor command (H).
  write(STDOUT_FILENO, "\x1b[H", 3);

  editorDrawRows();

  write(STDOUT_FILENO, "\x1b[H", 3);
}

/* INIT */
void initEditor(void) {
  if (getWindowSize(&E.screenrows, &E.screencols) == -1)
    die("getWindowSize");
}

int main(void) {
  enableRawMode();
  initEditor();

  while (1) {
    editorRefreshScreen();
    editorProcessKeypress();
  }

  return 0;
}
