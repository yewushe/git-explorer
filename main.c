#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <stdbool.h>
#include <sys/ioctl.h>
#include <ctype.h>

#define ANSI_ALT_SCREEN_ON  "\x1b[?1049h"
#define ANSI_ALT_SCREEN_OFF "\x1b[?1049l"
#define ANSI_CURSOR_HOME    "\x1b[H"
#define ANSI_CLEAR_LINE     "\x1b[K"
#define ANSI_CURSOR_HIDE    "\x1b[?25l"
#define ANSI_CURSOR_SHOW    "\x1b[?25h"
#define ANSI_CLEAR_SCREEN   "\x1b[2J"

#define ANSI_RESET          "\x1b[0m"
#define ANSI_BOLD           "\x1b[1m"
#define ANSI_DIM            "\x1b[2m"
#define ANSI_INVERSE        "\x1b[7m"
#define ANSI_FG_RED         "\x1b[31m"
#define ANSI_FG_GREEN       "\x1b[32m"
#define ANSI_FG_YELLOW      "\x1b[33m"
#define ANSI_FG_CYAN        "\x1b[36m"

struct termios orig_termios;

enum Key {
	KEY_NONE = 0,
	KEY_CTRL_D = 4,
	KEY_CTRL_U = 21,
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
	char hash[16];
	char parents[64];
	char refs[128];
	char author[64];
	char date[32];
	char subject[256];
} Commit;

typedef struct {
	Commit* items;
	size_t count;
	size_t capacity;
} CommitList;

typedef struct {
	char** lines;
	size_t count;
	size_t capacity;
	size_t scroll_offset;
} DiffView;

typedef struct {
    int term_rows;
    int term_cols;
    size_t selected_index;
    size_t scroll_offset;
    bool running;
    Mode mode;
    char search_query[128];
} Config;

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

void cleanup(void) {
	tcsetattr(STDIN_FILENO, TCSANOW, &orig_termios);
	write(STDOUT_FILENO, ANSI_CURSOR_SHOW, strlen(ANSI_CURSOR_SHOW));
	write(STDOUT_FILENO, ANSI_ALT_SCREEN_OFF, strlen(ANSI_ALT_SCREEN_OFF));
}

void clear_screen(void) {
	write(STDOUT_FILENO, ANSI_CLEAR_SCREEN ANSI_CURSOR_HOME, strlen(ANSI_CLEAR_SCREEN ANSI_CURSOR_HOME));
}

void trim_newline(char *str) {
	size_t len = strlen(str);
	while (len > 0 && (str[len - 1] == '\n' || str[len - 1] == '\r')) {
		str[--len] = '\0';
	}
}

void push_diff_line(DiffView *diff, const char *line) {
	if (diff->count >= diff->capacity) {
		size_t new_cap = diff->capacity == 0 ? 100 : diff->capacity * 2;
		char **tmp = realloc(diff->lines, sizeof(char *) * new_cap);
		if (!tmp) {
			perror("Failed to realloc DiffView lines");
			return;
		}
		diff->lines = tmp;
		diff->capacity = new_cap;
	}

	char *copy = malloc(strlen(line) + 1);
	if (!copy) {
		perror("Failed to allocate diff line");
		return;
	}
	strcpy(copy, line);
	diff->lines[diff->count++] = copy;
}

void free_diff(DiffView *diff) {
	for (size_t i = 0; i < diff->count; i++) {
		free(diff->lines[i]);
	}
	free(diff->lines);
	diff->lines = NULL;
	diff->count = 0;
	diff->capacity = 0;
	diff->scroll_offset = 0;
}

