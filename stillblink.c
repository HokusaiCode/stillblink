/* stillblink - a falling-block game for the Linux console.
 *
 * For the hours when the desktop is gone and all you have is a TTY. The error
 * messages on the screen come loose, fall, and become the blocks in your way.
 *
 * One file, no libraries beyond libc. Build: make
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define VERSION "0.9"
#define BW 12                   /* field, in cells of 2 x 1 characters, times the scale */
#define BH 18
#define MAXW 400
#define MAXH 150
#define KMAX 6                  /* largest scale */
#define MINW 62
#define MINH 22
#define FRAME_MS 33
#define LOCK_MS 500
#define LOCK_MOVES 15
#define FALL_MS 735             /* a step down at speed 1; speed n is n times as fast */
#define EARN_LINES 10           /* lines to clear at a higher speed before it pays */
#define TOP 10                  /* length of the score board */
#ifndef MAX_SCORE
#define MAX_SCORE 2100000000LL
#endif

/* ---- palette: 0-7 greys (also backgrounds), 8 ink, 9-14 colours, 15 white ---- */
enum { INK = 8, RED, GREEN, AMBER, BLUE, PURPLE, CYAN, WHITE };
static const unsigned char PAL[16][3] = {
	{0, 0, 0}, {34, 28, 74}, {48, 48, 50}, {75, 75, 75},
	{105, 105, 105}, {140, 140, 140}, {180, 180, 180}, {232, 232, 232},
	{14, 14, 14}, {215, 40, 40}, {0, 145, 65}, {190, 105, 0},
	{55, 100, 225}, {155, 60, 195}, {0, 125, 150}, {255, 255, 255},
};

static const unsigned char (*pal)[3] = PAL;

/* ---- screen ---- */
enum { B_V = 1, B_H, B_TL, B_TR, B_BL, B_BR, S_V, S_H, S_TL, S_TR, S_BL, S_BR, UPPER, LOWER, FULL, HAZE, MIST, DOT };
static const char *const BOX_UTF8[] = {"", "║", "═", "╔", "╗", "╚", "╝", "│", "─", "┌", "┐", "└", "┘", "▀", "▄", "█", "░", "▒", "·"};
static const char BOX_ASCII[] = " |=++++|-++++'.# ..";

typedef struct { unsigned char ch, fg, bg; } Px;
static Px scr[MAXH][MAXW], old[MAXH][MAXW];
static int W, H, bx, by, K = 1;     /* K: everything is drawn K times as large */
static int linux_tty, ascii_only, repaint = 1, term_on;
static struct termios saved_tio;
static volatile sig_atomic_t resized, quit_signal;

static char obuf[1 << 17];
static size_t olen;

static void oflush(void)
{
	size_t off = 0;
	while (off < olen) {
		ssize_t n = write(STDOUT_FILENO, obuf + off, olen - off);
		if (n < 0) {
			if (errno == EINTR || errno == EAGAIN)
				continue;
			break;
		}
		off += (size_t)n;
	}
	olen = 0;
}

static void outf(const char *fmt, ...)
{
	va_list ap;
	if (olen > sizeof obuf - 128)
		oflush();
	va_start(ap, fmt);
	int n = vsnprintf(obuf + olen, sizeof obuf - olen, fmt, ap);
	va_end(ap);
	if (n > 0)
		olen += (size_t)n;
}

/* Only async-signal-safe calls: also used from the crash handler. */
static void term_restore(void)
{
	static const char lin[] = "\033]R\033[0m\033[?7h\033[2J\033[H\033[?25h";
	static const char oth[] = "\033[0m\033[?7h\033[?1049l\033[?25h";
	if (!term_on)
		return;
	term_on = 0;
	ssize_t r = linux_tty ? write(STDOUT_FILENO, lin, sizeof lin - 1) : write(STDOUT_FILENO, oth, sizeof oth - 1);
	(void)r;
	tcsetattr(STDIN_FILENO, TCSANOW, &saved_tio);
}

static void on_crash(int sig)
{
	term_restore();
	signal(sig, SIG_DFL);
	raise(sig);
}

static void on_quit(int sig) { quit_signal = sig; }
static void on_winch(int sig) { (void)sig; resized = 1; }

static int measure(void)
{
	struct winsize ws;
	W = 80; H = 25;
	if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col && ws.ws_row) {
		W = ws.ws_col; H = ws.ws_row;
	}
	if (W > MAXW) W = MAXW;
	if (H > MAXH) H = MAXH;
	for (K = KMAX; K > 1 && (H < BH * K + 4 || W < 4 * BW * K + 14); K--)
		;
	bx = (W - 2 * BW * K) / 2;
	by = (H - BH * K) / 2;
	repaint = 1;
	return W >= MINW && H >= MINH;
}

static void term_setup(void)
{
	struct termios t = saved_tio;
	struct sigaction sa;

	t.c_iflag &= (tcflag_t)~(ICRNL | IXON | BRKINT);
	t.c_lflag &= (tcflag_t)~(ICANON | ECHO | ISIG | IEXTEN);
	t.c_cc[VMIN] = 0;
	t.c_cc[VTIME] = 0;

	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_quit;
	sigaction(SIGINT, &sa, NULL); sigaction(SIGTERM, &sa, NULL); sigaction(SIGHUP, &sa, NULL);
	sa.sa_handler = on_winch;
	sigaction(SIGWINCH, &sa, NULL);
	sa.sa_handler = on_crash;
	sigaction(SIGSEGV, &sa, NULL); sigaction(SIGABRT, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
	sigaction(SIGFPE, &sa, NULL); sigaction(SIGILL, &sa, NULL);

	tcsetattr(STDIN_FILENO, TCSANOW, &t);
	term_on = 1;
	atexit(term_restore);
	if (linux_tty)
		for (int i = 0; i < 16; i++)
			outf("\033]P%X%02X%02X%02X", i, PAL[i][0], PAL[i][1], PAL[i][2]);
	else
		outf("\033[?1049h");
	outf("\033[?25l\033[?7l");
	oflush();
}

static void sgr(int fg, int bg)
{
	if (linux_tty)
		outf(fg > 7 ? "\033[0;1;3%d;4%dm" : "\033[0;3%d;4%dm", fg & 7, bg & 7);
	else
		outf("\033[0;38;2;%d;%d;%d;48;2;%d;%d;%dm", pal[fg][0], pal[fg][1], pal[fg][2],
		     pal[bg][0], pal[bg][1], pal[bg][2]);
}

static void present(void)
{
	int fg = -1, bg = -1, cx = -1, cy = -1;
	if (repaint) {
		outf("\033[0m\033[2J");
		memset(old, 0xff, sizeof old);
		repaint = 0;
	}
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			Px *p = &scr[y][x];
			if (!memcmp(p, &old[y][x], sizeof *p))
				continue;
			if (cx != x || cy != y)
				outf("\033[%d;%dH", y + 1, x + 1);
			if (p->fg != fg || p->bg != bg)
				sgr(fg = p->fg, bg = p->bg);
			if (p->ch >= 32)
				outf("%c", p->ch);
			else if (ascii_only)
				outf("%c", BOX_ASCII[p->ch]);
			else
				outf("%s", BOX_UTF8[p->ch]);
			old[y][x] = *p;
			cx = x + 1; cy = y;
		}
	oflush();
}

static void wipe(void)
{
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++)
			scr[y][x] = (Px){' ', 7, 0};
}

static void put(int x, int y, int ch, int fg, int bg)      /* bg < 0 keeps the background */
{
	if (x < 0 || y < 0 || x >= W || y >= H)
		return;
	scr[y][x].ch = (unsigned char)ch;
	scr[y][x].fg = (unsigned char)fg;
	if (bg >= 0)
		scr[y][x].bg = (unsigned char)bg;
}

static void text(int x, int y, int fg, const char *s)
{
	for (; *s; s++)
		put(x++, y, *s, fg, -1);
}

static void centre(int y, int fg, const char *s) { text((W - (int)strlen(s)) / 2, y, fg, s); }

static void box(int x, int y, int w, int h, int single, int fg, const char *title)
{
	int o = single ? S_V - B_V : 0;
	for (int j = 0; j < h; j++) {
		put(x - 1, y + j, B_V + o, fg, -1);
		put(x + w, y + j, B_V + o, fg, -1);
	}
	for (int i = 0; i < w; i++) {
		put(x + i, y - 1, B_H + o, fg, -1);
		put(x + i, y + h, B_H + o, fg, -1);
	}
	put(x - 1, y - 1, B_TL + o, fg, -1); put(x + w, y - 1, B_TR + o, fg, -1);
	put(x - 1, y + h, B_BL + o, fg, -1); put(x + w, y + h, B_BR + o, fg, -1);
	if (title) {
		int n = (int)strlen(title), tx = x + (w - n) / 2;
		put(tx - 1, y - 1, ' ', fg, -1); put(tx + n, y - 1, ' ', fg, -1);
		text(tx, y - 1, WHITE, title);
	}
}

/* ---- time, chance ---- */
static int64_t now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static uint32_t rng_state = 1;
static uint32_t rnd(uint32_t n)
{
	rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
	return rng_state % n;
}
static float rndf(float a, float b) { return a + (b - a) * (float)rnd(10000) / 10000.0f; }

/* ---- keys ---- */
enum { K_NONE, K_LEFT, K_RIGHT, K_DOWN, K_DROP, K_CW, K_CCW, K_HOLD, K_SLOWER, K_FASTER, K_PAUSE, K_REDRAW, K_ENTER, K_ESC, K_QUIT, K_OTHER };

static unsigned char kbuf[64];
static int klen;

static void eat(int n) { klen -= n; memmove(kbuf, kbuf + n, (size_t)klen); }

