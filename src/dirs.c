/* Where the program keeps things on the host, and the one-time move from the places it used
 * while it was called sa-loader.
 *
 *   saves and the game's own user files   <Documents>/GTA San Andreas User Files
 *   mods, logs, remembered video mode     $XDG_DATA_HOME/gta_sa-linux      (~/.local/share/gta_sa-linux)
 *   small settings                        $XDG_CONFIG_HOME/gta_sa-linux    (~/.config/gta_sa-linux)
 *
 * <Documents> is the folder the desktop names as the user's documents (user-dirs.dirs), normally
 * ~/Documents. SA_USER_FILES=/some/folder names the saves folder outright.
 *
 * The move copies: a file goes to a temporary name in the new place, is compared byte for byte with
 * its source and only then gets its real name. Nothing in the old folders is changed or removed, and
 * a file that is already in the new place is never overwritten. When a copy fails the old places stay
 * in use for this run, so a save can neither be lost nor hidden by a half-made move. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "loader.h"
#pragma GCC diagnostic ignored "-Wformat-truncation"   /* paths longer than PATH_MAX are cut, which is the intent */

#define NAME "gta_sa-linux"
#define OLD_NAME "sa-loader"
#define SAVES "GTA San Andreas User Files"
#define MARK "moved-from-sa-loader.txt"

static char data_dir[PATH_MAX], conf_dir[PATH_MAX], saves_dir[PATH_MAX];
static int ready;

static void mkdirs(const char *path)
{
    char tmp[PATH_MAX]; snprintf(tmp, sizeof tmp, "%s", path);
    for (char *c = tmp + 1; *c; c++) if (*c == '/') { *c = 0; mkdir(tmp, 0755); *c = '/'; }
    mkdir(tmp, 0755);
}
static int exists(const char *p) { struct stat st; return !lstat(p, &st); }

/* The user's documents folder as the desktop defines it. */
static void documents(char *out, size_t size)
{
    const char *home = getenv("HOME") ? getenv("HOME") : ".", *xdg = getenv("XDG_CONFIG_HOME"); char path[PATH_MAX], line[PATH_MAX + 64];
    snprintf(out, size, "%s/Documents", home);
    if (xdg && *xdg) snprintf(path, sizeof path, "%s/user-dirs.dirs", xdg); else snprintf(path, sizeof path, "%s/.config/user-dirs.dirs", home);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *k = line + strspn(line, " \t");
        if (strncmp(k, "XDG_DOCUMENTS_DIR=", 18)) continue;
        char *v = k + 18; v[strcspn(v, "\r\n")] = 0;
        if (*v == '"') { v++; char *e = strrchr(v, '"'); if (e) *e = 0; }
        if (!strncmp(v, "$HOME/", 6)) snprintf(out, size, "%s/%s", home, v + 6);
        else if (*v == '/') snprintf(out, size, "%s", v);
        /* "$HOME" alone means the desktop has no documents folder: keep ~/Documents */
    }
    fclose(f);
}

/* ---- the move --------------------------------------------------------- */
static FILE *report; static int copied, kept, differ, failed;
/* What this run put into the new places. When the move fails these are taken away again: the old folders stay in
 * use, their files go on changing, and a stale copy left behind would later pass for a file "already there". */
static char **made; static int n_made;
static void note_made(const char *path)
{
    if (!(n_made & 255)) made = realloc(made, sizeof *made * (size_t)(n_made + 256));
    made[n_made++] = strdup(path);
}