void load_diff(DiffView *diff, const char *hash) {
	free_diff(diff);

	char cmd[128];
	snprintf(cmd, sizeof(cmd), "git show --stat --patch --color=never %s 2>/dev/null", hash);
	FILE *file = popen(cmd, "r");
	if (file == NULL) {
		perror("Failed to get diff");
		return;
	}

	char line[2048];
	char expanded[8192];

	while (fgets(line, sizeof(line), file) != NULL) {
		trim_newline(line);

		size_t dst = 0;
		for (size_t src = 0; line[src] != '\0' && dst + 4 < sizeof(expanded); src++) {
			if (line[src] == '\t') {
				expanded[dst++] = ' ';
				expanded[dst++] = ' ';
				expanded[dst++] = ' ';
				expanded[dst++] = ' ';
			} else {
				expanded[dst++] = line[src];
			}
		}
		expanded[dst] = '\0';

		push_diff_line(diff, expanded);
	}

	pclose(file);
}

int read_key(void) {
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

int get_commit_list_height(const Config* config) {
    int h = config->term_rows - 6;
    return (h > 1) ? h : 1;
}

int get_diff_view_height(const Config* config) {
	int h = config->term_rows - 2;
	return (h > 1) ? h : 1;
}

bool contains_ignore_case(const char* text, const char* query) {
    if (!text || !query) return false;

    if (*query == '\0') return true;

    for (; *text; text++) {
        const char* a = text;
        const char* b = query;

        while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
            a++;
            b++;
        }

        if (*b == '\0') return true;
    }

    return false;
}

bool commit_matches(const Commit* c, const char* query) {
    if (!query || query[0] == '\0') return true;

    return contains_ignore_case(c->hash, query) ||
           contains_ignore_case(c->parents, query) ||
           contains_ignore_case(c->refs, query) ||
           contains_ignore_case(c->author, query) ||
           contains_ignore_case(c->date, query) ||
           contains_ignore_case(c->subject, query);
}

size_t get_matching_count(const CommitList* commits, const Config* config) {
    size_t count = 0;
    for (size_t i = 0; i < commits->count; i++) {
        if (commit_matches(&commits->items[i],
                           config->search_query)) {
            count++;
        }
    }

    return count;
}

const Commit* get_matching_commit(const CommitList* commits, const Config* config, size_t position) {
    size_t found = 0;

    for (size_t i = 0; i < commits->count; i++) {
        if (commit_matches(&commits->items[i],
                           config->search_query)) {
            if (found == position) {
                return &commits->items[i];
            }

            found++;
        }
    }

    return NULL;
}

void handle_commit_list_input(Config* config, const CommitList* commits, DiffView* diff, int key) {
    int visible_rows = get_commit_list_height(config);
    size_t count = get_matching_count(commits, config);

    switch (key) {
        case KEY_ARROW_UP:
        case 'k':
            if (config->selected_index > 0) {
                config->selected_index--;

                if (config->selected_index < config->scroll_offset) {
                    config->scroll_offset = config->selected_index;
                }
            }
            break;

        case KEY_ARROW_DOWN:
        case 'j':
            if (count > 0 && config->selected_index < count - 1) {
                config->selected_index++;

                if (config->selected_index >= config->scroll_offset + (size_t)visible_rows) {
                    config->scroll_offset = config->selected_index - visible_rows + 1;
                }
            }
            break;

        case 'g':
            config->selected_index = 0;
            config->scroll_offset = 0;
            break;

        case 'G':
            if (count > 0) {
                config->selected_index = count - 1;
                config->scroll_offset = count > (size_t)visible_rows ? count - visible_rows : 0;
            }
            break;

        case KEY_ENTER:
            if (count > 0) {
                const Commit* c = get_matching_commit(commits, config, config->selected_index);
                if (c) {
                    load_diff(diff, c->hash);
                    config->mode = MODE_DIFF_VIEW;
                }
            }
            break;

        case '/':
            config->mode = MODE_SEARCH;
            break;

        case 'q':
            config->running = false;
            break;
    }
}


