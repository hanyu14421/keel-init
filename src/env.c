/* 环境检测：BARE_METAL / CONTAINER 两档；is_pid1 是独立能力位（不与档位混）。 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "keel.h"

bool env_is_pid1(void)
{
    return getpid() == 1;
}

static bool file_exists(const char *p)
{
    FILE *f = fopen(p, "r");
    if (!f)
        return false;
    fclose(f);
    return true;
}

static bool cgroup_says_container(void)
{
    FILE *f = fopen("/proc/self/cgroup", "r");
    if (!f)
        return false;

    char line[512];
    bool found = false;
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, "docker") || strstr(line, "kubepods") ||
            strstr(line, "lxc") || strstr(line, "containerd") ||
            strstr(line, "podman")) {
            found = true;
            break;
        }
    }
    fclose(f);
    return found;
}

enum env_kind env_detect(void)
{
    if (file_exists("/.dockerenv") || file_exists("/run/.containerenv"))
        return ENV_CONTAINER;
    if (cgroup_says_container())
        return ENV_CONTAINER;
    return ENV_BARE_METAL;
}

const char *env_name(enum env_kind k)
{
    return k == ENV_CONTAINER ? "CONTAINER" : "BARE_METAL";
}