/* Next key, waiting at most ms. A lone ESC is told from an arrow key by a short wait. */
static int get_key(int ms)
{
	int64_t end = now_ms() + ms;
	for (;;) {
		if (quit_signal)
			return K_QUIT;
		if (klen && !(kbuf[0] == 27 && klen < 3)) {
			int c = kbuf[0];
			if (c == 27 && (kbuf[1] == '[' || kbuf[1] == 'O')) {
				int n = 2;
				while (n < klen && (kbuf[n] < 0x40 || (n == 2 && kbuf[n] == '[')))
					n++;
				if (n == klen) { klen = 0; return K_OTHER; }
				c = kbuf[n];
				int plain = n == 2;
				eat(n + 1);
				if (plain)
					switch (c) {
					case 'A': return K_CW;
					case 'B': return K_DOWN;
					case 'C': return K_RIGHT;
					case 'D': return K_LEFT;
					}
				return K_OTHER;
			}
			eat(1);
			switch (c) {
			case 'a': case 'A': return K_LEFT;
			case 'd': case 'D': return K_RIGHT;
			case 's': case 'S': return K_DOWN;
			case 'w': case 'W': case 'e': case 'E': return K_CW;
			case 'q': case 'Q': return K_CCW;
			case 'f': case 'F': case ' ': return K_DROP;
			case 'h': case 'H': return K_HOLD;
			case '-': case '_': return K_SLOWER;
			case '+': case '=': return K_FASTER;
			case 'p': case 'P': return K_PAUSE;
			case 'r': case 'R': case 12: return K_REDRAW;
			case '\r': case '\n': return K_ENTER;
			case 27: return K_ESC;
			case 3: return K_QUIT;
			}
			return K_OTHER;
		}
		int64_t left = end - now_ms();
		int partial = klen > 0;
		struct pollfd p = {STDIN_FILENO, POLLIN, 0};
		int r = poll(&p, 1, partial ? 40 : left > 0 ? (int)left : 0);
		if (r > 0) {
			ssize_t n = read(STDIN_FILENO, kbuf + klen, sizeof kbuf - (size_t)klen);
			if (n > 0) { klen += (int)n; continue; }
			if (n == 0 || (errno != EINTR && errno != EAGAIN))
				return K_QUIT;                  /* the terminal is gone */
		} else if (partial && r == 0) {
			eat(1);                                 /* keep what was typed after it */
			return K_ESC;
		}
		if (left <= 0 && !klen)
			return K_NONE;
	}
}

/* ---- made-up trouble ---- */
typedef struct { char ch[MAXW]; unsigned char fg[MAXW]; int n; } Line;

static void lput(Line *l, int fg, const char *fmt, ...)
{
	char b[160];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(b, sizeof b, fmt, ap);
	va_end(ap);
	for (char *s = b; *s && l->n < MAXW; s++) {
		l->ch[l->n] = *s;
		l->fg[l->n++] = (unsigned char)fg;
	}
}

#define PICK(a) ((a)[rnd(sizeof(a) / sizeof *(a))])

/* One line of trouble. Plain characters take the colour `base`. */
static void trouble(Line *l, int base)
{
	static const char *const units[] = {"sddm.service", "NetworkManager", "Bluetooth", "graphical.target", "dbus.socket",
		"Load Kernel Modules", "Local File Systems", "Sound Card", "Swap", "User Manager"};
	static const char *const paths[] = {"/home", "/boot", "/usr", "/var", "/etc/fstab", "/dev/sda2", "/lib/modules"};
	static const char *const disks[] = {"sda1", "sdb2", "nvme0n1p2", "dm-0", "md127"};
	static const char *const mods[] = {"nvidia", "i915", "amdgpu", "vboxdrv", "bridge", "fuse", "zfs"};
	static const char *const progs[] = {"sddm", "Xorg", "sway", "plasmashell", "systemd", "pacman", "kwin"};
	static const char *const srcs[] = {"mm/slub.c", "fs/inode.c", "kernel/sched.c", "fs/buffer.c"};
	switch (rnd(14)) {
	case 0: case 1:
		lput(l, RED, "[FAILED]"); lput(l, base, " Failed to start %s", PICK(units)); break;
	case 2:
		lput(l, RED, "[FAILED]"); lput(l, base, " to mount "); lput(l, BLUE, "%s", PICK(paths)); break;
	case 3:
		lput(l, PURPLE, "[DEPEND]"); lput(l, base, " Dependency failed: %s", PICK(units)); break;
	case 4:
		lput(l, GREEN, "WARNING:"); lput(l, base, " %s missing in initramfs", PICK(mods)); break;
	case 5:
		lput(l, GREEN, "WARNING:"); lput(l, base, " CPU: %u PID: %u at ", rnd(16), 100 + rnd(9000)); lput(l, BLUE, "%s", PICK(srcs)); break;
	case 6:
		lput(l, BLUE, "%s", PICK(disks)); lput(l, RED, " I/O error"); lput(l, base, ", sector "); lput(l, CYAN, "%u", rnd(9999999)); break;
	case 7:
		lput(l, base, "kernel "); lput(l, AMBER, "BUG"); lput(l, base, " at "); lput(l, BLUE, "%s", PICK(srcs)); lput(l, CYAN, ":%u!", 10 + rnd(4000)); break;
	case 8:
		lput(l, base, "%s[%u]: ", PICK(progs), 100 + rnd(9000)); lput(l, AMBER, "segfault"); lput(l, CYAN, " at %x", rnd(0xffffff)); break;
	case 9:
		lput(l, AMBER, "error:"); lput(l, base, " %s: ", PICK(mods)); lput(l, RED, "no such device"); break;
	case 10:
		lput(l, base, "EXT4-fs "); lput(l, AMBER, "error"); lput(l, base, " (%s): bad superblock", PICK(disks)); break;
	case 11:
		lput(l, base, "%s[%u]: ", PICK(progs), 100 + rnd(9000)); lput(l, PURPLE, "core dumped"); break;
	case 12:
		lput(l, base, "modprobe: "); lput(l, RED, "FATAL:"); lput(l, base, " %s not found", PICK(mods)); break;
	default:
		lput(l, base, "RIP: "); lput(l, CYAN, "0010:%08x", rnd(0x7fffffff)); lput(l, AMBER, " Oops: %04u", rnd(32)); break;
	}
}

/* ---- scores: one line each, "score date", best first ---- */
typedef struct { long long score; char date[12]; } Entry;
static Entry board[TOP + 1];
static int nboard;
static long long score;

static int score_path(char *out, size_t n, int make)
{
	const char *state = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
	int r;
	if (state && *state == '/')
		r = snprintf(out, n, "%s/stillblink/scores", state);
	else if (home && *home == '/')
		r = snprintf(out, n, "%s/.local/state/stillblink/scores", home);
	else
		return 0;
	if (r < 0 || (size_t)r >= n)
		return 0;
	if (make)
		for (char *p = out + 1; *p; p++)
			if (*p == '/') {
				*p = 0;
				mkdir(out, 0700);
				*p = '/';
			}
	return 1;
}

static int insert_score(Entry *b, int n, Entry e)       /* returns the new count */
{
	int i = n;
	while (i > 0 && b[i - 1].score < e.score)
		i--;
	if (i >= TOP)
		return n;
	if (n == TOP)
		n--;
	memmove(b + i + 1, b + i, (size_t)(n - i) * sizeof *b);
	b[i] = e;
	return n + 1;
}

static Entry this_game(void)
{
	Entry e = {.score = score};
	time_t t = time(NULL);
	struct tm *tm = localtime(&t);
	if (!tm || !strftime(e.date, sizeof e.date, "%Y-%m-%d", tm))
		strcpy(e.date, "-");
	return e;
}

static void load_scores(void)
{
	char path[4096], line[128];
	FILE *f;
	nboard = 0;
	if (!score_path(path, sizeof path, 0) || !(f = fopen(path, "re")))
		return;
	while (fgets(line, sizeof line, f)) {
		Entry e = {0};
		if (sscanf(line, "%lld %11s", &e.score, e.date) == 2 && e.score > 0 && e.score <= MAX_SCORE)
			nboard = insert_score(board, nboard, e);
	}
	fclose(f);
}

/* A rescue system may be read-only: then the score is simply not kept. */
static int save_score(void)
{
	char path[4096], tmp[4128];
	FILE *f;
	if (!score)
		return 1;
	load_scores();                                      /* another console may have played too */
	nboard = insert_score(board, nboard, this_game());
	if (!score_path(path, sizeof path, 1))
		return 0;
	snprintf(tmp, sizeof tmp, "%s.%d", path, (int)getpid());
	if (!(f = fopen(tmp, "we")))
		return 0;
	for (int i = 0; i < nboard; i++)
		fprintf(f, "%lld %s\n", board[i].score, board[i].date);
	int bad = ferror(f);
	bad |= fclose(f) != 0;
	if (bad || rename(tmp, path)) {
		unlink(tmp);
		return 0;
	}
	return 1;
}

static void print_scores(void)
{
	if (!nboard)
		puts("no scores yet.");
	for (int i = 0; i < nboard; i++)
		printf("%3d  %10lld  %s\n", i + 1, board[i].score, board[i].date);
}

/* ---- field ---- */
enum { EMPTY, METAL, ERROR };
typedef struct { unsigned char kind, phase, bg, row; } Cell;
static Cell field[BH][BW];
static Line rubble[BH][KMAX];                       /* the text on the error blocks, K lines to a row */

typedef struct { signed char x, y; } Pt;
static const struct { int n; Pt c[4]; } SHAPES[7] = {
	{4, {{0, 1}, {1, 1}, {2, 1}, {3, 1}}}, {2, {{0, 0}, {1, 0}, {0, 1}, {1, 1}}},
	{3, {{1, 0}, {0, 1}, {1, 1}, {2, 1}}}, {3, {{0, 0}, {0, 1}, {1, 1}, {2, 1}}},
	{3, {{2, 0}, {0, 1}, {1, 1}, {2, 1}}}, {3, {{1, 0}, {2, 0}, {0, 1}, {1, 1}}},
	{3, {{0, 0}, {1, 0}, {1, 1}, {2, 1}}},
};
typedef struct { int kind, x, y; Pt c[4]; } Piece;

static Piece cur;
static int next_kind, held, hold_used, level;
static int speed = 1, paid = 1, earned;             /* paid: the speed that sets the points */
/* Points a line. At a piece a second, 2100000000 takes 12 hours at speed 9, 7 at speed 10. */
static const int POINTS[11] = {0, 1, 4, 20, 85, 380, 1700, 7500, 33000, 146000, 250000};
#define DROP_BONUS 2            /* lines cleared by a drop pay this much more */
#define ERROR_BONUS 100          /* a line with any error block in it pays this times the difficulty as much */
static const unsigned char HEAT[11] = {0, BLUE, BLUE, CYAN, CYAN, GREEN, AMBER, AMBER, RED, PURPLE, WHITE};
static int bag[7], bag_n;
static int64_t fall_at, lock_at;
static int lock_moves;
static const char *message = "";
static int message_age;

#define BLINK 42                /* frames a spent cherry blinks for */
static int spending = BLINK;
typedef struct { float x, y, vx, vy; int age, life; unsigned char ch, fg; } Dust;
static Dust dust[4000];
static int ndust;

static void say(const char *s) { message = s; message_age = 0; }

static int draw_bag(void)
{
	if (!bag_n)
		for (; bag_n < 7; bag_n++)
			bag[bag_n] = bag_n;
	int i = (int)rnd((uint32_t)bag_n), k = bag[i];
	bag[i] = bag[--bag_n];
	return k;
}