void handle_search_input(Config* config, const CommitList* commits, int key) {
    size_t len = strlen(config->search_query);

    if (key == KEY_ESC) {
        config->search_query[0] = '\0';
        config->selected_index = 0;
        config->scroll_offset = 0;
        config->mode = MODE_COMMIT_LIST;
        return;
    }

    if (key == KEY_ENTER) {
        config->selected_index = 0;
        config->scroll_offset = 0;
        config->mode = MODE_COMMIT_LIST;
        return;
    }

    // Backspace
    if (key == 127 || key == 8) {
        if (len > 0) {
            config->search_query[len - 1] = '\0';
        }
    }
    else if (isprint((unsigned char)key) &&
             len < sizeof(config->search_query) - 1) {

        config->search_query[len] = (char)key;
        config->search_query[len + 1] = '\0';
    }

    size_t count = get_matching_count(commits, config);

    if (config->selected_index >= count) {
        config->selected_index = count > 0 ? count - 1 : 0;
    }

    config->scroll_offset = 0;
}

void handle_diff_view_input(Config* config, DiffView* diff, int key) {
	size_t visible_rows = (size_t)get_diff_view_height(config);
	size_t max_scroll = (diff->count > visible_rows) ? (diff->count - visible_rows) : 0;
	size_t half_page = (visible_rows > 2) ? (visible_rows / 2) : 1;

	switch (key) {
		case KEY_ARROW_UP:
		case 'k':
			if (diff->scroll_offset > 0) {
				diff->scroll_offset--;
			}
			break;

		case KEY_ARROW_DOWN:
		case 'j':
			if (diff->scroll_offset < max_scroll) {
				diff->scroll_offset++;
			}
			break;

		case KEY_CTRL_U:
			if (diff->scroll_offset > half_page) {
				diff->scroll_offset -= half_page;
			} else {
				diff->scroll_offset = 0;
			}
			break;

		case KEY_CTRL_D:
			if (diff->scroll_offset + half_page < max_scroll) {
				diff->scroll_offset += half_page;
			} else {
				diff->scroll_offset = max_scroll;
			}
			break;

		case 'g':
			diff->scroll_offset = 0;
			break;

		case 'G':
			diff->scroll_offset = max_scroll;
			break;

		case KEY_ESC:
		case 'q':
			config->mode = MODE_COMMIT_LIST;
			break;
	}
}

void handle_input(Config* config, const CommitList* commits, DiffView* diff, int key) {
	if (key == KEY_NONE) return;

	Mode prev_mode = config->mode;

	switch (config->mode) {
		case MODE_COMMIT_LIST:
			handle_commit_list_input(config, commits, diff, key);
			break;
		case MODE_DIFF_VIEW:
			handle_diff_view_input(config, diff, key);
			break;
		case MODE_SEARCH:
		    handle_search_input(config, commits, key);
		    break;
	}

	if (config->mode != prev_mode) {
		clear_screen();
	}
}

int get_border_right_column(int cols) {
    return cols - 1;
}

void draw_box_row(int cols, const char* raw_text, const char* styled_text) {
    int right_col = get_border_right_column(cols);

    if (right_col < 3) return;

    char out[8192];
    int pos = 0;

    pos += snprintf(out + pos, sizeof(out) - pos, "\x1b[1G%s│%s ", ANSI_BOLD, ANSI_RESET);
    pos += snprintf(out + pos, sizeof(out) - pos, "%s", styled_text);
    pos += snprintf(out + pos, sizeof(out) - pos, "\x1b[K\x1b[%dG%s│%s", right_col, ANSI_BOLD, ANSI_RESET);

    write(STDOUT_FILENO, out, pos);
    write(STDOUT_FILENO, "\r\n", 2);
}

