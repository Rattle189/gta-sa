/* gta_sa_x86_64: one thing to click. It finds the loader beside itself and the player's own
 * gta_sa.exe, then starts the game. It contains nothing of the game. Options are passed on.
 *
 * The game is looked for, in order: the SA_GAME_EXE variable; the path saved in
 * ~/.config/sa-loader/game (written by "gta_sa_x86_64 --game /path/to/gta_sa.exe"); beside this
 * program; in the folder it was started from; in ~/Games/GTA San Andreas. */
#define _GNU_SOURCE
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int is_file(const char *p) { struct stat st; return !stat(p, &st) && S_ISREG(st.st_mode); }

static void tell(const char *text)
{
    fprintf(stderr, "%s\n", text);
    if (isatty(2)) return;                                   /* started by a click: show a window as well */
    if (!fork()) { execlp("zenity", "zenity", "--error", "--no-markup", "--title=GTA San Andreas", "--text", text, (char *)NULL);
                   execlp("kdialog", "kdialog", "--title", "GTA San Andreas", "--error", text, (char *)NULL);
                   execlp("xmessage", "xmessage", text, (char *)NULL); _exit(1); }
}

static int try_dir(char *out, const char *dir)
{
    static const char *const names[] = { "gta_sa.exe", "gta-sa.exe", "GTA_SA.EXE" };
    for (int i = 0; i < 3; i++) { snprintf(out, PATH_MAX, "%s/%s", dir, names[i]); if (is_file(out)) return 1; }
    return 0;
}

int main(int argc, char **argv)
{
    char self[PATH_MAX], loader[PATH_MAX + 16], game[PATH_MAX] = "", conf[PATH_MAX], buf[PATH_MAX + 256];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n < 0) { perror("gta_sa_x86_64"); return 1; }
    self[n] = 0; *strrchr(self, '/') = 0;
    snprintf(loader, sizeof loader, "%s/sa-loader", self);

    const char *home = getenv("HOME") ? getenv("HOME") : ".", *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) snprintf(conf, sizeof conf, "%s/sa-loader", xdg); else snprintf(conf, sizeof conf, "%s/.config/sa-loader", home);

    if (argc >= 3 && !strcmp(argv[1], "--game")) {           /* remember where the game is */
        if (!realpath(argv[2], game) || !is_file(game)) { fprintf(stderr, "%s is not a file\n", argv[2]); return 1; }
        mkdir(conf, 0755); strcat(conf, "/game");
        FILE *f = fopen(conf, "w"); if (!f) { perror(conf); return 1; }
        fprintf(f, "%s\n", game); fclose(f);
        printf("Saved. The game will be started from %s\n", game);
        argv += 2; argc -= 2;
    } else {
        const char *env = getenv("SA_GAME_EXE");
        if (env && is_file(env)) snprintf(game, sizeof game, "%s", env);
        if (!*game) {
            snprintf(buf, sizeof buf, "%s/game", conf);
            FILE *f = fopen(buf, "r");
            if (f) { if (fgets(game, sizeof game, f)) game[strcspn(game, "\n")] = 0; fclose(f); if (!is_file(game)) *game = 0; }
        }
        if (!*game && !try_dir(game, self) && !try_dir(game, ".")) {
            snprintf(buf, sizeof buf, "%s/Games/GTA San Andreas", home);
            if (!try_dir(game, buf)) *game = 0;
        }
    }
    if (!is_file(loader)) { snprintf(buf, sizeof buf, "The loader is missing: %s\nBuild it first with ./build-dynamic.sh or ./build-static.sh.", loader); tell(buf); return 1; }
    if (!*game) {
        tell("Your gta_sa.exe was not found.\n\nTell me once where it is, from a terminal:\n    gta_sa_x86_64 --game \"/path/to/GTA San Andreas/gta_sa.exe\"");
        return 1;
    }
    char **args = calloc(argc + 2, sizeof *args);
    args[0] = loader;
    for (int i = 1; i < argc; i++) args[i] = argv[i];        /* options such as -fullscreen go to the loader */
    args[argc] = game;
    execv(loader, args);
    perror(loader);
    return 1;
}
