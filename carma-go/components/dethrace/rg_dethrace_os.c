#include <dirent.h>
#include <errno.h>
#include <string.h>

#include "harness/os.h"
#include "rg_system.h"
#include "rg_storage.h"

static char game_root[256];
static const char *game_id;
static DIR *directory;

bool carma_set_game_path(const char *rom_path)
{
    const char *separator = rom_path ? strrchr(rom_path, '/') : NULL;
    if (!separator || separator == rom_path)
        return false;
    size_t length = separator - rom_path;
    if (length >= sizeof(game_root) - sizeof("/DATA/GENERAL.TXT"))
        return false;
    memcpy(game_root, rom_path, length);
    game_root[length] = '\0';
    const char *rom_base = RG_BASE_PATH_ROMS "/";
    game_id = strncmp(game_root, rom_base, strlen(rom_base)) == 0
        ? game_root + strlen(rom_base) : OS_Basename(game_root);
    char path[sizeof(game_root)];
    memcpy(path, game_root, length);
    memcpy(path + length, "/DATA/GENERAL.TXT", sizeof("/DATA/GENERAL.TXT"));
    return rg_storage_exists(path);
}

static const char *resolve_path(const char *path, char *buffer, size_t size)
{
    if (path[0] == '/')
        return path;
    int written = snprintf(buffer, size, "%s/%s", game_root, path);
    if (written < 0 || (size_t)written >= size) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    return buffer;
}

int carma_data_access(const char *path, int mode)
{
    char buffer[512];
    path = resolve_path(path, buffer, sizeof(buffer));
    return path && rg_storage_exists(path) ? 0 : -1;
}

FILE *OS_fopen(const char *path, const char *mode)
{
    char buffer[512];
    path = resolve_path(path, buffer, sizeof(buffer));
    if (!path)
        return NULL;

    size_t root_length = strlen(game_root);
    if (strncmp(path, game_root, root_length) == 0 && path[root_length] == '/') {
        const char *relative = path + root_length + 1;
        const char *base = NULL;
        const char *folder = NULL;
        const char *name = OS_Basename(relative);
        if (strncmp(relative, "DATA/SAVEGAME/", sizeof("DATA/SAVEGAME/") - 1) == 0) {
            base = RG_BASE_PATH_SAVES;
            folder = game_id;
        } else if (strcmp(relative, "DATA/OPTIONS.TXT") == 0
                 || (strncmp(relative, "DATA/KEYMAP_", sizeof("DATA/KEYMAP_") - 1) == 0
                     && strcmp(strrchr(name, '.') ? strrchr(name, '.') : "", ".TXT") == 0)) {
            base = RG_BASE_PATH_CONFIG;
            folder = "carmageddon";
        }

        if (base) {
            char destination[512];
            int length = snprintf(destination, sizeof(destination), "%s/%s", base, folder);
            if (length < 0 || (size_t)length + strlen(name) + 2 > sizeof(destination)) {
                errno = ENAMETOOLONG;
                return NULL;
            }
            bool writing = mode[0] != 'r' || strchr(mode, '+');
            if (writing)
                rg_storage_mkdir(destination);
            destination[length] = '/';
            strcpy(destination + length + 1, name);
            FILE *file = fopen(destination, mode);
            if (file || writing)
                return file;
        }
    }
    return fopen(path, mode);
}

char *OS_GetFirstFileInDirectory(char *path)
{
    if (directory)
        closedir(directory);
    char buffer[512];
    const char *resolved = resolve_path(path, buffer, sizeof(buffer));
    directory = resolved ? opendir(resolved) : NULL;
    return OS_GetNextFileInDirectory();
}

char *OS_GetNextFileInDirectory(void)
{
    if (!directory)
        return NULL;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, ".."))
            return entry->d_name;
    }
    closedir(directory);
    directory = NULL;
    return NULL;
}

char *OS_GetWorkingDirectory(char *argv0)
{
    return game_root;
}

char *OS_Basename(const char *path)
{
    const char *separator = strrchr(path, '/');
    return (char *)(separator ? separator + 1 : path);
}

char *OS_Dirname(const char *path)
{
    return game_root;
}

int OS_GetPrefPath(char *dest, char *name)
{
    snprintf(dest, 1024, "%s/", RG_BASE_PATH_CONFIG);
    return 0;
}

void OS_InstallSignalHandler(char *program_name) {}
void OS_RemoveSignalHandler(void) {}

size_t OS_ConsoleReadPassword(char *buffer, size_t length)
{
    if (length)
        buffer[0] = '\0';
    return 0;
}

int OS_GetAdapterAddress(char *name, void *address) { return 0; }
int OS_InitSockets(void) { return -1; }
void OS_CleanupSockets(void) {}
int OS_GetLastSocketError(void) { return errno; }
int OS_SetSocketNonBlocking(int socket) { return -1; }
int OS_CloseSocket(int socket) { return close(socket); }