void draw_box_border(int cols, const char* left, const char* right, const char* title, bool newline) {
    int right_col = get_border_right_column(cols);

    if (right_col < 2) return;

    char out[4096];
    int pos = 0;

    pos += snprintf(out + pos, sizeof(out) - pos, "\x1b[1G%s%s%s", ANSI_BOLD, left, ANSI_RESET);
    for (int col = 2; col < right_col; col++) {
        pos += snprintf(out + pos, sizeof(out) - pos, "─");
    }
    pos += snprintf(out + pos, sizeof(out) - pos, "\x1b[%dG%s%s%s", right_col, ANSI_BOLD, right, ANSI_RESET);

    write(STDOUT_FILENO, out, pos);

    if (title && title[0] != '\0') {
        char title_out[1024];

        int max_title = right_col - 5;
        int len = (int)strlen(title);

        if (len > max_title) len = max_title;

        int n = snprintf(title_out, sizeof(title_out), "\x1b[2G─%s%s %.*s %s%s", ANSI_RESET, ANSI_BOLD, len, title, ANSI_RESET, ANSI_BOLD);

        if (n > 0) {
            write(STDOUT_FILENO, title_out, n);
        }
    }

    if (newline) {
        write(STDOUT_FILENO, "\r\n", 2);
    }
}

void draw_commit_details_pane(const Config* config, const Commit* c) {
	int inner = config->term_cols - 4;
	if (inner < 1) inner = 1;
	if (inner > 500) inner = 500;

	char raw[512];
	char styled[1024];

	draw_box_border(config->term_cols, "├", "┤", "COMMIT DETAILS", true);

	snprintf(raw, sizeof(raw), "Commit:  %-10s  Parents: %s",
	         c->hash, c->parents[0] ? c->parents : "(root)");
	raw[inner] = '\0';
	snprintf(styled, sizeof(styled), "%sCommit:%s  %s%-10s%s  %sParents:%s %s",
	         ANSI_DIM, ANSI_RESET, ANSI_FG_YELLOW, c->hash, ANSI_RESET,
	         ANSI_DIM, ANSI_RESET, c->parents[0] ? c->parents : "(root)");
	if ((int)strlen(raw) >= inner) snprintf(styled, sizeof(styled), "%s", raw);
	draw_box_row(config->term_cols, raw, styled);

	snprintf(raw, sizeof(raw), "Author:  %-28.28s  Date: %s", c->author, c->date);
	raw[inner] = '\0';
	snprintf(styled, sizeof(styled), "%sAuthor:%s  %-28.28s  %sDate:%s %s%s%s",
	         ANSI_DIM, ANSI_RESET, c->author,
	         ANSI_DIM, ANSI_RESET, ANSI_DIM, c->date, ANSI_RESET);
	if ((int)strlen(raw) >= inner) snprintf(styled, sizeof(styled), "%s", raw);
	draw_box_row(config->term_cols, raw, styled);

	snprintf(raw, sizeof(raw), "Subject: %s", c->subject);
	raw[inner] = '\0';
	snprintf(styled, sizeof(styled), "%sSubject:%s %s", ANSI_DIM, ANSI_RESET, c->subject);
	if ((int)strlen(raw) >= inner) snprintf(styled, sizeof(styled), "%s", raw);
	draw_box_row(config->term_cols, raw, styled);
}

