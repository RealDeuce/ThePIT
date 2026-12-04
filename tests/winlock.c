#include <errno.h>
#include <stdio.h>

#include "filewrap.h"

static int verify_lock(FILE *owner, FILE *contender)
{
    int held = fileno(owner), waiting = fileno(contender);
    if (fseek(contender, 7, SEEK_SET) != 0 || lock(held, 3, 4) != 0)
        return 1;
    errno = 0;
    if (lock(waiting, 3, 4) != -1 || errno != EACCES || tell(waiting) != 7)
        return 1;
    if (lock(waiting, 7, 4) != 0 || unlock(waiting, 7, 4) != 0)
        return 1;
    if (unlock(held, 3, 4) != 0 || lock(waiting, 3, 4) != 0)
        return 1;
    return unlock(waiting, 3, 4) != 0 || tell(waiting) != 7;
}

int main(void)
{
    char temp[MAX_PATH], path[MAX_PATH];
    DWORD length = GetTempPathA(sizeof temp, temp);
    if (length == 0 || length >= sizeof temp || !GetTempFileNameA(temp, "PIT", 0, path)) {
        fputs("Cannot create a disposable Windows lock fixture.\n", stderr);
        return 1;
    }
    FILE *owner = fopen(path, "r+b"), *contender = fopen(path, "r+b");
    int result = !owner || !contender || verify_lock(owner, contender);
    if (owner)
        fclose(owner);
    if (contender)
        fclose(contender);
    if (!DeleteFileA(path))
        result = 1;
    if (result)
        fputs("Windows byte-range lock contention or release check failed.\n", stderr);
    return result;
}