static int fits(const Piece *p)
{
	for (int i = 0; i < 4; i++) {
		int x = p->x + p->c[i].x, y = p->y + p->c[i].y;
		if (x < 0 || x >= BW || y >= BH || (y >= 0 && field[y][x].kind))
			return 0;
	}
	return 1;
}

/* Difficulty n: more layers, and holes that line up less and less. */
static void pile_errors(void)
{
	static const int layers[11] = {0, 2, 3, 4, 5, 6, 8, 9, 10, 12, 13};
	int well = (int)rnd(BW);
	memset(field, 0, sizeof field);
	for (int y = BH - layers[level]; y < BH; y++) {
		int holes[BW] = {0};
		for (int j = 0; j < KMAX; j++) {
			Line *l = &rubble[y][j];
			l->n = 0;
			while (l->n < 2 * BW * KMAX) {
				if (l->n) lput(l, INK, " ");
				trouble(l, INK);
			}
		}
		if ((int)rnd(10) < level)
			well = (int)rnd(BW);
		holes[well] = 1;
		for (int extra = (int)rnd((uint32_t)(1 + (level + 2) / 3)); extra > 0; extra--)
			holes[rnd(BW)] = 1;
		if (y < BH - layers[level] + 2)                     /* ragged top */
			for (int i = 0; i < 3; i++)
				holes[rnd(BW)] = 1;
		for (int x = 0; x < BW; x++)
			if (!holes[x]) {
				Cell *c = &field[y][x];
				c->kind = ERROR;
				c->bg = (x / 3 + y) % 2 ? 7 : 6;
				c->row = (unsigned char)y;
			}
	}
}

/* ---- drawing ---- */
static const unsigned char SHINE[8] = {3, 4, 5, 6, 7, 6, 5, 4}, DULL[8] = {2, 3, 3, 4, 5, 4, 3, 3};

/* Character i, j of the cell in column x. */
static Px cell_px(const Cell *c, int x, int i, int j)
{
	if (c->kind == ERROR) {
		const Line *l = &rubble[c->row][j];
		int at = 2 * K * x + i;
		return (Px){(unsigned char)l->ch[at], l->fg[at], c->bg};
	}
	return (Px){' ', 7, DULL[(c->phase + (i + 2 * j) / K) & 7]};
}

static void draw_field(void)
{
	for (int y = 0; y < BH; y++)
		for (int x = 0; x < BW; x++)
			for (int j = 0; j < K && field[y][x].kind; j++)
				for (int i = 0; i < 2 * K; i++) {
					Px p = cell_px(&field[y][x], x, i, j);
					put(bx + 2 * K * x + i, by + K * y + j, p.ch, p.fg, p.bg);
				}
}

/* A shape with light running over it. x, y: screen position of its cell 0, 0. */
static void draw_shape(const Pt *c, int x, int y, int64_t t, const unsigned char *shade)
{
	for (int n = 0; n < 4; n++)
		for (int j = 0; j < K; j++)
			for (int i = 0; i < 2 * K; i++) {
				int px = 2 * K * c[n].x + i, py = K * c[n].y + j;
				if (y + py >= by)
					put(x + px, y + py, ' ', 7, shade[((px + 2 * py + 64 * K - (int)(t * K / 80 % (8 * K))) / K) & 7]);
			}
}

/* In the middle of w characters. */
static void draw_kind(int kind, int x, int y, int w, int64_t t, int dim)
{
	draw_shape(SHAPES[kind].c, x + w / 2 - K * SHAPES[kind].n, y, t, dim ? DULL : SHINE);
}

/* ---- drawn lettering: five pixels high, two pixels to a character ---- */
static const struct { char c; const char *row; } LETTERS[] = {
	{'A', ".##. #..# #### #..# #..#"}, {'B', "###. #..# ###. #..# ###."}, {'C', ".### #... #... #... .###"},
	{'D', "###. #..# #..# #..# ###."}, {'E', "### #.. ##. #.. ###"}, {'F', "### #.. ##. #.. #.."},
	{'G', ".### #... #.## #..# .###"}, {'H', "#..# #..# #### #..# #..#"}, {'I', "# # # # #"},
	{'J', "..# ..# ..# #.# .#."}, {'K', "#..# #.#. ##.. #.#. #..#"}, {'L', "#.. #.. #.. #.. ###"},
	{'M', "#...# ##.## #.#.# #...# #...#"}, {'N', "#..# ##.# #.## #..# #..#"}, {'O', ".##. #..# #..# #..# .##."},
	{'P', "###. #..# ###. #... #..."}, {'Q', ".##. #..# #..# #.#. .#.#"}, {'R', "###. #..# ###. #.#. #..#"},
	{'S', ".### #... .##. ...# ###."}, {'T', "### .#. .#. .#. .#."}, {'U', "#..# #..# #..# #..# .##."},
	{'V', "#...# #...# .#.#. .#.#. ..#.."}, {'W', "#...# #...# #.#.# ##.## #...#"}, {'X', "#.# #.# .#. #.# #.#"},
	{'Y', "#.# #.# .#. .#. .#."}, {'Z', "#### ..#. .#.. #... ####"},
	{'0', "### #.# #.# #.# ###"}, {'1', ".#. ##. .#. .#. ###"}, {'2', "### ..# ### #.. ###"}, {'3', "### ..# .## ..# ###"},
	{'4', "#.# #.# ### ..# ..#"}, {'5', "### #.. ### ..# ###"}, {'6', "### #.. ### #.# ###"}, {'7', "### ..# ..# .#. .#."},
	{'8', "### #.# ### #.# ###"}, {'9', "### #.# ### ..# ###"}, {'.', ". . . . #"}, {',', ".. .. .. .# #."},
	{'?', "### ..# .#. ... .#."}, {'+', "... .#. ### .#. ..."}, {'-', "... ... ### ... ..."}, {'(', ".# #. #. #. .#"},
	{')', "#. .# .# .# #."}, {':', ". # . # ."}, {' ', ".. .. .. .. .."},
};

static const char *letter(char c, int *w)
{
	const char *row = LETTERS[sizeof LETTERS / sizeof *LETTERS - 1].row;
	if (c >= 'a' && c <= 'z') c = (char)(c - 32);
	for (size_t i = 0; i < sizeof LETTERS / sizeof *LETTERS; i++)
		if (LETTERS[i].c == c) row = LETTERS[i].row;
	*w = (int)strcspn(row, " ");
	return row;
}

static int drawn_width(const char *s, int k)
{
	int n = 0, w;
	for (; *s; s++) { letter(*s, &w); n += w + 1; }
	return n ? (n - 1) * k : 0;
}

/* Three rows high at size 1, five at size 2. The top edge catches the light. */
static void draw_text(int x, int y, int k, int top, int fg, const char *s)
{
	for (; *s; s++) {
		int w;
		const char *g = letter(*s, &w);
		for (int j = 0; j < (5 * k + 1) / 2; j++)
			for (int i = 0; i < (w + (s[1] != 0)) * k; i++) {
				int c = i / k, a = 2 * j / k, b = (2 * j + 1) / k;
				int up = c < w && g[a * (w + 1) + c] == '#', low = c < w && b < 5 && g[b * (w + 1) + c] == '#';
				put(x + i, y + j, up && low ? FULL : up ? UPPER : low ? LOWER : ' ', j < k ? top : fg, 0);
			}
		x += (w + 1) * k;
	}
}

static void plain(int x, int y, int fg, const char *s)
{
	for (; *s; s++)
		put(x++, y, *s, fg, 0);
}

/* Centred, drawn if it fits into w characters, else in the console font. Returns the rows used. */
static int headline(int y, int w, int top, int fg, const char *s)
{
	int n = drawn_width(s, 1);
	if (K > 1 && !ascii_only && n <= w) {
		draw_text((W - n) / 2, y, 1, top, fg, s);
		return 3;
	}
	plain((W - (int)strlen(s)) / 2, y, fg, s);
	return 1;
}

static void clear_box(int x, int y, int w, int h)
{
	for (int j = 0; j < h; j++)
		for (int i = 0; i < w; i++)
			put(x + i, y + j, ' ', 7, 0);
}

/* ---- space: three depths of stars that fall past faster as the game does ---- */
typedef struct { float x, y; unsigned char depth, fg, beat; } Star;   /* x, y: 0 to 1 */
static Star stars[1000];
static float flight = .4f;
static struct { float x, y; int age; } comet = {0, 0, 99};
static unsigned beat;

static int nstars(void) { int n = W * H / 30; return n < 1000 ? n : 1000; }

static void make_stars(void)
{
	static const unsigned char tint[8] = {7, 7, 6, 7, BLUE, 7, AMBER, WHITE};
	for (int i = 0; i < 1000; i++) {
		int d = i % 7 < 4 ? 0 : i % 7 < 6 ? 1 : 2;
		stars[i] = (Star){rndf(0, 1), rndf(0, 1), (unsigned char)d,
			(unsigned char)(d == 2 ? tint[rnd(8)] : d ? 5 : 3), (unsigned char)rnd(256)};
	}
}

static void step_space(void)
{
	static const float pace[3] = {.012f, .035f, .09f};
	flight += (.4f + .06f * (float)(speed * speed) - flight) * .05f;
	for (int i = 0; i < nstars(); i++) {
		stars[i].y += pace[stars[i].depth] * flight / (float)H;
		if (stars[i].y >= 1) { stars[i].y -= 1; stars[i].x = rndf(0, 1); }
	}
	beat++;
	if (comet.age < 40) {
		comet.age++; comet.x += 1.9f; comet.y += .5f;
	} else if (rnd(400) == 0) {
		comet.age = 0; comet.x = rndf(0, (float)W * .8f); comet.y = rndf(0, (float)H * .4f);
	}
}

static void draw_space(void)
{
	for (int y = 0; y < H; y++)                         /* a band of nebula */
		for (int x = 0; x < W; x++) {
			float u = (float)x * .5f, v = (float)y, m = sinf(u * .043f + v * .031f) + sinf(v * .11f - u * .027f + 1.3f)
				+ .6f * sinf(u * .13f + sinf(v * .09f) * 2) + .4f * sinf(v * .31f + u * .21f);
			if (m > .75f)
				put(x, y, m > 1.25f && m < 1.6f ? MIST : HAZE, m < 1.6f ? 1 : u + v < (float)(W / 2 + H) / 2 ? PURPLE : BLUE, 0);
		}
	for (int i = 0; i < nstars(); i++) {
		Star *p = &stars[i];
		int x = (int)(p->x * (float)W), y = (int)(p->y * (float)H), fg = p->fg;
		int inside = x >= bx && x < bx + 2 * BW * K && y >= by && y < by + BH * K;
		if (inside && p->depth) continue;               /* only faint ones behind the blocks */
		if ((beat / 4 + p->beat) % 64 < 3) fg = p->depth ? WHITE : 5;
		put(x, y, p->depth == 2 ? flight > 3 ? '|' : (p->beat & 3) ? '*' : '+' : p->depth && flight > 4.5f ? ':' : p->depth ? '.' : DOT,
		    inside ? 2 : fg, 0);
		if (p->depth == 2 && flight > 5)
			put(x, y - 1, '|', 4, 0);
	}
	for (int i = 0; i < 9 && comet.age < 40; i++)
		put((int)(comet.x - 1.9f * (float)i), (int)(comet.y - .5f * (float)i), i ? '-' : '*', i ? 7 - i * 6 / 9 : WHITE, 0);
	for (int y = 0; y < BH * K; y++)                    /* the field itself stays clear */
		for (int x = 0; x < 2 * BW * K; x++)
			if (scr[by + y][bx + x].fg != 2)
				put(bx + x, by + y, ' ', 7, 0);
}