void draw_commit_list(const Config* config, const CommitList* commits) {
	char title[256];
	if (config->search_query[0] != '\0') {
	    snprintf(title, sizeof(title), "GIT EXPLORER · COMMIT LOG · FILTERED: %s", config->search_query);
	} else {
	    snprintf(title, sizeof(title), "GIT EXPLORER · COMMIT LOG");
	}
	draw_box_border(config->term_cols, "┌", "┐", title, true);

	int list_rows = get_commit_list_height(config);
	int inner = config->term_cols - 4;
	if (inner < 1) inner = 1;
	if (inner > 500) inner = 500;

	char raw[512];
	char styled[1024];

	for (int row = 0; row < list_rows; row++) {
		size_t idx = config->scroll_offset + (size_t)row;
		const Commit* c = get_matching_commit(commits, config, idx);

		if (c != NULL) {
			bool is_selected = (idx == config->selected_index);

			if (c->refs[0] != '\0') {
				snprintf(raw, sizeof(raw), "● %-8s %s %s", c->hash, c->refs, c->subject);
			} else {
				snprintf(raw, sizeof(raw), "● %-8s %s", c->hash, c->subject);
			}
			raw[inner] = '\0';

			if (is_selected) {
			    snprintf(styled, sizeof(styled), "%s%s%s%s", ANSI_INVERSE, ANSI_BOLD, raw, ANSI_RESET);
			    draw_box_row(config->term_cols, raw, styled);
			} else {
				int used = 11;
				int avail = inner - used;
				if (avail < 0) avail = 0;

				if (c->refs[0] != '\0') {
					int rlen = (int)strlen(c->refs);
					if (rlen > avail) rlen = avail;
					int slen = avail - rlen - 1;
					if (slen < 0) slen = 0;

					snprintf(styled, sizeof(styled), "%s●%s %s%-8s%s %s%.*s%s %.*s",
					         ANSI_FG_CYAN, ANSI_RESET,
					         ANSI_DIM, c->hash, ANSI_RESET,
					         ANSI_FG_GREEN, rlen, c->refs, ANSI_RESET,
					         slen, c->subject);
				} else {
					snprintf(styled, sizeof(styled), "%s●%s %s%-8s%s %.*s",
					         ANSI_FG_CYAN, ANSI_RESET,
					         ANSI_DIM, c->hash, ANSI_RESET,
					         avail, c->subject);
				}
				draw_box_row(config->term_cols, raw, styled);
			}
		} else {
			snprintf(raw, sizeof(raw), "~");
			snprintf(styled, sizeof(styled), "%s~%s", ANSI_DIM, ANSI_RESET);
			draw_box_row(config->term_cols, raw, styled);
		}
	}

    const Commit* selected = get_matching_commit(commits, config, config->selected_index);

    if (selected != NULL) {
        draw_commit_details_pane(config, selected);
    } else {
        draw_box_border(config->term_cols, "├", "┤", "COMMIT DETAILS", true);
        draw_box_row(config->term_cols, "", "");
        draw_box_row(config->term_cols, "", "");
        draw_box_row(config->term_cols, "", "");
    }

	char status[256];
	size_t matching_count = get_matching_count(commits, config);
	if (config->search_query[0] != '\0') {
	    snprintf(status, sizeof(status),
	             "%zu/%zu · FILTERED · [j/k] Move  [g/G] Top/Bottom  [Enter] Diff  [/] Search  [q] Quit",
	             matching_count > 0 ? config->selected_index + 1 : 0,
	             matching_count);
	} else {
	    snprintf(status, sizeof(status),
	             "%zu/%zu · [j/k] Move  [g/G] Top/Bottom  [Enter] Diff  [/] Search  [q] Quit",
	             matching_count > 0 ? config->selected_index + 1 : 0,
	             matching_count);
	}
	draw_box_border(config->term_cols, "└", "┘", status, false);
}

void draw_diff_view(const Config* config, const Commit* commit, const DiffView* diff) {
	char title[512];
	snprintf(title, sizeof(title), "GIT EXPLORER · DIFF VIEW (%s · %s)", commit->hash, commit->subject);
	draw_box_border(config->term_cols, "┌", "┐", title, true);

	int body_rows = get_diff_view_height(config);
	int inner = config->term_cols - 4;
	if (inner < 1) inner = 1;
	if (inner > 500) inner = 500;

	char raw[512];
	char styled[1024];

	for (int row = 0; row < body_rows; row++) {
		size_t idx = diff->scroll_offset + (size_t)row;

		if (idx < diff->count) {
			snprintf(raw, sizeof(raw), "%s", diff->lines[idx]);
			raw[inner] = '\0';

			if (strncmp(raw, "diff --git", 10) == 0 ||
			    strncmp(raw, "index ", 6) == 0 ||
			    strncmp(raw, "--- ", 4) == 0 ||
			    strncmp(raw, "+++ ", 4) == 0) {
				snprintf(styled, sizeof(styled), "%s%s%s", ANSI_BOLD, raw, ANSI_RESET);
			} else if (strncmp(raw, "@@", 2) == 0) {
				snprintf(styled, sizeof(styled), "%s%s%s", ANSI_FG_CYAN, raw, ANSI_RESET);
			} else if (raw[0] == '+') {
				snprintf(styled, sizeof(styled), "%s%s%s", ANSI_FG_GREEN, raw, ANSI_RESET);
			} else if (raw[0] == '-') {
				snprintf(styled, sizeof(styled), "%s%s%s", ANSI_FG_RED, raw, ANSI_RESET);
			} else if (strncmp(raw, "commit ", 7) == 0) {
				snprintf(styled, sizeof(styled), "%s%s%s", ANSI_FG_YELLOW, raw, ANSI_RESET);
			} else {
				snprintf(styled, sizeof(styled), "%s", raw);
			}

			draw_box_row(config->term_cols, raw, styled);
		} else {
			snprintf(raw, sizeof(raw), "~");
			snprintf(styled, sizeof(styled), "%s~%s", ANSI_DIM, ANSI_RESET);
			draw_box_row(config->term_cols, raw, styled);
		}
	}

	char status[256];
	size_t top_line = (diff->count > 0) ? (diff->scroll_offset + 1) : 0;
	snprintf(status, sizeof(status),
	         "Line %zu/%zu · [j/k] Scroll  [Ctrl+u/d] Half-Page  [g/G] Top/Bottom  [Esc/q] Back",
	         top_line, diff->count);
	draw_box_border(config->term_cols, "└", "┘", status, false);
}

