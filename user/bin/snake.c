/*
 * user/bin/snake.c - Classic Snake game for Monis
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <monis.h>
#include <monis/abi.h>
#include <monis/i18n.h>

#define ARENA_LEFT 11
#define ARENA_TOP  3
#define ARENA_W    58
#define ARENA_H    18

#define CP437_TOP_LEFT     0xC9
#define CP437_TOP_RIGHT    0xBB
#define CP437_BOTTOM_LEFT  0xC8
#define CP437_BOTTOM_RIGHT 0xBC
#define CP437_HORIZONTAL   0xCD
#define CP437_VERTICAL     0xBA

#define CP437_BLOCK        0xDB
#define CP437_DIAMOND      0x04

#define CMD_NONE    0
#define CMD_UP      1
#define CMD_DOWN    2
#define CMD_LEFT    3
#define CMD_RIGHT   4
#define CMD_PAUSE   5
#define CMD_QUIT    6
#define CMD_RESTART 7

enum dir {
    DIR_UP = 0,
    DIR_DOWN,
    DIR_LEFT,
    DIR_RIGHT
};

struct point {
    int x;
    int y;
};

static int orig_mode = -1;

static void cleanup(void) {
    if (orig_mode != -1) {
        tty_setmode(orig_mode);
        orig_mode = -1;
    }
    printf("\033[?25h\033[0m\033[2J\033[H");
    fflush(stdout);
}

static struct point snake[ARENA_W * ARENA_H];
static int snake_len = 0;
static enum dir cur_dir = DIR_RIGHT;
static enum dir next_dir = DIR_RIGHT;
static int dir_locked = 0;
static struct point food;
static int score = 0;
static int best_score = 0;

static int esc_state = 0;
static int64_t esc_time = 0;

static int is_opposite(enum dir a, enum dir b) {
    if (a == DIR_UP && b == DIR_DOWN) return 1;
    if (a == DIR_DOWN && b == DIR_UP) return 1;
    if (a == DIR_LEFT && b == DIR_RIGHT) return 1;
    if (a == DIR_RIGHT && b == DIR_LEFT) return 1;
    return 0;
}

static void set_direction(enum dir new_dir) {
    if (dir_locked) return;
    if (new_dir == cur_dir) return;
    if (is_opposite(new_dir, cur_dir)) return;
    next_dir = new_dir;
    dir_locked = 1;
}

static int get_input_cmd(void) {
    char buf[32];
    ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
    if (n == 0) {
        return CMD_QUIT;
    }
    if (n < 0) {
        if (errno == EAGAIN) {
            if (esc_state > 0 && (uptime_ms() - esc_time > 100)) {
                esc_state = 0;
            }
            return CMD_NONE;
        }
        return CMD_QUIT;
    }

    int last_cmd = CMD_NONE;
    for (ssize_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)buf[i];

        if (esc_state == 0) {
            if (c == 0x1B) {
                esc_state = 1;
                esc_time = uptime_ms();
                continue;
            }
        } else if (esc_state == 1) {
            if (c == '[') {
                esc_state = 2;
                esc_time = uptime_ms();
                continue;
            }
            esc_state = 0;
        } else if (esc_state == 2) {
            esc_state = 0;
            if (c == 'A') return CMD_UP;
            if (c == 'B') return CMD_DOWN;
            if (c == 'C') return CMD_RIGHT;
            if (c == 'D') return CMD_LEFT;
            continue;
        }

        if (c == 'q' || c == 'Q' || c == 3) {
            return CMD_QUIT;
        }
        if (c == 'p' || c == 'P') {
            return CMD_PAUSE;
        }
        if (c == 'r' || c == 'R') {
            return CMD_RESTART;
        }
        if (c == 'w' || c == 'W') {
            last_cmd = CMD_UP;
        } else if (c == 's' || c == 'S') {
            last_cmd = CMD_DOWN;
        } else if (c == 'a' || c == 'A') {
            last_cmd = CMD_LEFT;
        } else if (c == 'd' || c == 'D') {
            last_cmd = CMD_RIGHT;
        }
    }
    return last_cmd;
}

static void spawn_food(void) {
    if (snake_len >= ARENA_W * ARENA_H) {
        food.x = -1;
        food.y = -1;
        return;
    }
    int attempts = 0;
    while (attempts < 10000) {
        int fx = rand() % ARENA_W;
        int fy = rand() % ARENA_H;
        int on_snake = 0;
        for (int i = 0; i < snake_len; i++) {
            if (snake[i].x == fx && snake[i].y == fy) {
                on_snake = 1;
                break;
            }
        }
        if (!on_snake) {
            food.x = fx;
            food.y = fy;
            return;
        }
        attempts++;
    }
    for (int y = 0; y < ARENA_H; y++) {
        for (int x = 0; x < ARENA_W; x++) {
            int on_snake = 0;
            for (int i = 0; i < snake_len; i++) {
                if (snake[i].x == x && snake[i].y == y) {
                    on_snake = 1;
                    break;
                }
            }
            if (!on_snake) {
                food.x = x;
                food.y = y;
                return;
            }
        }
    }
}

/* WP-274: "Score: N" at the top left, "High Score: N" right-aligned to the arena's right edge */
static void draw_score(int cur_score, int best, int delay_ms) {
    (void)delay_ms;
    char left[32], right[32], line[96];
    snprintf(left, sizeof(left), T("Score: %d"), cur_score);
    snprintf(right, sizeof(right), T("High Score: %d"), best);
    int total = ARENA_W + 2;
    int gap = total - (int)strlen(left) - (int)strlen(right);
    if (gap < 1) gap = 1;
    snprintf(line, sizeof(line), "%s%*s%s", left, gap, "", right);
    printf("\033[2;%dH\033[1;37m%s\033[0m\033[K", ARENA_LEFT, line);
}

