/* Where the program keeps things on the host.
 *
 *   saves and the game's own user files   <Documents>/GTA San Andreas User Files
 *   mods, logs, remembered video mode     $XDG_DATA_HOME/gta_sa-linux      (~/.local/share/gta_sa-linux)
 *   small settings                        $XDG_CONFIG_HOME/gta_sa-linux    (~/.config/gta_sa-linux)
 *
 * <Documents> is the folder the desktop names as the user's documents (user-dirs.dirs), normally
 * ~/Documents. SA_USER_FILES=/some/folder names the saves folder outright.
 */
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
#define SAVES "GTA San Andreas User Files"

static char data_dir[PATH_MAX], conf_dir[PATH_MAX], saves_dir[PATH_MAX];
static int ready;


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

static void setup(void)
{
    if (ready) return;
    ready = 1;
    const char *home = getenv("HOME") ? getenv("HOME") : ".", *xd = getenv("XDG_DATA_HOME"), *xc = getenv("XDG_CONFIG_HOME"), *uf = getenv("SA_USER_FILES");
    char data_base[PATH_MAX - 64], conf_base[PATH_MAX - 64], docs[PATH_MAX - 64];
    if (xd && *xd) snprintf(data_base, sizeof data_base, "%s", xd); else snprintf(data_base, sizeof data_base, "%s/.local/share", home);
    if (xc && *xc) snprintf(conf_base, sizeof conf_base, "%s", xc); else snprintf(conf_base, sizeof conf_base, "%s/.config", home);
    snprintf(data_dir, sizeof data_dir, "%s/" NAME, data_base); snprintf(conf_dir, sizeof conf_dir, "%s/" NAME, conf_base);
    if (uf && *uf) snprintf(saves_dir, sizeof saves_dir, "%s", uf);
    else { documents(docs, sizeof docs); snprintf(saves_dir, sizeof saves_dir, "%s/" SAVES, docs); }
}
const char *loader_data_dir(void) { setup(); return data_dir; }
const char *loader_conf_dir(void) { setup(); return conf_dir; }
const char *loader_saves_dir(void) { setup(); return saves_dir; }