void draw_search_view(const Config* config, const CommitList* commits) {
    char title[256];
    snprintf(title, sizeof(title), "GIT EXPLORER · SEARCH");
    draw_box_border(config->term_cols, "┌", "┐", title, true);

    char raw[512];
    char styled[1024];

    size_t matches = get_matching_count(commits, config);

    snprintf(raw, sizeof(raw), "/ %s", config->search_query);
    snprintf(styled, sizeof(styled), "%sSearch:%s %s%s", ANSI_FG_CYAN, ANSI_RESET, config->search_query, ANSI_RESET);

    draw_box_row(config->term_cols, raw, styled);

    snprintf(raw, sizeof(raw), "Matches: %zu", matches);
    snprintf(styled, sizeof(styled), "%sMatches:%s %zu", ANSI_DIM, ANSI_RESET, matches);

    draw_box_row(config->term_cols, raw, styled);

	int rows = config->term_rows - 4;
    if (rows < 1) rows = 1;

    for (int row = 0; row < rows; row++) {
        size_t idx = config->scroll_offset + (size_t)row;
        const Commit* c = get_matching_commit(commits, config, idx);

        if (c) {
            snprintf(raw, sizeof(raw), "● %-8s %s", c->hash, c->subject);
            snprintf(styled, sizeof(styled), "%s●%s %s%-8s%s %s", ANSI_FG_CYAN, ANSI_RESET, ANSI_DIM, c->hash, ANSI_RESET, c->subject);
            draw_box_row(config->term_cols, raw, styled);
        } else {
            draw_box_row(config->term_cols, "", "");
        }
    }

    draw_box_border(config->term_cols, "└", "┘", "[Enter] Apply  [Backspace] Delete  [Esc] Cancel", false);
}

void draw(const Config* config, const CommitList* commits, const DiffView* diff) {
	write(STDOUT_FILENO, ANSI_CURSOR_HOME, strlen(ANSI_CURSOR_HOME));

	switch (config->mode) {
		case MODE_COMMIT_LIST:
			draw_commit_list(config, commits);
			break;
		case MODE_DIFF_VIEW:
			draw_diff_view(config, &commits->items[config->selected_index], diff);
			break;
		case MODE_SEARCH:
		    draw_search_view(config, commits);
		    break;
	}
}

void push_commit(CommitList *list, Commit c) {
	if (list->count >= list->capacity) {
		size_t new_cap = list->capacity == 0 ? 10 : list->capacity * 2;
		Commit *tmp = realloc(list->items, sizeof(Commit) * new_cap);
		if (!tmp) {
			perror("Failed to realloc CommitList");
			return;
		}
		list->items = tmp;
		list->capacity = new_cap;
	}
	list->items[list->count++] = c;
}