/* High score, persisted in /home/.games/snake (one integer, same place as the other games) */
static void hs_load(void) {
    char buf[32];
    int fd = open("/home/.games/snake", O_RDONLY);
    if (fd < 0) return;
    int n = (int)read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = 0;
    int v = atoi(buf);
    if (v > 0) best_score = v;
}

static void hs_save(void) {
    char buf[32];
    mkdir("/home/.games", 0777);
    int fd = open("/home/.games/snake", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    int n = snprintf(buf, sizeof(buf), "%d\n", best_score);
    if (write(fd, buf, (size_t)n) < 0) { /* best effort */ }
    close(fd);
}

static void draw_arena(void) {
    printf("\033[2J\033[H");

    /* Top border */
    printf("\033[%d;%dH%c", ARENA_TOP, ARENA_LEFT, (unsigned char)CP437_TOP_LEFT);
    for (int i = 0; i < ARENA_W; i++) {
        putchar((unsigned char)CP437_HORIZONTAL);
    }
    putchar((unsigned char)CP437_TOP_RIGHT);

    /* Side borders */
    for (int r = 0; r < ARENA_H; r++) {
        printf("\033[%d;%dH%c", ARENA_TOP + 1 + r, ARENA_LEFT, (unsigned char)CP437_VERTICAL);
        printf("\033[%d;%dH%c", ARENA_TOP + 1 + r, ARENA_LEFT + 1 + ARENA_W, (unsigned char)CP437_VERTICAL);
    }

    /* Bottom border */
    printf("\033[%d;%dH%c", ARENA_TOP + 1 + ARENA_H, ARENA_LEFT, (unsigned char)CP437_BOTTOM_LEFT);
    for (int i = 0; i < ARENA_W; i++) {
        putchar((unsigned char)CP437_HORIZONTAL);
    }
    putchar((unsigned char)CP437_BOTTOM_RIGHT);
}

static void handle_pause(int delay_ms) {
    printf("\033[2;%dH\033[1;33m[PAUSED]\033[0m", ARENA_LEFT + 42);
    fflush(stdout);

    while (1) {
        int cmd = get_input_cmd();
        if (cmd == CMD_QUIT) {
            exit(0);
        }
        if (cmd == CMD_PAUSE) {
            break;
        }
        msleep(20);
    }

    draw_score(score, best_score, delay_ms);
    fflush(stdout);
}

static int show_game_over(void) {
    char msg[128];
    snprintf(msg, sizeof(msg), T("GAME OVER - score %d - press r to play again or q to quit"), score);
    int col = (80 - (int)strlen(msg)) / 2 + 1;
    if (col < 1) col = 1;
    printf("\033[11;%dH\033[1;31m%s\033[0m", col, msg);
    fflush(stdout);

    while (1) {
        int cmd = get_input_cmd();
        if (cmd == CMD_QUIT) {
            return 0;
        }
        if (cmd == CMD_RESTART) {
            return 1;
        }
        msleep(20);
    }
}

static int run_game(void) {
    score = 0;
    snake_len = 4;
    snake[0].x = ARENA_W / 2;
    snake[0].y = ARENA_H / 2;
    snake[1].x = ARENA_W / 2 - 1;
    snake[1].y = ARENA_H / 2;
    snake[2].x = ARENA_W / 2 - 2;
    snake[2].y = ARENA_H / 2;
    snake[3].x = ARENA_W / 2 - 3;
    snake[3].y = ARENA_H / 2;
    cur_dir = DIR_RIGHT;
    next_dir = DIR_RIGHT;
    dir_locked = 0;

    spawn_food();

    draw_arena();
    int delay = 120;
    draw_score(score, best_score, delay);

    /* Draw initial snake */
    for (int i = 1; i < snake_len; i++) {
        printf("\033[%d;%dH\033[32m%c\033[0m",
               ARENA_TOP + 1 + snake[i].y, ARENA_LEFT + 1 + snake[i].x, (unsigned char)CP437_BLOCK);
    }
    printf("\033[%d;%dH\033[1;33m%c\033[0m",
           ARENA_TOP + 1 + snake[0].y, ARENA_LEFT + 1 + snake[0].x, (unsigned char)CP437_BLOCK);

    /* Draw initial food */
    if (food.x >= 0) {
        printf("\033[%d;%dH\033[1;31m%c\033[0m",
               ARENA_TOP + 1 + food.y, ARENA_LEFT + 1 + food.x, (unsigned char)CP437_DIAMOND);
    }
    fflush(stdout);

    while (1) {
        int64_t target_time = uptime_ms() + delay;
        while (1) {
            int64_t now = uptime_ms();
            if (now >= target_time) break;

            int cmd = get_input_cmd();
            if (cmd == CMD_QUIT) {
                return 0;
            }
            if (cmd == CMD_PAUSE) {
                handle_pause(delay);
                target_time = uptime_ms() + delay;
                continue;
            }
            if (cmd == CMD_UP) set_direction(DIR_UP);
            else if (cmd == CMD_DOWN) set_direction(DIR_DOWN);
            else if (cmd == CMD_LEFT) set_direction(DIR_LEFT);
            else if (cmd == CMD_RIGHT) set_direction(DIR_RIGHT);

            int64_t rem = target_time - uptime_ms();
            if (rem > 0) {
                unsigned int st = (rem > 10) ? 10 : (unsigned int)rem;
                msleep(st);
            }
        }

        cur_dir = next_dir;
        dir_locked = 0;

        int nx = snake[0].x;
        int ny = snake[0].y;
        switch (cur_dir) {
            case DIR_UP:    ny--; break;
            case DIR_DOWN:  ny++; break;
            case DIR_LEFT:  nx--; break;
            case DIR_RIGHT: nx++; break;
        }

        /* Wall collision */
        if (nx < 0 || nx >= ARENA_W || ny < 0 || ny >= ARENA_H) {
            return show_game_over();
        }

        int ate_food = (nx == food.x && ny == food.y);

        /* Self collision */
        int check_len = ate_food ? snake_len : (snake_len - 1);
        for (int i = 0; i < check_len; i++) {
            if (snake[i].x == nx && snake[i].y == ny) {
                return show_game_over();
            }
        }

        int prev_head_x = snake[0].x;
        int prev_head_y = snake[0].y;

        if (ate_food) {
            score += 10;
            if (score > best_score) {
                best_score = score;
                hs_save();
            }
            int foods_eaten = score / 10;
            delay = 120 - (foods_eaten / 5) * 10;
            if (delay < 50) delay = 50;

            for (int i = snake_len; i > 0; i--) {
                snake[i] = snake[i - 1];
            }
            snake_len++;
            snake[0].x = nx;
            snake[0].y = ny;

            /* Redraw prev head as body */
            printf("\033[%d;%dH\033[32m%c\033[0m",
                   ARENA_TOP + 1 + prev_head_y, ARENA_LEFT + 1 + prev_head_x, (unsigned char)CP437_BLOCK);
            /* Draw new head */
            printf("\033[%d;%dH\033[1;33m%c\033[0m",
                   ARENA_TOP + 1 + ny, ARENA_LEFT + 1 + nx, (unsigned char)CP437_BLOCK);

            spawn_food();
            if (food.x >= 0) {
                printf("\033[%d;%dH\033[1;31m%c\033[0m",
                       ARENA_TOP + 1 + food.y, ARENA_LEFT + 1 + food.x, (unsigned char)CP437_DIAMOND);
            }

            draw_score(score, best_score, delay);
            fflush(stdout);
        } else {
            int tail_x = snake[snake_len - 1].x;
            int tail_y = snake[snake_len - 1].y;

            for (int i = snake_len - 1; i > 0; i--) {
                snake[i] = snake[i - 1];
            }
            snake[0].x = nx;
            snake[0].y = ny;

            /* Erase tail */
            printf("\033[%d;%dH ", ARENA_TOP + 1 + tail_y, ARENA_LEFT + 1 + tail_x);
            /* Redraw prev head as body */
            printf("\033[%d;%dH\033[32m%c\033[0m",
                   ARENA_TOP + 1 + prev_head_y, ARENA_LEFT + 1 + prev_head_x, (unsigned char)CP437_BLOCK);
            /* Draw new head */
            printf("\033[%d;%dH\033[1;33m%c\033[0m",
                   ARENA_TOP + 1 + ny, ARENA_LEFT + 1 + nx, (unsigned char)CP437_BLOCK);

            draw_score(score, best_score, delay);
            fflush(stdout);
        }
    }
}

int main(void) {
    orig_mode = tty_getmode();
    if (orig_mode < 0) {
        orig_mode = TTY_MODE_DEFAULT;
    }
    atexit(cleanup);
    tty_setmode(TTY_NONBLOCK);
    printf("\033[?25l");
    fflush(stdout);

    srand((unsigned int)uptime_ms());
    hs_load();

    while (1) {
        int restart = run_game();
        if (!restart) {
            break;
        }
    }

    exit(0);
}