static int same_file(const char *a, const char *b)
{
    int fa = open(a, O_RDONLY | O_CLOEXEC), fb = open(b, O_RDONLY | O_CLOEXEC), same = fa >= 0 && fb >= 0;
    static char ba[1 << 16], bb[1 << 16];
    while (same) {
        ssize_t na = read(fa, ba, sizeof ba), nb = na > 0 ? read(fb, bb, (size_t)na) : read(fb, bb, 1);
        if (na < 0 || nb < 0) same = 0;
        else if (na == 0) { same = nb == 0; break; }
        else if (nb != na) {                                   /* a short read of the second file: fill up */
            while (nb > 0 && nb < na) { ssize_t m = read(fb, bb + nb, (size_t)(na - nb)); if (m <= 0) break; nb += m; }
            same = nb == na && !memcmp(ba, bb, (size_t)na);
        } else same = !memcmp(ba, bb, (size_t)na);
    }
    if (fa >= 0) close(fa);
    if (fb >= 0) close(fb);
    return same;
}
static int copy_file(const char *from, const char *to, const struct stat *st)
{
    char part[PATH_MAX + 32]; snprintf(part, sizeof part, "%s.part-%d", to, (int)getpid());
    int in = open(from, O_RDONLY | O_CLOEXEC), out = in >= 0 ? open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, st->st_mode & 0777) : -1, ok = out >= 0;
    static char buf[1 << 16];
    while (ok) {
        ssize_t n = read(in, buf, sizeof buf);
        if (n < 0) ok = 0;
        if (n <= 0) break;
        for (ssize_t done = 0; ok && done < n; ) { ssize_t w = write(out, buf + done, (size_t)(n - done)); if (w <= 0) ok = 0; else done += w; }
    }
    if (out >= 0) {
        struct timespec ts[2] = { st->st_atim, st->st_mtim };
        if (ok) futimens(out, ts);
        if (fsync(out)) ok = 0;
        if (close(out)) ok = 0;
    }
    if (in >= 0) close(in);
    if (ok && !same_file(from, part)) ok = 0;                  /* what arrived must be what was sent */
    if (ok && !exists(to) && !rename(part, to)) { note_made(to); return 1; }
    unlink(part);
    return 0;
}
/* Copy what is in `from` into `to`, never replacing anything that is already there. */
static void copy_tree(const char *from, const char *to)
{
    DIR *d = opendir(from);
    if (!d) { if (errno != ENOENT) { failed++; fprintf(report, "could not read: %s\n", from); } return; }
    mkdirs(to);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char a[PATH_MAX], b[PATH_MAX]; struct stat sa, sb;
        if (snprintf(a, sizeof a, "%s/%s", from, e->d_name) >= (int)sizeof a || snprintf(b, sizeof b, "%s/%s", to, e->d_name) >= (int)sizeof b || lstat(a, &sa)) {
            failed++; fprintf(report, "could not read: %s/%s\n", from, e->d_name); continue;
        }
        int there = !lstat(b, &sb);
        if (S_ISDIR(sa.st_mode)) {
            if (there && !S_ISDIR(sb.st_mode)) { differ++; fprintf(report, "different, left as it is: %s (the old one is %s)\n", b, a); continue; }
            copy_tree(a, b);
        } else if (S_ISLNK(sa.st_mode)) {
            char la[PATH_MAX], lb[PATH_MAX]; ssize_t na = readlink(a, la, sizeof la - 1);
            if (na < 0) { failed++; fprintf(report, "could not read: %s\n", a); continue; }
            la[na] = 0;
            if (there) {
                ssize_t nb = S_ISLNK(sb.st_mode) ? readlink(b, lb, sizeof lb - 1) : -1;
                if (nb >= 0) lb[nb] = 0;
                if (nb >= 0 && !strcmp(la, lb)) kept++; else { differ++; fprintf(report, "different, left as it is: %s (the old one is %s)\n", b, a); }
            } else if (symlink(la, b)) { failed++; fprintf(report, "could not copy: %s\n", a); } else { copied++; note_made(b); }
        } else if (S_ISREG(sa.st_mode)) {
            if (there) {
                if (S_ISREG(sb.st_mode) && sa.st_size == sb.st_size && same_file(a, b)) kept++;
                else { differ++; fprintf(report, "different, left as it is: %s (the old one is %s)\n", b, a); }
            } else if (copy_file(a, b, &sa)) copied++;
            else { failed++; fprintf(report, "could not copy: %s\n", a); }
        }
    }
    closedir(d);
}
/* Returns 1 when the new places are to be used, 0 when the old ones must stay in use for this run. */
static int move_over(const char *old_data, const char *old_conf)
{
    char mark[PATH_MAX], tmp[PATH_MAX], a[PATH_MAX], b[PATH_MAX];
    snprintf(mark, sizeof mark, "%s/%s", data_dir, MARK);
    if (exists(mark)) return 1;
    if (!exists(old_data) && !exists(old_conf)) return 1;       /* nothing from before */
    mkdirs(data_dir);
    snprintf(tmp, sizeof tmp, "%s/%s.writing", data_dir, MARK);
    report = fopen(tmp, "w");
    if (!report) { fprintf(stderr, "[sa] The files from ~/.local/share/" OLD_NAME " were not moved, because %s cannot be written (%s). The old folders stay in use.\n", data_dir, strerror(errno)); return 0; }
    fprintf(stderr, "[sa] Moving saves, mods and settings to their new places (a copy; the old folders are left alone). This takes a moment once.\n");
    fprintf(report, "The program was called sa-loader before. Its files were copied from\n  %s\n  %s\nto\n  %s (saves)\n  %s (mods, logs)\n  %s (settings)\n"
            "The old folders were not changed. Once you have seen that everything is in the new places, you can delete them yourself.\n\n",
            old_data, old_conf, saves_dir, data_dir, conf_dir);
    snprintf(a, sizeof a, "%s/Documents/" SAVES, old_data);
    if (exists(a)) copy_tree(a, saves_dir);
    /* everything else of the old data folder, but not the saves a second time */
    DIR *d = opendir(old_data); struct dirent *e;
    while (d && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(a, sizeof a, "%s/%s", old_data, e->d_name); snprintf(b, sizeof b, "%s/%s", data_dir, e->d_name);
        struct stat st;
        if (lstat(a, &st)) continue;
        if (!strcmp(e->d_name, "Documents") && S_ISDIR(st.st_mode)) {
            DIR *dd = opendir(a); struct dirent *ee; mkdirs(b);
            while (dd && (ee = readdir(dd))) {
                if (!strcmp(ee->d_name, ".") || !strcmp(ee->d_name, "..") || !strcmp(ee->d_name, SAVES)) continue;
                char aa[PATH_MAX], bb[PATH_MAX]; struct stat s2;
                if (snprintf(aa, sizeof aa, "%s/%s", a, ee->d_name) >= (int)sizeof aa || snprintf(bb, sizeof bb, "%s/%s", b, ee->d_name) >= (int)sizeof bb || lstat(aa, &s2)) continue;
                if (S_ISDIR(s2.st_mode)) copy_tree(aa, bb);
                else if (S_ISREG(s2.st_mode)) { if (exists(bb)) { if (same_file(aa, bb)) kept++; else { differ++; fprintf(report, "different, left as it is: %s (the old one is %s)\n", bb, aa); } }
                                               else if (copy_file(aa, bb, &s2)) copied++; else { failed++; fprintf(report, "could not copy: %s\n", aa); } }
            }
            if (dd) closedir(dd);
        } else if (S_ISDIR(st.st_mode)) copy_tree(a, b);
        else if (S_ISREG(st.st_mode)) {
            if (exists(b)) { if (same_file(a, b)) kept++; else { differ++; fprintf(report, "different, left as it is: %s (the old one is %s)\n", b, a); } }
            else if (copy_file(a, b, &st)) copied++; else { failed++; fprintf(report, "could not copy: %s\n", a); }
        }
    }
    if (d) closedir(d);
    if (exists(old_conf)) copy_tree(old_conf, conf_dir);
    fprintf(report, "\n%d files copied, %d were already there and the same, %d were already there and different, %d could not be copied.\n", copied, kept, differ, failed);
    fclose(report); report = NULL;
    if (failed) {
        for (int i = 0; i < n_made; i++) unlink(made[i]);
        char keep[PATH_MAX]; snprintf(keep, sizeof keep, "%s/move-failed.txt", data_dir); rename(tmp, keep);
        fprintf(stderr, "[sa] The move did not finish: %d files could not be copied (the list is in %s). Nothing is lost: the old folders stay in use, and the move is tried again at the next start.\n", failed, keep);
        return 0;
    }
    rename(tmp, mark);
    fprintf(stderr, "[sa] Moved: saves are now in %s, mods in %s/mods, settings in %s. The old folders (%s, %s) were left as they are; delete them when you like.\n",
            saves_dir, data_dir, conf_dir, old_data, old_conf);
    if (differ)
        fprintf(stderr, "[sa] NOTE: %d files were already in the new places with different contents. They were NOT overwritten, so the game uses the ones in the new places."
                " The old ones are still in the old folders; the list is in %s.\n", differ, mark);
    return 1;
}