CommitList load_commits(void) {
	CommitList list = {
		.items = malloc(sizeof(Commit) * 10),
		.count = 0,
		.capacity = 10
	};

	if (!list.items) {
		perror("Failed to allocate CommitList");
		list.capacity = 0;
		return list;
	}

	FILE *file = popen("git log --parents --decorate --abbrev-commit 2>/dev/null", "r");
	if (file == NULL) {
		perror("Failed to get commits");
		return list;
	}

	Commit current = {0};
	int has_commit = 0;
	char line[1024];

	while (fgets(line, sizeof(line), file) != NULL) {
		trim_newline(line);

		if (strncmp(line, "commit ", 7) == 0) {
			if (has_commit) {
				push_commit(&list, current);
				memset(&current, 0, sizeof(Commit));
			}
			has_commit = 1;

			char *p = line + 7;

			char *ref_start = strchr(p, '(');
			if (ref_start) {
				snprintf(current.refs, sizeof(current.refs), "%s", ref_start);
				*ref_start = '\0';
			}

			char *space = strchr(p, ' ');
			if (space) {
				*space = '\0';
				snprintf(current.hash, sizeof(current.hash), "%.15s", p);

				char *parents_start = space + 1;
				while (*parents_start == ' ') parents_start++;

				size_t plen = strlen(parents_start);
				while (plen > 0 && parents_start[plen - 1] == ' ') {
					parents_start[--plen] = '\0';
				}
				snprintf(current.parents, sizeof(current.parents), "%s", parents_start);
			} else {
				snprintf(current.hash, sizeof(current.hash), "%.15s", p);
			}
		} else if (strncmp(line, "Author:", 7) == 0) {
			char *val = line + 7;
			while (*val == ' ' || *val == '\t') val++;
			snprintf(current.author, sizeof(current.author), "%s", val);
		} else if (strncmp(line, "Date:", 5) == 0) {
			char *val = line + 5;
			while (*val == ' ' || *val == '\t') val++;
			snprintf(current.date, sizeof(current.date), "%s", val);
		} else if (strncmp(line, "    ", 4) == 0 && current.subject[0] == '\0') {
			snprintf(current.subject, sizeof(current.subject), "%s", line + 4);
		}
	}

	if (has_commit) {
		push_commit(&list, current);
	}

	pclose(file);
	return list;
}

void free_commits(CommitList *list) {
	free(list->items);
	list->items = NULL;
	list->count = 0;
	list->capacity = 0;
}

int main(void) {
	CommitList commits = load_commits();
	if (commits.count == 0) {
		fprintf(stderr, "No commits found (not a git repository or empty history).\n");
		free_commits(&commits);
		return 1;
	}

	if (tcgetattr(STDIN_FILENO, &orig_termios) == -1) {
		perror("tcgetattr");
		free_commits(&commits);
		return 1;
	}
	atexit(cleanup);

	struct termios raw = orig_termios;
	raw.c_lflag &= ~(ECHO | ICANON);
	raw.c_iflag &= ~(ICRNL);
	raw.c_cc[VMIN] = 0;
	raw.c_cc[VTIME] = 1;

	if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) {
		perror("tcsetattr");
		return 1;
	}

	write(STDOUT_FILENO, ANSI_ALT_SCREEN_ON, strlen(ANSI_ALT_SCREEN_ON));
	write(STDOUT_FILENO, ANSI_CURSOR_HIDE, strlen(ANSI_CURSOR_HIDE));
	clear_screen();

	Config config = {
		.selected_index = 0,
		.scroll_offset = 0,
		.running = true,
		.mode = MODE_COMMIT_LIST,
		.search_query = ""
	};

	DiffView diff = {0};

	while (config.running) {
		update_window_size(&config);
		draw(&config, &commits, &diff);
		int key = read_key();
		handle_input(&config, &commits, &diff, key);
	}

	free_diff(&diff);
	free_commits(&commits);
	return 0;
}
