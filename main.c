
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <stdbool.h>
#include <sys/ioctl.h>

#define ANSI_ALT_SCREEN_ON  "\x1b[?1049h"
#define ANSI_ALT_SCREEN_OFF "\x1b[?1049l"
#define ANSI_CLEAR_SCREEN   "\x1b[2J"
#define ANSI_CURSOR_HIDE    "\x1b[?25l"
#define ANSI_CURSOR_SHOW    "\x1b[?25h"
#define ANSI_RESET          "\x1b[0m"

struct termios orig_termios;

enum Key {
	KEY_NONE = 0,
	KEY_ARROW_UP = 1000,
	KEY_ARROW_DOWN,
	KEY_ARROW_LEFT,
	KEY_ARROW_RIGHT,
	KEY_ENTER = 13,
	KEY_ESC = 27
};

typedef enum {
	MODE_COMMIT_LIST,
	MODE_DIFF_VIEW,
	MODE_SEARCH,
} Mode;

typedef struct {
	int row;
	int col;
	int term_rows;
	int term_cols;
	bool running;
	Mode mode;
} Config ;

void update_window_size(Config* config) {
	struct winsize ws;
	if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) {
		config->term_rows = ws.ws_row;
		config->term_cols = ws.ws_col;
	} else {
		config->term_rows = 24;
		config->term_cols = 80;
	}
}

void cleanup() {
	tcsetattr(STDIN_FILENO, TCSANOW, &orig_termios);
	write(STDOUT_FILENO, ANSI_CURSOR_SHOW, strlen(ANSI_CURSOR_SHOW));
	write(STDOUT_FILENO, ANSI_ALT_SCREEN_OFF, strlen(ANSI_ALT_SCREEN_OFF));
}

void clean_screen() {
	write(STDOUT_FILENO, ANSI_CLEAR_SCREEN, strlen(ANSI_CLEAR_SCREEN));
}

int read_key() {
	char c = 0;
	if (read(STDIN_FILENO, &c, 1) <= 0) {
		return KEY_NONE;
	}

	if (c == '\x1b') {
		char seq[2];

		if (read(STDIN_FILENO, &seq[0], 1) <= 0) {
			return KEY_ESC;
		}

		if (seq[0] == '[') {
			if (read(STDIN_FILENO, &seq[1], 1) <= 0) {
				return KEY_ESC;
			}

			if (seq[1] == 'A') {
				return KEY_ARROW_UP;
			} else if (seq[1] == 'B') {
				return KEY_ARROW_DOWN;
			} else if (seq[1] == 'C') {
				return KEY_ARROW_RIGHT;
			} else if (seq[1] == 'D') {
				return KEY_ARROW_LEFT;
			}
		}
	}

	return c;
}

void handle_input(Config* config, int key) {
	switch (key) {
		case KEY_ARROW_UP:
			if (config->row > 1) {
				config->row--;
			}
			break;
		case KEY_ARROW_DOWN:
			if (config->row < config->term_rows) {
				config->row++;
			}
			break;
		case KEY_ARROW_RIGHT:
			if (config->col < config->term_cols) {
				config->col++;
			}
			break;
		case KEY_ARROW_LEFT:
			if (config->col > 1) {
				config->col--;
			}
			break;
		case 'q':
			config->running = false;
			break;
	}
}

void draw(Config* config) {
	char buffer[32];
	snprintf(buffer, sizeof(buffer), "\x1b[%d;%dH@", config->row, config->col);
	write(STDOUT_FILENO, buffer, strlen(buffer));
}

int main(int argc, char* argv[]) {
	if (tcgetattr(STDIN_FILENO, &orig_termios) == -1) {
        perror("tcgetattr");
        return 1;
    }
    atexit(cleanup);

    struct termios raw = orig_termios;
    raw.c_lflag &= ~(ECHO | ICANON);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 1;

	if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) {
        perror("tcsetattr");
        return 1;
    }

	write(STDOUT_FILENO, ANSI_ALT_SCREEN_ON, strlen(ANSI_ALT_SCREEN_ON));
	write(STDOUT_FILENO, ANSI_CURSOR_HIDE, strlen(ANSI_CURSOR_HIDE));

    Config config = { .row = 1, .col = 1, .running = true, .mode = MODE_COMMIT_LIST };
    update_window_size(&config);

	while (config.running) {
		clean_screen();
		draw(&config);
		int key = read_key();
		handle_input(&config, key);
	}

	return 0;
}