static void draw_dust(void)
{
	for (int i = 0; i < ndust; i++) {
		Dust *d = &dust[i];
		int left = d->life - d->age;
		put((int)(d->x + 0.5f), (int)(d->y + 0.5f), d->ch, left > 12 ? d->fg : 1 + left / 4, -1);
	}
}

static void step_dust(void)
{
	step_space();
	if (spending < BLINK) spending++;
	int n = 0;
	for (int i = 0; i < ndust; i++) {
		Dust d = dust[i];
		d.x += d.vx; d.y += d.vy; d.vy += 0.028f * (float)K;
		if (++d.age < d.life && d.y < (float)H)
			dust[n++] = d;
	}
	ndust = n;
}

static void burst(int row, int x, float push)
{
	Cell *c = &field[row][x];
	for (int n = 0; n < 2 * K * K && c->kind; n++) {
		if (ndust == (int)(sizeof dust / sizeof *dust))
			return;
		int i = n % (2 * K), j = n / (2 * K);
		Px p = cell_px(c, x, i, j);
		if (K > 1 && (c->kind == ERROR ? p.ch == ' ' : rnd(3) > 0))
			continue;
		Dust *d = &dust[ndust++];
		int ch = c->kind == ERROR ? p.ch : "*+'."[rnd(4)];
		d->x = (float)(bx + 2 * K * x + i); d->y = (float)(by + K * row + j);
		d->vx = (push + rndf(-.35f, .35f)) * (float)K; d->vy = rndf(-.75f, -.1f) * (float)K;
		d->age = 0; d->life = 26 + (int)rnd(26);
		d->ch = (unsigned char)(ch == ' ' ? '.' : ch);
		d->fg = c->kind == ERROR ? (p.fg == INK ? 7 : p.fg) : 6;
	}
}

/* ---- pixels over the picture: two to a character, NONE lets it show through ---- */
#define NONE 255
static unsigned char pix[2 * MAXH][MAXW], ink[2 * MAXH][MAXW];

static const struct { char c; const char *row[8]; } FONT[] = {
	{'Y', {"#...#", "#...#", ".#.#.", "..#..", "..#..", "..#.."}},
	{'a', {"....", "....", ".###", "#..#", "#..#", ".###"}}, {'c', {"....", "....", ".###", "#...", "#...", ".###"}},
	{'d', {"...#", "...#", ".###", "#..#", "#..#", ".###"}}, {'e', {"....", "....", ".##.", "####", "#...", ".###"}},
	{'h', {"#...", "#...", "###.", "#..#", "#..#", "#..#"}}, {'i', {"#", ".", "#", "#", "#", "#"}},
	{'m', {".....", ".....", "####.", "#.#.#", "#.#.#", "#.#.#"}}, {'n', {"....", "....", "###.", "#..#", "#..#", "#..#"}},
	{'o', {"....", "....", ".##.", "#..#", "#..#", ".##."}}, {'r', {"...", "...", "#.#", "##.", "#..", "#.."}},
	{'s', {"....", "....", ".###", "##..", "..##", "###."}}, {'t', {".#.", ".#.", "###", ".#.", ".#.", ".##"}},
	{'u', {"....", "....", "#..#", "#..#", "#..#", ".###"}}, {'v', {".....", ".....", "#...#", "#...#", ".#.#.", "..#.."}},
	{'w', {".....", ".....", "#...#", "#.#.#", "#.#.#", ".#.#."}},
	{'y', {"....", "....", "#..#", "#..#", "#..#", ".###", "...#", ".##."}}, {',', {"..", "..", "..", "..", "..", ".#", "#."}},
	{'S', {".###", "#...", ".##.", "...#", "...#", "###."}}, {'C', {".###", "#...", "#...", "#...", "#...", ".###"}},
	{'!', {"#", "#", "#", "#", ".", "#"}}, {' ', {"..", "..", "..", "..", "..", ".."}},
};
static void dot(int x, int y, int c)
{
	if (x >= 0 && y >= 0 && x < W && y < 2 * H)
		pix[y][x] = (unsigned char)c;
}

static const char *const *glyph(char c)
{
	for (size_t i = 0; i < sizeof FONT / sizeof *FONT; i++)
		if (FONT[i].c == c)
			return FONT[i].row;
	return NULL;
}

static int word_width(const char *s)
{
	int n = -1;
	for (; *s; s++)
		n += (int)strlen(glyph(*s)[0]) + 1;
	return n;
}

static void ink_word(const char *s, int x, int y, int k)
{
	for (; *s; s++) {
		const char *const *g = glyph(*s);
		int w = (int)strlen(g[0]);
		for (int r = 0; r < 8 && g[r]; r++)
			for (int c = 0; c < w * k; c++)
				for (int j = 0; j < k; j++) {
					int py = y + r * k + j, px = x + c;
					if (g[r][c / k] == '#' && px >= 0 && px < W && py >= 0 && py < 2 * H)
						ink[py][px] = 1;
				}
		x += (w + 1) * k;
	}
}

static void lay_over(void)
{
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			int a = pix[2 * y][x], b = pix[2 * y + 1][x], under = scr[y][x].bg;
			if (a == NONE && b == NONE)
				continue;
			if (a == NONE) a = under;
			if (b == NONE) b = under;
			if (a == b)
				put(x, y, a > 7 ? FULL : ' ', a, a > 7 ? 0 : a);
			else if (b > 7)
				put(x, y, LOWER, b, a > 7 ? 5 : a);
			else
				put(x, y, UPPER, a, b);
		}
}

/* ---- cherries: one is spent each time the blocks reach the top ---- */
#define CHERRIES 3
static int cherries = CHERRIES, crashed;
/* A red pixel and a green one never share a character: only greys can be a background. */
static const char *const BIG_CHERRY[8] = {"......g..", "....ggg..", "...g..g..", ".rrg..g..", "r7rr.rrr.", "rrrrr7rrr", ".rr.rrrrr", ".....rrr."};
static const char *const SMALL_CHERRY[6] = {"....g..", "...ggg.", "..g..g.", "rrg.rgr", "7rr.7rr", "rrr.rrr"};

/* Bottom left, small, under the panels (from row `bottom` on). The one just spent blinks out. */
static void draw_cherries(int bottom)
{
	int big = K > 1 && bottom + 5 <= H, w = big ? 9 : 7, h = big ? 8 : 6, gap = big ? 2 : 1;
	int shown = cherries + (spending < BLINK && spending / 6 % 2 == 0);
	int picture = bottom + h / 2 <= H && 1 + 3 * (w + gap) <= bx;
	memset(pix, NONE, sizeof pix);
	for (int i = 0; i < shown; i++) {
		int x0 = 1 + big + i * (w + gap), y0 = 2 * H - h - (big ? 2 : 0);
		if (!picture) {
			plain(1 + 3 * i, H - 1, RED, "o");
			continue;
		}
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++) {
				char c = (big ? BIG_CHERRY : SMALL_CHERRY)[y][x];
				if (c != '.')
					dot(x0 + x, y0 + y, c == 'r' ? RED : c == 'g' ? GREEN : 7);
			}
	}
	if (picture)
		lay_over();
}

static const char *const HELP[10][2] = {{"A D", "move"}, {"S", "down"}, {"W E", "turn right"}, {"Q", "turn left"},
	{"F", "drop"}, {"H", "hold"}, {"- +", "speed"}, {"P", "pause"}, {"R", "redraw"}, {"ESC", "leave"}};

/* The panels with drawn lettering. */
static void big_panels(int64_t t, int w)
{
	char b[32];
	int h = 4 * K > 5 + 2 * K ? 4 * K : 5 + 2 * K, lx = bx - 5 - w, rx = bx + 2 * BW * K + 5, y = by + 1;
	long long best = nboard && board[0].score > score ? board[0].score : score;

	clear_box(lx, y, w, h); box(lx, y, w, h, 1, PURPLE, NULL);
	draw_text(lx + 1, y, 1, WHITE, PURPLE, "HOLD");
	if (held >= 0)
		draw_kind(held, lx, y + h - 2 * K - (K > 2), w, t, hold_used);
	clear_box(rx, y, w, h); box(rx, y, w, h, 1, CYAN, NULL);
	draw_text(rx + 1, y, 1, WHITE, CYAN, "NEXT");
	draw_kind(next_kind, rx, y + h - 2 * K - (K > 2), w, t, 0);

	y += h + 2;
	for (int i = 0; i < 10; i++) {
		draw_text(rx, y + 3 * i, 1, CYAN, CYAN, HELP[i][0]);
		draw_text(rx + 16, y + 3 * i, 1, 7, 5, i == 2 ? "turn +" : i == 3 ? "turn -" : HELP[i][1]);
	}

	clear_box(lx, y, w, 13); box(lx, y, w, 13, 1, AMBER, NULL);
	draw_text(lx + 1, y, 1, WHITE, AMBER, "SCORE");
	snprintf(b, sizeof b, "%lld", score);
	int k = drawn_width(b, 2) <= w - 2 ? 2 : 1;
	draw_text(lx + w - 1 - drawn_width(b, k), y + (k == 2 ? 4 : 5), k, WHITE, 7, b);
	snprintf(b, sizeof b, "%lld", best);
	if (drawn_width(b, 1) + 22 <= w)
		draw_text(lx + 1, y + 10, 1, 5, 4, "BEST");
	draw_text(lx + w - 1 - drawn_width(b, 1), y + 10, 1, 6, 5, b);

	y += 15;
	snprintf(b, sizeof b, "SPEED %d", speed);
	draw_text(lx, y, 1, WHITE, HEAT[speed], b);
	for (int i = 0; i < 10; i++)
		for (int j = 0; j < w / 10; j++)
			put(lx + i * (w / 10) + j, y + 3, j == w / 10 - 1 ? ' ' : i < speed ? FULL : HAZE, i < speed ? HEAT[i + 1] : 4, 0);
	snprintf(b, sizeof b, "+%d", POINTS[paid]);
	draw_text(lx, y + 4, 1, AMBER, AMBER, b);
	if (speed > paid) {                                 /* what comes, and when, in turn */
		if (t / 1600 % 2) snprintf(b, sizeof b, "+%d", POINTS[speed]);
		else snprintf(b, sizeof b, "IN %d LINE%s", EARN_LINES - earned, EARN_LINES - earned == 1 ? "" : "S");
		draw_text(lx, y + 7, 1, GREEN, GREEN, b);
	}
	snprintf(b, sizeof b, "DIFFICULT %d", level);
	draw_text(lx, y + 10, 1, 5, 4, b);
	draw_cherries(y + 13);
}

