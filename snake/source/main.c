// Snake for Nintendo Switch (libnx homebrew, .nro)
// Controls: D-pad / left stick = steer, A = start/restart, - = pause, + = quit

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <switch.h>

// Console is 80x45 characters of 16x16 px, so one character = one square cell.
#define FIELD_W 77            // playable columns (screen cols 2..78)
#define FIELD_H 41            // playable rows    (screen rows 3..43)
#define OFF_X   2             // screen column of field x=0 (1-based)
#define OFF_Y   3             // screen row of field y=0 (1-based)
#define MAX_LEN (FIELD_W * FIELD_H)

#define START_DELAY 8         // frames per move at start (60 fps)
#define MIN_DELAY   3

#define SAVE_DIR  "sdmc:/switch/snake"
#define SAVE_FILE "sdmc:/switch/snake/highscore.txt"

// ANSI colours supported by the libnx console
#define C_RESET  "\x1b[0m"
#define C_RED    "\x1b[31;1m"
#define C_GREEN  "\x1b[32;1m"
#define C_DGREEN "\x1b[32m"
#define C_YELLOW "\x1b[33;1m"
#define C_CYAN   "\x1b[36;1m"
#define C_WHITE  "\x1b[37;1m"

typedef struct { int x, y; } Point;
typedef enum { DIR_UP, DIR_DOWN, DIR_LEFT, DIR_RIGHT } Dir;
typedef enum { ST_TITLE, ST_PLAYING, ST_PAUSED, ST_OVER } State;

static Point body[MAX_LEN];   // ring buffer, body[head] is the head
static int   head, length, grow;
static bool  occupied[FIELD_W][FIELD_H];
static Point food;
static Dir   dir;
static Dir   queue[2];        // buffered turns so quick inputs aren't lost
static int   queued;
static int   score, highScore, moveDelay, frameCount;
static State state;

// ---------- drawing helpers ----------
static void at(int col, int row) { printf("\x1b[%d;%dH", row, col); }

static void drawCell(Point p, const char *colour, char ch) {
    at(OFF_X + p.x, OFF_Y + p.y);
    printf("%s%c" C_RESET, colour, ch);
}

static void drawBorder(void) {
    printf(C_CYAN);
    for (int x = OFF_X - 1; x <= OFF_X + FIELD_W; x++) {
        at(x, OFF_Y - 1);       putchar('#');
        at(x, OFF_Y + FIELD_H); putchar('#');
    }
    for (int y = OFF_Y; y < OFF_Y + FIELD_H; y++) {
        at(OFF_X - 1, y);       putchar('#');
        at(OFF_X + FIELD_W, y); putchar('#');
    }
    printf(C_RESET);
}

static void drawHud(void) {
    at(1, 1);
    printf(C_WHITE " SNAKE" C_RESET "   Score: " C_YELLOW "%-5d" C_RESET
           "  Best: " C_YELLOW "%-5d" C_RESET "  Length: %-5d", score, highScore, length);
    at(1, 45);
    printf(C_DGREEN " D-pad/Stick: steer   -: pause   +: quit" C_RESET);
}

static void centerText(int row, const char *colour, const char *text) {
    int col = OFF_X + (FIELD_W - (int)strlen(text)) / 2;
    at(col, row);
    printf("%s%s" C_RESET, colour, text);
}

// ---------- high score ----------
static void loadHighScore(void) {
    FILE *f = fopen(SAVE_FILE, "r");
    if (f) { if (fscanf(f, "%d", &highScore) != 1) highScore = 0; fclose(f); }
}

static void saveHighScore(void) {
    mkdir(SAVE_DIR, 0777);
    FILE *f = fopen(SAVE_FILE, "w");
    if (f) { fprintf(f, "%d\n", highScore); fclose(f); }
}

// ---------- game logic ----------
static void placeFood(void) {
    if (length >= MAX_LEN) return;
    do {
        food.x = rand() % FIELD_W;
        food.y = rand() % FIELD_H;
    } while (occupied[food.x][food.y]);
    drawCell(food, C_RED, '@');
}

static void newGame(void) {
    memset(occupied, 0, sizeof(occupied));
    length = 4; grow = 0; score = 0; queued = 0;
    dir = DIR_RIGHT; moveDelay = START_DELAY; frameCount = 0;

    consoleClear();
    drawBorder();

    // Snake starts in the middle, pointing right; body[0] is the tail.
    for (int i = 0; i < length; i++) {
        body[i].x = FIELD_W / 2 - (length - 1) + i;
        body[i].y = FIELD_H / 2;
        occupied[body[i].x][body[i].y] = true;
        drawCell(body[i], C_DGREEN, 'o');
    }
    head = length - 1;
    drawCell(body[head], C_GREEN, 'O');
    placeFood();
    drawHud();
    state = ST_PLAYING;
}

static bool isOpposite(Dir a, Dir b) {
    return (a == DIR_UP && b == DIR_DOWN) || (a == DIR_DOWN && b == DIR_UP) ||
           (a == DIR_LEFT && b == DIR_RIGHT) || (a == DIR_RIGHT && b == DIR_LEFT);
}

