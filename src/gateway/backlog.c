#include <string.h>
#include "backlog.h"

static reading_t ring[BACKLOG_SIZE];
static int oldest, count;

bool backlog_push(const reading_t *reading)
{
    bool had_room = count < BACKLOG_SIZE;
    ring[(oldest + count) % BACKLOG_SIZE] = *reading;
    if (had_room)
        count++;
    else
        oldest = (oldest + 1) % BACKLOG_SIZE;
    return had_room;
}

int backlog_peek(reading_t *out, int max)
{
    int n = count < max ? count : max;
    for (int i = 0; i < n; i++)
        out[i] = ring[(oldest + i) % BACKLOG_SIZE];
    return n;
}

void backlog_remove(int n)
{
    if (n > count)
        n = count;
    oldest = (oldest + n) % BACKLOG_SIZE;
    count -= n;
}

int backlog_count(void)
{
    return count;
}