static void small_panels(int64_t t)
{
	char b[32];
	int w = 12 * K, h = 4 * K, lx = bx - w - 7, rx = bx + 2 * BW * K + 7, y = by + h + 4;
	long long best = nboard && board[0].score > score ? board[0].score : score;
	clear_box(lx, by + 1, w, h); box(lx, by + 1, w, h, 1, PURPLE, "HOLD");
	if (held >= 0)
		draw_kind(held, lx, by + 1 + K, w, t, hold_used);
	clear_box(lx, y, w, h); box(lx, y, w, h, 1, AMBER, "SCORE");
	int n = snprintf(b, sizeof b, "%lld", score); plain(lx + w - 1 - n, y + (K > 1 ? h / 2 - 1 : 1), WHITE, b);
	plain(lx + 1, y + h - (K > 1 ? 1 : 2), 5, "best");
	n = snprintf(b, sizeof b, "%lld", best); plain(lx + w - 1 - n, y + h - 1, 6, b);
	y += h + 2;
	snprintf(b, sizeof b, "speed %d", speed); plain(lx, y, 7, b);
	for (int i = 0; i < 10; i++)
		put(lx + i, y + 1, i < speed ? FULL : '.', i < speed ? HEAT[i + 1] : 4, 0);
	snprintf(b, sizeof b, "%d a line", POINTS[paid]); plain(lx, y + 2, AMBER, b);
	if (speed > paid) {
		snprintf(b, sizeof b, "%d in %d line%s", POINTS[speed], EARN_LINES - earned, EARN_LINES - earned == 1 ? "" : "s");
		plain(lx, y + 3, GREEN, b);
	}
	snprintf(b, sizeof b, "difficult %d", level); plain(lx, y + 4, 5, b);
	y -= h + 2;
	clear_box(rx, by + 1, w, h); box(rx, by + 1, w, h, 1, CYAN, "NEXT");
	draw_kind(next_kind, rx, by + 1 + K, w, t, 0);
	for (int i = 0; i < 10; i++) {
		plain(rx, y + i, CYAN, HELP[i][0]);
		plain(rx + 5, y + i, 5, HELP[i][1]);
	}
	draw_cherries(y + h + 7);
}

static void draw_panels(int64_t t)
{
	int w = bx - 8 < 44 ? bx - 8 : 44, h = 4 * K > 5 + 2 * K ? 4 * K : 5 + 2 * K;
	if (w < 12 * K) w = 12 * K;
	if (K > 1 && !ascii_only && w >= 40 && bx - 6 - w >= 0 && by + h + 3 + 30 <= H)
		big_panels(t, w);
	else
		small_panels(t);
}

static void draw_message(void)
{
	int a = message_age, c = a < 12 ? 1 + a / 2 : a > 130 ? (150 - a) / 3 : 7;
	if (a >= 150)
		return;
	if (by >= 5)
		headline(by - 5, W - 2, c, c > 5 ? 5 : c, message);
	else
		plain((W - (int)strlen(message)) / 2, by - 2 < 0 ? 0 : by - 2, c, message);
}

static void draw_game(int with_piece)
{
	int64_t t = now_ms();
	wipe();
	draw_space();
	box(bx, by, 2 * BW * K, BH * K, 0, speed == 10 ? RED + (int)(t / 120 % 6) : HEAT[speed], NULL);
	draw_field();
	if (with_piece) {
		Piece g = cur;
		do g.y++; while (fits(&g));
		g.y--;
		for (int n = 0; n < 4; n++)
			for (int j = 0; j < K; j++)
				for (int i = 0; i < 2 * K && g.y + g.c[n].y >= 0; i++)
					put(bx + 2 * K * (g.x + g.c[n].x) + i, by + K * (g.y + g.c[n].y) + j, ':', 3, 0);
		draw_shape(cur.c, bx + 2 * K * cur.x, by + K * cur.y, t, SHINE);
	}
	draw_panels(t);
	draw_message();
	draw_dust();
}

/* Terminal resized: lay out again; wait while it is too small. Returns 0 to quit. */
static int handle_resize(void)
{
	if (!resized)
		return 1;
	resized = 0;
	ndust = 0;
	for (int first = 1; !measure(); first = 0) {
		if (first) {                                /* keys meant for the game must not leave it */
			klen = 0;
			tcflush(STDIN_FILENO, TCIFLUSH);
		}
		wipe();
		text(0, 0, 7, "a little more room, please");
		present();
		int k = get_key(200);
		if (k == K_QUIT || k == K_ESC)
			return 0;
	}
	return 1;
}

/* Show the prepared frame, keep dust and message moving. Returns a key. */
static int tick(int ms)
{
	present();
	int64_t end = now_ms() + ms;
	int k = get_key(ms);
	if (k == K_NONE || k == K_OTHER) {
		int64_t left = end - now_ms();
		if (left > 0 && k == K_OTHER)
			poll(NULL, 0, (int)left);
	}
	return k;
}

/* ---- the way in: what is on the screen comes loose ---- */
typedef struct { short x, y, tx, ty; float wait, drift; unsigned char ch, fg, cell; } Bit;
static Bit bits[MAXW * MAXH];
static int nbits;

/* The real console contents, if we are on one and may read it. */
static int read_console(Line *ls, int max)
{
	char path[32], *tty = ttyname(STDOUT_FILENO);
	unsigned char row[MAXW];
	struct winsize ws;
	int n = 0, used = 0, num;
	if (!linux_tty || !tty || sscanf(tty, "/dev/tty%d", &num) != 1)
		return 0;
	if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) || ws.ws_col > MAXW)
		return 0;
	snprintf(path, sizeof path, "/dev/vcs%d", num);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	while (n < max && read(fd, row, ws.ws_col) == (ssize_t)ws.ws_col) {
		Line *l = &ls[n++];
		l->n = ws.ws_col;
		int any = 0;
		for (int i = 0; i < l->n; i++) {
			l->ch[i] = row[i] > 32 && row[i] < 127 ? (char)row[i] : ' ';
			l->fg[i] = 6;
			any |= l->ch[i] != ' ';
		}
		used += any;
	}
	close(fd);
	return used >= 8 ? n : 0;
}

static int intro(Line *ls, int n)
{
	int real = n > 0;
	if (!real) {
		static const char prompt[] = "[root@archlinux ~]# stillblink";
		n = H - 2;
		unsigned t = 900000 + rnd(400000);
		for (int i = 0; i < n; i++) {
			ls[i].n = 0;
			if (i == n - 1) { lput(&ls[i], 7, "%s", prompt); break; }
			t += rnd(260000);
			if (rnd(3))
				lput(&ls[i], 4, "[%5u.%06u] ", t / 1000000, t % 1000000);
			trouble(&ls[i], 6);
		}
	}
	for (int f = 0; f < 38; f++) {
		int shown = real ? n : f * 2 < n ? f * 2 : n;
		wipe();
		for (int y = 0; y < shown; y++)
			for (int x = 0; x < ls[y].n; x++)
				put(x, y, ls[y].ch[x], ls[y].fg[x], 0);
		if (!real && shown == n && f / 5 % 2 == 0)
			put(ls[n - 1].n, n - 1, '_', WHITE, 0);
		int k = tick(FRAME_MS);
		if (k == K_QUIT) return 0;
		if (k != K_NONE || resized) return 1;
	}
	nbits = 0;
	for (int y = 0; y < n && y < H; y++)
		for (int x = 0; x < ls[y].n && x < W; x++)
			if (ls[y].ch[x] != ' ' && nbits < (int)(sizeof bits / sizeof *bits))
				bits[nbits++] = (Bit){(short)x, (short)y, 0, 0, 4 + (float)(n - y) * 22.0f / (float)n + rndf(0, 18),
					rndf(-.2f, .2f), (unsigned char)ls[y].ch[x], ls[y].fg[x], 0};
	/* every character of the pile is flown in by one from the screen, the same letter if there is one */
	int loose = nbits;
	for (int y = 0; y < BH * K; y++)
		for (int x = 0; x < 2 * BW * K && loose; x++) {
			Cell *c = &field[y / K][x / (2 * K)];
			if (!c->kind)
				continue;
			unsigned char want = cell_px(c, x / (2 * K), x % (2 * K), y % K).ch;
			int at = (int)rnd((uint32_t)loose), best = -1;
			for (int i = 0; i < loose; i++) {
				int j = (at + i) % loose;
				if (bits[j].cell) continue;
				if (best < 0) best = j;
				if (bits[j].ch == want) { best = j; break; }
			}
			if (best < 0) {                             /* a big pile needs more than the screen had */
				if (nbits == (int)(sizeof bits / sizeof *bits)) continue;
				best = nbits++;
				bits[best] = bits[at];
			}
			bits[best].cell = 1;
			bits[best].tx = (short)x;
			bits[best].ty = (short)y;
		}
	for (int f = 0; f < 96; f++) {
		wipe();
		if (f > 50) {
			if (f > 78) draw_space();
			box(bx, by, 2 * BW * K, BH * K, 0, 1 + (f - 50) / 8 > 6 ? 6 : 1 + (f - 50) / 8, NULL);
		}
		for (int pass = 0; pass < 2; pass++)
			for (int i = 0; i < nbits; i++) {
				Bit *b = &bits[i];
				float t = (float)f - b->wait;
				if (b->cell != pass) continue;
				if (t <= 0) {
					put(b->x, b->y, b->ch, b->fg, 0);
				} else if (b->cell) {
					float k = t / 34 > 1 ? 1 : t / 34, e = k * k * (3 - 2 * k);
					Px p = cell_px(&field[b->ty / K][b->tx / (2 * K)], b->tx / (2 * K), b->tx % (2 * K), b->ty % K);
					if (k >= 1)
						put(bx + b->tx, by + b->ty, p.ch, p.fg, p.bg);
					else
						put((int)((float)b->x + (float)(bx + b->tx - b->x) * e), (int)((float)b->y + (float)(by + b->ty - b->y) * k * k),
						    b->ch, b->fg == 4 || b->fg == 6 ? 7 : b->fg, 0);
				} else {
					int fade = 7 - (int)(t / 7);
					if (fade > 0)
						put((int)((float)b->x + b->drift * t), (int)((float)b->y + 0.018f * (float)K * t * t), b->ch,
						    b->fg > INK && fade > 3 ? b->fg : fade, 0);
				}
			}
		if (f > 86)
			draw_field();
		int k = tick(FRAME_MS);
		if (k == K_QUIT) return 0;
		if (k != K_NONE || resized) return 1;
	}
	return 1;
}