static void queueTurn(Dir d) {
    Dir last = queued ? queue[queued - 1] : dir;
    if (queued < 2 && d != last && !isOpposite(d, last))
        queue[queued++] = d;
}

static void gameOver(void) {
    state = ST_OVER;
    bool record = score > highScore;
    if (record) { highScore = score; saveHighScore(); }
    drawHud();
    int mid = OFF_Y + FIELD_H / 2;
    centerText(mid - 2, C_RED,   "  G A M E   O V E R  ");
    centerText(mid,     C_WHITE, record ? "  NEW HIGH SCORE!  " : "                   ");
    centerText(mid + 2, C_YELLOW, "  Press A to play again  ");
}

static void step(void) {
    if (queued) {
        dir = queue[0];
        queue[0] = queue[1];
        queued--;
    }

    Point h = body[head];
    switch (dir) {
        case DIR_UP:    h.y--; break;
        case DIR_DOWN:  h.y++; break;
        case DIR_LEFT:  h.x--; break;
        case DIR_RIGHT: h.x++; break;
    }

    // Walls are deadly
    if (h.x < 0 || h.x >= FIELD_W || h.y < 0 || h.y >= FIELD_H) { gameOver(); return; }

    bool eating = (h.x == food.x && h.y == food.y);
    if (eating) grow += 3;

    // Free the tail first (unless growing) so moving into the old tail cell is legal
    int tail = (head - length + 1 + MAX_LEN) % MAX_LEN;
    if (grow > 0) {
        grow--;
        length++;
    } else {
        occupied[body[tail].x][body[tail].y] = false;
        at(OFF_X + body[tail].x, OFF_Y + body[tail].y); putchar(' ');
    }

    if (occupied[h.x][h.y]) { gameOver(); return; }

    drawCell(body[head], C_DGREEN, 'o');       // old head becomes body
    head = (head + 1) % MAX_LEN;
    body[head] = h;
    occupied[h.x][h.y] = true;
    drawCell(h, C_GREEN, 'O');

    if (eating) {
        score += 10;
        // Speed up every 5 apples
        if ((score / 10) % 5 == 0 && moveDelay > MIN_DELAY) moveDelay--;
        placeFood();
        drawHud();
    }
}

static void drawTitle(void) {
    consoleClear();
    drawBorder();
    int mid = OFF_Y + FIELD_H / 2;
    centerText(mid - 6, C_GREEN,  " ####  #   #   ###   #  #  ##### ");
    centerText(mid - 5, C_GREEN,  "#      ##  #  #   #  # #   #     ");
    centerText(mid - 4, C_GREEN,  " ###   # # #  #####  ##    ####  ");
    centerText(mid - 3, C_GREEN,  "    #  #  ##  #   #  # #   #     ");
    centerText(mid - 2, C_GREEN,  "####   #   #  #   #  #  #  ##### ");
    char best[48];
    snprintf(best, sizeof(best), "Best score: %d", highScore);
    centerText(mid + 1, C_YELLOW, best);
    centerText(mid + 3, C_WHITE,  "Press A to start");
    centerText(mid + 5, C_DGREEN, "Eat the @ to grow. Don't hit the walls or yourself!");
    centerText(mid + 7, C_DGREEN, "+ to quit");
}

int main(int argc, char **argv) {
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);

    srand((unsigned)time(NULL));
    loadHighScore();
    state = ST_TITLE;
    drawTitle();

    while (appletMainLoop()) {
        padUpdate(&pad);
        u64 down = padGetButtonsDown(&pad);

        if (down & HidNpadButton_Plus) break;

        switch (state) {
            case ST_TITLE:
            case ST_OVER:
                if (down & HidNpadButton_A) newGame();
                break;

            case ST_PAUSED:
                if (down & (HidNpadButton_Minus | HidNpadButton_A)) {
                    centerText(OFF_Y + FIELD_H / 2, C_RESET, "            ");
                    // Repair anything the PAUSED text covered
                    for (int i = 0; i < length; i++) {
                        int idx = (head - i + MAX_LEN) % MAX_LEN;
                        drawCell(body[idx], i ? C_DGREEN : C_GREEN, i ? 'o' : 'O');
                    }
                    drawCell(food, C_RED, '@');
                    state = ST_PLAYING;
                }
                break;

            case ST_PLAYING:
                if (down & (HidNpadButton_Up    | HidNpadButton_StickLUp))    queueTurn(DIR_UP);
                if (down & (HidNpadButton_Down  | HidNpadButton_StickLDown))  queueTurn(DIR_DOWN);
                if (down & (HidNpadButton_Left  | HidNpadButton_StickLLeft))  queueTurn(DIR_LEFT);
                if (down & (HidNpadButton_Right | HidNpadButton_StickLRight)) queueTurn(DIR_RIGHT);

                if (down & HidNpadButton_Minus) {
                    state = ST_PAUSED;
                    centerText(OFF_Y + FIELD_H / 2, C_YELLOW, "   PAUSED   ");
                    break;
                }

                if (++frameCount >= moveDelay) {
                    frameCount = 0;
                    step();
                }
                break;
        }

        consoleUpdate(NULL);
    }

    consoleExit(NULL);
    return 0;
}
