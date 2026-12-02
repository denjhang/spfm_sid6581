/****************************************************************************
 * apps/examples/elf/tests/runelf/runelf.c
 *
 * Spawn a file app and report the errno if it fails.
 *
 * NSH's own file-app path swallows the load error: nsh_fileapp() returns
 * ERROR without printing anything for anything other than EACCES, so
 * nsh_execute() falls through to the NSH command table and the user sees
 * only "nsh: <path>: command not found".  That message says nothing about
 * whether the file is missing, the format was rejected, or the loader ran
 * out of memory.  This app prints the actual value.
 *
 * Usage:  runelf <path> [args...]
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

extern char **environ;

int main(int argc, FAR char *argv[])
{
  posix_spawnattr_t attr;
  pid_t pid;
  int ret;
  int rc = 0;

  if (argc < 2)
    {
      printf("usage: runelf <path> [args...]\n");
      return 2;
    }

  ret = posix_spawnattr_init(&attr);
  if (ret != 0)
    {
      printf("runelf: posix_spawnattr_init failed: %d\n", ret);
      return 1;
    }

#ifdef CONFIG_ELF_STACKSIZE
  posix_spawnattr_setstacksize(&attr, CONFIG_ELF_STACKSIZE);
#endif

  ret = posix_spawnp(&pid, argv[1], NULL, &attr, &argv[1], environ);

  printf("runelf: posix_spawnp(%s) -> %d (%s), pid=%d\n",
         argv[1], ret, ret == 0 ? "OK" : strerror(ret), (int)pid);

  if (ret != 0)
    {
      posix_spawnattr_destroy(&attr);
      return ret;
    }

  ret = waitpid(pid, &rc, 0);
  printf("runelf: waitpid -> %d rc=0x%04x\n", ret, rc);

  posix_spawnattr_destroy(&attr);
  return WIFEXITED(rc) ? WEXITSTATUS(rc) : 1;
}