/* ---- score 2100000000 ---- */
static const unsigned char SHOW[16][3] = {          /* 1-6 dim hues, 9-14 the same hues lit, 7/15 white */
	{0, 0, 0}, {92, 8, 30}, {96, 40, 0}, {70, 66, 0}, {0, 72, 34}, {0, 48, 104}, {66, 10, 104}, {150, 150, 165},
	{36, 30, 72}, {255, 45, 85}, {255, 140, 0}, {255, 226, 30}, {40, 240, 110}, {40, 170, 255}, {200, 80, 255}, {255, 255, 255},
};
static const struct { const char *s; int line, at; } WORDS[] = {      /* at: milliseconds after the flash */
	{"You", 0, 500}, {"have", 0, 900}, {"way", 1, 1500}, {"too", 1, 1900}, {"much", 1, 2300}, {"time", 2, 3000},
	{"on", 2, 3400}, {"your", 3, 3900}, {"hands,", 3, 4300}, {"dude", 4, 6000},
};
#define NWORDS (int)(sizeof WORDS / sizeof *WORDS)
#define ALL_IN 7000

typedef struct { float x, y, vx, vy; int age, life, c; } Spark;
static Spark sparks[1500];
static int nsparks;

static void set_palette(const unsigned char (*p)[3])
{
	pal = p;
	if (linux_tty)
		for (int i = 0; i < 16; i++)
			outf("\033]P%X%02X%02X%02X", i, p[i][0], p[i][1], p[i][2]);
	repaint = 1;
}

/* Two square pixels per character. Only entries 0-7 can be a background. */
static void show_pixels(void)
{
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			int a = pix[2 * y][x], b = pix[2 * y + 1][x];
			if (a == b)
				put(x, y, a > 7 ? FULL : ' ', a, a > 7 ? 0 : a);
			else if (b > 7 && a <= 7)
				put(x, y, LOWER, b, a);
			else
				put(x, y, UPPER, a, b & 7);
		}
}

static void sparkle(float x, float y, int n, float speed, int c)
{
	while (n-- && nsparks < (int)(sizeof sparks / sizeof *sparks)) {
		float a = rndf(0, 6.2832f), v = speed * sqrtf(rndf(.05f, 1));
		sparks[nsparks++] = (Spark){x, y, cosf(a) * v, sinf(a) * v, 0, 22 + (int)rnd(26), rnd(6) ? c : 15};
	}
}

/* Runs on the clock, so a slow console drops frames instead of time. Returns 0 to quit. */
static int finale(void)
{
	static struct { float x, y, z; } star[260];
	int64_t t0 = now_ms(), stepped = 0;
	int landed[NWORDS] = {0}, go_on = 1;
	char line[40];

	set_palette(SHOW);
	nsparks = ndust = klen = 0;
	for (int i = 0; i < 260; i++) {
		star[i].x = rndf(-1, 1); star[i].y = rndf(-1, 1); star[i].z = rndf(.05f, 1);
	}
	for (;;) {
		int t = (int)(now_ms() - t0), steps = 0, P = 2 * H;
		float cx = (float)W / 2, cy = (float)H, far = sqrtf(cx * cx + cy * cy);
		for (; stepped + FRAME_MS <= t && steps < 8; steps++)
			stepped += FRAME_MS;
		if (steps == 8)
			stepped = t;
		wipe();
		memset(pix, 0, sizeof pix);

		if (t < 3600) {                             /* silence, a cursor, a number */
			int n = snprintf(line, sizeof line, "score %lld", (long long)MAX_SCORE), x = (W - n) / 2;
			int shown = t < 1400 ? 0 : (t - 1400) / 75;
			for (int i = 0; i < n && i < shown; i++)
				put(x + i, H / 2, line[i], 7, 0);
			if (t / 260 % 2 == 0)
				put(x + (shown < n ? shown : n), H / 2, '_', 15, 0);
		} else if (t < 6600) {                      /* the stars start to move, and do not stop */
			float u = (float)(t - 3600) / 3000, v = .002f + .06f * u * u * u;
			for (int i = 0; i < 260; i++) {
				float z = star[i].z;
				star[i].z -= v * (float)steps;
				if (star[i].z < .03f) { star[i].z = 1; star[i].x = rndf(-1, 1); star[i].y = rndf(-1, 1); z = 1; }
				float tail = z + v * 3, head = star[i].z;
				for (int s = 0; s <= 14; s++) {
					float q = head + (tail - head) * (float)s / 14;
					dot((int)(cx + star[i].x * cx * .5f / q), (int)(cy + star[i].y * cy * .5f / q),
					    s < 3 ? 15 : u > .45f ? 9 + i % 6 : s < 7 ? 7 : 8);
				}
			}
			if (u > .93f)
				for (int y = 0; y < P; y++)
					for (int x = 0; x < W; x++)
						if (hypotf((float)x - cx, (float)y - cy) < far * (u - .93f) / .07f)
							pix[y][x] = 15;
			show_pixels();
		} else {
			int s = t - 6600, k = (W - 2) / 56 < P / 44 ? (W - 2) / 56 : P / 44, dk;
			float a = (float)s / 1000, shake = 0;
			if (k < 1) k = 1;
			dk = (P - 32 * k - 4) / 6;
			if (dk > (W - 2) / 19) dk = (W - 2) / 19;
			if (dk > 3 * k) dk = 3 * k;
			if (dk < 1) dk = 1;
			int top = (P - 32 * k - 6 * dk) / 2;

			for (int y = 0; y < P; y++)             /* a rainbow whirlpool */
				for (int x = 0; x < W; x++) {
					float dx = ((float)x - cx) / far, dy = ((float)y - cy) / far, r = sqrtf(dx * dx + dy * dy) + .02f;
					float g = atan2f(dy, dx) * 3 / 6.2832f + .55f / (r + .12f) + a * .8f + .25f * sinf(r * 9 - a * 2);
					float f = (g - floorf(g)) * 6;
					int c = (int)f;
					if (f - (float)c > .5f && (x + y) & 1) c++;
					if (sinf(r * 26 - a * 5) > .55f && (x ^ y) & 1) continue;
					pix[y][x] = (unsigned char)(1 + c % 6);
				}

			memset(ink, 0, sizeof ink);
			for (int i = 0; i < NWORDS; i++) {
				int l = WORDS[i].line, big = l == 4, kk = big ? dk : k, full = 0, before = 0;
				float u = (float)(s - WORDS[i].at) / (big ? 420.0f : 260.0f);
				if (u < 0) continue;
				for (int j = 0; j < NWORDS; j++)
					if (WORDS[j].line == l) {
						if (j == i) before = full;
						full += word_width(WORDS[j].s) + 3;
					}
				full -= 3;
				int x = (W - full * kk) / 2 + before * kk, y = big ? top + 32 * k : top + 8 * k * l;
				int wide = word_width(WORDS[i].s) * kk;
				if (u >= 1 && !landed[i]) {
					landed[i] = 1;
					for (int n = 0; n < (big ? 14 : 5); n++)
						sparkle((float)x + rndf(0, (float)wide), (float)(y + 6 * kk), big ? 34 : 16, big ? 2.4f : 1.3f, 9 + (int)rnd(6));
				}
				if (u >= 1) {
					int since = s - WORDS[i].at - (big ? 420 : 260), len = big ? 700 : 260;
					if (since < len) shake += (big ? 3.0f : 1.2f) * (1 - (float)since / (float)len);
					if (since < 900) {              /* shock wave */
						float r = (float)since * (big ? .11f : .06f);
						for (int q = 0; q < 500; q++) {
							float an = (float)q * 6.2832f / 500;
							dot((int)((float)(x + wide / 2) + cosf(an) * r), (int)((float)(y + 3 * kk) + sinf(an) * r), big ? 15 : 9 + i % 6);
						}
					}
				} else {
					y -= (int)((1 - u * u) * (float)(y + 8 * kk));
				}
				if (s > ALL_IN + 1200)              /* afterwards it dances */
					y += (int)lroundf(.75f * (float)k * sinf(a * 4 - (float)x * .07f));
				ink_word(WORDS[i].s, x, y, kk);
			}

			if (s > ALL_IN && steps && rnd(9) == 0)
				sparkle(rndf(4, (float)W - 4), rndf(2, (float)P * .8f), 60, rndf(.9f, 1.9f), 9 + (int)rnd(6));
			int n = 0;
			for (int i = 0; i < nsparks; i++) {
				Spark p = sparks[i];
				for (int j = 0; j < steps; j++) { p.x += p.vx; p.y += p.vy; p.vx *= .95f; p.vy = p.vy * .95f + .03f; p.age++; }
				if (p.age >= p.life) continue;
				sparks[n++] = p;
				dot((int)p.x, (int)p.y, p.life - p.age > 9 ? p.c : p.c - 8);
			}
			nsparks = n;

			int ox = (int)rndf(-shake, shake + .99f), oy = (int)rndf(-shake, shake + .99f);
			for (int y = 0; y < P; y++)             /* letters keep a black edge, so they stay readable */
				for (int x = 0; x < W; x++)
					if (ink[y][x])
						for (int j = -1; j < 2; j++)
							for (int i = -1; i < 2; i++)
								dot(x + i + ox, y + j + oy, 0);
			int shine = (s / 14) % (W + P + 90);
			for (int y = 0; y < P; y++)
				for (int x = 0; x < W; x++)
					if (ink[y][x]) {
						int d = shine - x - y;
						dot(x + ox, y + oy, d >= 0 && d < 7 ? 15 : 9 + ((x + y * 2) / (9 * k) + 600000 - s / 110) % 6);
					}
			if (s < 420)                            /* the flash dies away */
				for (int y = 0; y < P; y++)
					for (int x = 0; x < W; x++)
						if ((int)rnd(420) > s)
							pix[y][x] = 15;
			show_pixels();
			if (s > ALL_IN + 5000)
				centre(H - 1, 15, " any key: back to killing time ");
		}
		present();
		int64_t left = t0 + t + FRAME_MS - now_ms();
		int key = get_key(left > 0 ? (int)left : 0);
		if (!handle_resize() || key == K_QUIT) { go_on = 0; break; }
		if (key == K_REDRAW) repaint = 1;
		else if (key == K_ESC || (key != K_NONE && t > 6600 + ALL_IN + 1500)) break;
	}
	set_palette(PAL);
	return go_on;
}

