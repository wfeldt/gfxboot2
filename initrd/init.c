#include <stdio.h>
#include <stdlib.h>
#include <sys/mount.h>

int main()
{
  fprintf(stderr, "\n***  init started  ***\n\n");

  mount("proc", "/proc", "proc", 0, 0);

  char *line = NULL;
  size_t line_len = 0;
  ssize_t len = 0;

  FILE *f = fopen("/proc/cmdline", "r");

  if(f) {
    len = getline(&line, &line_len, f);
    fclose(f);
  }

  umount("/proc");

  if(len > 0 && line[len - 1] == '\n') line[--len] = 0;

  fprintf(stderr, "kernel cmdline: >%s<\n", line);

  free(line);

  getchar();

  return 0;
}