static void setup(void)
{
    if (ready) return;
    ready = 1;
    const char *home = getenv("HOME") ? getenv("HOME") : ".", *xd = getenv("XDG_DATA_HOME"), *xc = getenv("XDG_CONFIG_HOME"), *uf = getenv("SA_USER_FILES");
    char old_data[PATH_MAX], old_conf[PATH_MAX], data_base[PATH_MAX - 64], conf_base[PATH_MAX - 64], docs[PATH_MAX - 64];
    if (xd && *xd) snprintf(data_base, sizeof data_base, "%s", xd); else snprintf(data_base, sizeof data_base, "%s/.local/share", home);
    if (xc && *xc) snprintf(conf_base, sizeof conf_base, "%s", xc); else snprintf(conf_base, sizeof conf_base, "%s/.config", home);
    snprintf(data_dir, sizeof data_dir, "%s/" NAME, data_base); snprintf(conf_dir, sizeof conf_dir, "%s/" NAME, conf_base);
    snprintf(old_data, sizeof old_data, "%s/" OLD_NAME, data_base); snprintf(old_conf, sizeof old_conf, "%s/" OLD_NAME, conf_base);
    if (uf && *uf) snprintf(saves_dir, sizeof saves_dir, "%s", uf);
    else { documents(docs, sizeof docs); snprintf(saves_dir, sizeof saves_dir, "%s/" SAVES, docs); }
    if (!move_over(old_data, old_conf)) {                       /* the old places, exactly as before */
        snprintf(data_dir, sizeof data_dir, "%s", old_data); snprintf(conf_dir, sizeof conf_dir, "%s", old_conf);
        snprintf(saves_dir, sizeof saves_dir, "%s/Documents/" SAVES, old_data);
    }
}
const char *loader_data_dir(void) { setup(); return data_dir; }
const char *loader_conf_dir(void) { setup(); return conf_dir; }
const char *loader_saves_dir(void) { setup(); return saves_dir; }