/* ---- play ---- */
static int fall_ms(void) { return FALL_MS / speed; }

/* Slower counts at once. Faster has to be earned, or one would speed up just for the last line. */
static void change_speed(int by_)
{
	int64_t t = now_ms();
	if (speed + by_ < 1 || speed + by_ > 10)
		return;
	speed += by_;
	if (by_ > 0)
		earned = 0;
	if (paid > speed)
		paid = speed;
	if (fall_at > t + fall_ms())
		fall_at = t + fall_ms();
}

/* Full to the top: a cherry buys the upper half back. With the last one goes the system. */
static void relief(void)
{
	static char said[60];
	cherries--;
	spending = 0;
	if (!cherries) {
		crashed = 1;
		say("");
		return;
	}
	for (int y = 0; y < BH / 2; y++)
		for (int x = 0; x < BW; x++) {
			burst(y, x, ((float)x - BW / 2) * .1f);
			field[y][x].kind = EMPTY;
		}
	snprintf(said, sizeof said, "here, have some room. %d %s left.", cherries, cherries == 1 ? "cherry" : "cherries");
	say(said);
}

static void place(int kind)
{
	int n = SHAPES[kind].n;
	cur.kind = kind;
	cur.x = (BW - n) / 2;
	cur.y = kind == 0 ? -1 : 0;
	memcpy(cur.c, SHAPES[kind].c, sizeof cur.c);
	if (!fits(&cur))
		relief();
	fall_at = now_ms() + fall_ms();
	lock_at = 0;
	lock_moves = 0;
}

static void spawn(void)
{
	int k = next_kind;
	next_kind = draw_bag();
	hold_used = 0;
	place(k);
}

static int try_to(Piece p)
{
	if (!fits(&p))
		return 0;
	cur = p;
	if (lock_at && lock_moves < LOCK_MOVES) {
		lock_moves++;
		lock_at = now_ms() + LOCK_MS;
	}
	return 1;
}

static void move_by(int dx) { Piece p = cur; p.x += dx; try_to(p); }

static void turn(int cw)
{
	static const Pt kicks[] = {{0, 0}, {-1, 0}, {1, 0}, {0, -1}, {-1, -1}, {1, -1}, {-2, 0}, {2, 0}, {0, 1}, {0, -2}};
	int n = SHAPES[cur.kind].n;
	Piece r = cur;
	for (int i = 0; i < 4; i++) {
		int x = cur.c[i].x, y = cur.c[i].y;
		r.c[i].x = (signed char)(cw ? n - 1 - y : y);
		r.c[i].y = (signed char)(cw ? x : n - 1 - x);
	}
	for (size_t i = 0; i < sizeof kicks / sizeof *kicks; i++) {
		Piece p = r;
		p.x += kicks[i].x; p.y += kicks[i].y;
		if (try_to(p))
			return;
	}
}

/* A line cleared by a drop: a shaft of light, a rainbow from the point of impact outwards, a ring. */
static void draw_impact(const int *full, int n, int f, int from)
{
	static const unsigned char fade[5] = {FULL, FULL, MIST, MIST, HAZE};
	int left = BW, right = 0, low = 0;
	for (int i = 0; i < 4; i++) {
		int x = cur.x + cur.c[i].x, y = cur.y + cur.c[i].y;
		if (x < left) left = x;
		if (x > right) right = x;
		if (y > low) low = y;
	}
	int mid = K * (left + right + 1), top = cur.y > from ? from : cur.y;
	for (int y = K * (top < 0 ? 0 : top); f < 8 && y < K * cur.y; y++)
		for (int x = 2 * K * left; x < 2 * K * (right + 1); x++)
			if (scr[by + y][bx + x].bg == 0)
				put(bx + x, by + y, f < 2 ? FULL : f < 5 ? MIST : HAZE, f < 3 ? WHITE : RED + (y / K + f) % 6, 0);
	for (int i = 0; i < n * K; i++)
		for (int x = 0; x < 2 * BW * K; x++) {
			int d = f * 3 * K - abs(x - mid), y = by + full[i / K] * K + i % K, age = d / (4 * K);
			if (d < 0)
				continue;
			if (d < 2 * K)
				put(bx + x, y, FULL, WHITE, 0);
			else
				put(bx + x, y, age < 5 ? fade[age] : ' ', RED + (x / (2 * K) + i / K + f) % 6, 0);
		}
	memset(pix, NONE, sizeof pix);
	for (int ring = 0; ring < 2; ring++) {
		float radius = (float)((f - 3 * ring) * 4 * K);
		int steps = (int)(radius * 7);
		for (int i = 0; i < steps; i++) {
			float a = (float)i * 6.2832f / (float)steps;
			dot(bx + mid + (int)(cosf(a) * radius), 2 * (by + K * low) + K + (int)(sinf(a) * radius), ring ? RED + (i * 12 / steps + f) % 6 : WHITE);
		}
	}
	lay_over();
	if (f < 6 && f % 2)                                 /* the blow */
		for (int y = 0; y < H; y++)
			memmove(&scr[y][0], &scr[y][1], (size_t)(W - 1) * sizeof(Px));
}

/* Returns 0 to quit. */
static int settle(int dropped, int from)
{
	int full[BH], n = 0, had_errors = 0, phase = (int)rnd(8);
	for (int i = 0; i < 4; i++) {
		int x = cur.x + cur.c[i].x, y = cur.y + cur.c[i].y;
		if (y >= 0)
			field[y][x] = (Cell){.kind = METAL, .phase = (unsigned char)((phase + 2 * cur.c[i].x + 2 * cur.c[i].y) & 7)};
	}
	for (int y = 0; y < BH; y++) {
		int k = 0, e = 0;
		for (int x = 0; x < BW; x++) { k += field[y][x].kind != EMPTY; e |= field[y][x].kind == ERROR; }
		if (k == BW) { full[n++] = y; had_errors += e; }
	}
	if (n) {
		static const unsigned char glow[5] = {7, 5, 3, 2, 1};
		static char said[100];
		for (int f = 0; f < (dropped ? 15 : 11); f++) {     /* light runs along the lines */
			draw_game(0);
			if (dropped)
				draw_impact(full, n, f, from);
			for (int i = 0; i < n * K && !dropped; i++)
				for (int x = 0; x < 2 * BW * K; x++) {
					int d = f * 4 * K - x - i, y = by + full[i / K] * K + i % K;
					if (d >= 0) {
						Px *p = &scr[y][bx + x];
						put(bx + x, y, p->ch, p->fg == INK ? 7 : p->fg, glow[d / (2 * K) > 4 ? 4 : d / (2 * K)]);
					}
				}
			step_dust(); message_age++;
			present();
			poll(NULL, 0, 28);
			if (quit_signal) return 0;
			if (resized) break;
		}
		if (!handle_resize())
			return 0;
		int before = ndust;
		for (int i = 0; i < n; i++) {
			for (int x = 0; x < BW; x++)
				burst(full[i], x, ((float)x - (float)cur.x) * (dropped ? .16f : .09f));
			memmove(field[1], field[0], (size_t)full[i] * sizeof field[0]);
			memset(field[0], 0, sizeof field[0]);
		}
		for (int i = before; dropped && i < ndust; i++) {
			dust[i].fg = (unsigned char)(RED + rnd(6));
			dust[i].vy *= 1.5f;
			if (rnd(3) == 0) dust[i].ch = '*';
		}
		long long plain_line = (long long)POINTS[paid] * (dropped ? DROP_BONUS : 1), error_line = plain_line * level * ERROR_BONUS;
		if (had_errors || dropped) {
			int len = 0;
			if (had_errors)
				len = snprintf(said, sizeof said, "%d error%s cleared. ", had_errors, had_errors == 1 ? "" : "s");
			snprintf(said + len, sizeof said - (size_t)len, "%s+%lld%s", dropped ? "drop x2 " : "",
			         had_errors * error_line + (n - had_errors) * plain_line, had_errors == 4 ? " (not the real ones. sorry.)" : "");
			say(said);
		}
		if (score < MAX_SCORE) {
			long long points = had_errors * error_line + (n - had_errors) * plain_line;
			score = score + points > MAX_SCORE ? MAX_SCORE : score + points;
			if (score == MAX_SCORE)
				return finale();
		}
		if (speed > paid && (earned += n) >= EARN_LINES) {
			paid = speed;
			snprintf(said, sizeof said, "speed %d pays now: %d a line.", speed, POINTS[paid]);
			say(said);
		}
	}
	return 1;
}

static int drop(void)
{
	Piece p = cur;
	int from = cur.y;
	do p.y++; while (fits(&p));
	p.y--;
	cur = p;
	return settle(1, from);
}

/* Esc asks once, so a stray key does not end the game. Returns 1 to leave. */
static int pause_game(int going)
{
	int64_t t0 = now_ms();
	for (;;) {
		draw_game(1);
		Entry list[TOP + 1];
		memcpy(list, board, sizeof list);
		int n = score ? insert_score(list, nboard, this_game()) : nboard, mine = score > 0;
		int wide = 2 * BW * K, big = K > 1 && !ascii_only, top = by + (big ? 2 : (BH * K - BH) / 2);
		clear_box(bx, by, wide, BH * K);
		top += 1 + headline(top + 1, wide, WHITE, big ? BLUE : WHITE, going ? (K == 2 ? "leave?" : "back to work?") : K == 2 ? "paused." : "paused. breathe.");
		top += big;
		top += headline(top, wide, 5, 5, going ? (K == 2 ? "esc  yes" : "esc leave  any stay") : K == 2 ? "breathe." : "any key goes on") + (big ? K - 1 : 2);
		if (big && n > (by + BH * K - top) / 3)
			n = (by + BH * K - top) / 3;
		for (int i = 0; i < n; i++) {
			char b[40];
			int me = mine && list[i].score == score && (i + 1 == n || list[i + 1].score != score);
			int fg = me ? WHITE : i ? 5 : AMBER;
			if (big) {
				snprintf(b, sizeof b, "%d", i + 1);
				draw_text(W / 2 - 23, top + 3 * i, 1, fg, me ? GREEN : fg, b);
				snprintf(b, sizeof b, "%lld", list[i].score);
				draw_text(W / 2 + 23 - drawn_width(b, 1), top + 3 * i, 1, fg, me ? GREEN : fg, b);
			} else {
				snprintf(b, sizeof b, "%2d %10lld %s", i + 1, list[i].score, me ? "  now" : list[i].date + 2);
				plain(W / 2 - 11, top + i, fg, b);
			}
		}
		if (!n)
			headline(top + 3, wide, 5, 4, "no scores yet.");
		step_space();
		int k = tick(100);
		if (!handle_resize() || k == K_QUIT || (going && k == K_ESC))
			return 1;
		if (k == K_REDRAW)
			repaint = 1;
		else if (k != K_NONE)
			break;
	}
	fall_at += now_ms() - t0;
	if (lock_at)
		lock_at += now_ms() - t0;
	return 0;
}

/* The colour drains away and one line is left. Returns 1 for a new game, 0 to leave. */
static int system_crash(void)
{
	static const unsigned char grey[16] = {0, 2, 2, 3, 4, 5, 6, 7, INK, 4, 4, 5, 4, 3, 4, 7};
	static const char line[] = "SystemCrash !";
	char b[40];
	klen = 0;
	for (int f = 0;; f++) {
		draw_game(1);
		if (f < 60) step_dust();
		for (int y = 0; y < H; y++)
			for (int x = 0; x < W; x++)
				if ((x * 7919 + y * 104729 + x * y * 31) % 37 < f) {
					scr[y][x].fg = grey[scr[y][x].fg];
					scr[y][x].bg = grey[scr[y][x].bg];
				}
		if (f > 14 && f < 58)                           /* the picture tears */
			for (int n = 0; n < 4; n++) {
				int y0 = (int)rnd((uint32_t)H), rows = 1 + (int)rnd(4), by_ = 1 + (int)rnd(12);
				for (int y = y0; y < y0 + rows && y < H; y++)
					memmove(&scr[y][by_], &scr[y][0], (size_t)(W - by_) * sizeof(Px));
			}
		if (f >= 44) {
			int k = (W - 4) / word_width(line), n = f - 44, edge;
			if (k > 2 * H / 14) k = 2 * H / 14;
			if (k < 1) k = 1;
			edge = k > 3 ? 2 : 1;
			int shake = n > 6 && n < 20 ? (20 - n) / 4 : 0;
			int x0 = (W - word_width(line) * k) / 2 + (shake ? (int)rnd((uint32_t)(2 * shake + 1)) - shake : 0);
			int rest = H - 4 * k, y0 = n < 7 ? rest - (49 - n * n) * (rest + 8 * k) / 49 : rest + (shake ? (int)rnd((uint32_t)(shake + 1)) : 0);
			memset(ink, 0, sizeof ink);
			memset(pix, NONE, sizeof pix);
			ink_word(line, x0, y0, k);
			for (int pass = 0; pass < 2; pass++)
				for (int y = 0; y < 2 * H; y++)
					for (int x = 0; x < W; x++)
						if (ink[y][x])
							for (int j = pass ? 0 : -edge; j <= (pass ? 0 : edge); j++)
								for (int i = pass ? 0 : -edge; i <= (pass ? 0 : edge); i++)
									dot(x + i, y + j, pass ? RED : 0);
			lay_over();
			if (n > 34) {
				int y = (rest + 8 * k) / 2 + 1;
				clear_box(0, y - 1, W, K > 1 && !ascii_only ? 9 : 4);
				snprintf(b, sizeof b, "score %lld", score);
				y += headline(y, W - 2, 7, 6, b) + (K > 1);
				headline(y, W - 2, 6, 5, "enter  new game   esc  leave");
			}
		}
		int k = tick(FRAME_MS);
		if (!handle_resize() || k == K_QUIT) return 0;
		if (k == K_REDRAW) repaint = 1;
		if (f > 78 && k == K_ESC) return 0;
		if (f > 78 && k == K_ENTER) return 1;
	}
}

static void new_game(void)
{
	cherries = CHERRIES;
	crashed = 0;
	spending = BLINK;
	score = 0;
	paid = 1;
	earned = 0;
	pile_errors();
	held = -1;
	bag_n = 0;
	next_kind = draw_bag();
#ifdef TEST_CLEAR                                       /* four lines, one bar short */
	for (int y = BH - 6; y < BH; y++)
		for (int x = 0; x < BW; x++) {
			if (y < BH - 4 ? x < 5 : x != 6) field[y][x] = (Cell){.kind = y < BH - 2 ? METAL : ERROR, .phase = (unsigned char)((x + y) & 7), .bg = x / 3 % 2 ? 7 : 6, .row = BH - 1};
			else field[y][x].kind = EMPTY;
		}
	next_kind = 0;
#endif
	ndust = 0;
}

static void play(void)
{
	int64_t frame = now_ms();
	say(level ? "still blinking." : "nothing is broken. just play.");
	spawn();
	for (;;) {
		int ok = 1;
		draw_game(1);
		present();
		int64_t wait = frame + FRAME_MS - now_ms();
		int k = get_key(wait > 0 ? (int)wait : 0);
		int landed = 0;
		if (!handle_resize())
			return;
		switch (k) {
		case K_LEFT: move_by(-1); break;
		case K_RIGHT: move_by(1); break;
		case K_CW: turn(1); break;
		case K_CCW: turn(0); break;
		case K_DOWN: { Piece p = cur; p.y++; if (fits(&p)) { cur = p; fall_at = now_ms() + fall_ms(); } break; }
		case K_DROP: ok = drop(); landed = 1; break;
		case K_HOLD:
			if (!hold_used) {
				int was = held;
				held = cur.kind;
				if (was < 0) spawn(); else place(was);
				hold_used = 1;
			}
			break;
		case K_SLOWER: change_speed(-1); break;
		case K_FASTER: change_speed(1); break;
		case K_PAUSE: if (pause_game(0)) return; break;
		case K_ESC: if (pause_game(1)) return; break;
		case K_REDRAW: repaint = 1; break;
		case K_QUIT: return;
		}
		int64_t t = now_ms();
		if (!landed) {
			Piece p = cur;
			p.y++;
			if (fits(&p)) {
				lock_at = 0;
				if (t >= fall_at) {                     /* stay on the beat, but never rush to catch up */
					cur = p;
					fall_at += fall_ms();
					if (fall_at < t) fall_at = t;
				}
			} else if (!lock_at) {
				lock_at = t + LOCK_MS;
			} else if (t >= lock_at) {
				ok = settle(0, 0);
				landed = 1;
			}
		}
		if (!ok)
			return;
		if (landed)
			spawn();
		if (crashed) {
			if (!system_crash())
				return;
			save_score();
			new_game();
			say("still blinking.");
			spawn();
		}
		if (t - frame >= FRAME_MS) {
			frame = t - frame > 200 ? t : frame + FRAME_MS;
			step_dust();
			message_age++;
		}
	}
}

/* ---- command line ---- */
static void usage(FILE *f)
{
	fputs("stillblink " VERSION " - a falling-block game for the Linux console\n\n"
	      "usage: stillblink [-difficult 0-10] [-speed 1-10] [-no-intro] [-ascii]\n\n"
	      "  -difficult N   layers of error messages in your way (default 3, 0 = empty field)\n"
	      "  -speed N       how fast to start (default 1)\n"
	      "  -no-intro      start at once\n"
	      "  -ascii         draw frames with plain ASCII, for fonts without line characters\n"
	      "  -scores        print the score board\n"
	      "  -seed N        same trouble every time\n"
	      "  -help, -version\n\n"
	      "keys: arrows or w a s d   move, turn    f or space  drop\n"
	      "      q turn left  e turn right         h  hold    p  pause    r  redraw    esc  leave\n"
	      "- + speed. faster pays more, once you have cleared ten lines at that speed.\n"
	      "a line with any error in it pays 100 x difficulty as much.\n"
	      "lines cleared with a drop (f) pay double.\n"
	      "three cherries: each time you reach the top one is spent. leaving keeps the score.\n", f);
}

static int number(const char *name, const char *s, long lo, long hi, long *out)
{
	char *end;
	errno = 0;
	long v = s ? strtol(s, &end, 10) : 0;
	if (!s || !*s || *end || errno || v < lo || v > hi) {
		fprintf(stderr, "stillblink: -%s needs a number from %ld to %ld\n", name, lo, hi);
		return 0;
	}
	*out = v;
	return 1;
}

int main(int argc, char **argv)
{
	static Line lines[MAXH];
	int skip_intro = 0;
	long v;

	rng_state = (uint32_t)time(NULL) * 2654435761u ^ (uint32_t)getpid() << 12;
	level = 3;
	for (int i = 1; i < argc; i++) {
		char name[32];
		const char *a = argv[i], *val = NULL;
		if (*a != '-') { usage(stderr); return 2; }
		a += a[1] == '-' ? 2 : 1;
		snprintf(name, sizeof name, "%s", a);
		char *eq = strchr(name, '=');
		if (eq) { *eq = 0; val = strchr(a, '=') + 1; }
		if (!strcmp(name, "difficult") || !strcmp(name, "d")) {
			if (!number("difficult", val ? val : argv[++i], 0, 10, &v)) return 2;
			level = (int)v;
		} else if (!strcmp(name, "speed")) {
			if (!number("speed", val ? val : argv[++i], 1, 10, &v)) return 2;
			speed = (int)v;
		} else if (!strcmp(name, "seed")) {
			if (!number("seed", val ? val : argv[++i], 0, 0x7fffffff, &v)) return 2;
			rng_state = (uint32_t)v * 2654435761u + 1;
		} else if (!strcmp(name, "no-intro")) {
			skip_intro = 1;
		} else if (!strcmp(name, "scores")) {
			load_scores(); print_scores(); return 0;
		} else if (!strcmp(name, "ascii")) {
			ascii_only = 1;
		} else if (!strcmp(name, "help") || !strcmp(name, "h")) {
			usage(stdout); return 0;
		} else if (!strcmp(name, "version")) {
			puts("stillblink " VERSION); return 0;
		} else {
			usage(stderr); return 2;
		}
	}
	if (!rng_state)
		rng_state = 1;
	if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO) || tcgetattr(STDIN_FILENO, &saved_tio)) {
		fputs("stillblink: needs a terminal\n", stderr);
		return 1;
	}
	const char *term = getenv("TERM");
	linux_tty = term && !strcmp(term, "linux");
	if (!measure()) {
		fprintf(stderr, "stillblink: needs %dx%d characters, this terminal has %dx%d\n", MINW, MINH, W, H);
		return 1;
	}
	load_scores();
	int n = skip_intro ? 0 : read_console(lines, MAXH);
	term_setup();
	make_stars();
	new_game();
	if ((skip_intro || !level || intro(lines, n)) && handle_resize())
		play();
	term_restore();
	int kept = save_score();
	if (score) {
		printf("score %lld%s\n\n", score, kept ? "" : "  (could not be saved here)");
		print_scores();
		puts("");
	}
	puts("back to work. your cursor is still blinking.");
	return 0;
}
