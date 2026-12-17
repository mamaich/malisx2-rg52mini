/* Linked into the instrumented (profile generating) malisx2 only: azahar-nano ends with _exit,
 * so the profile runtime would never write at exit. Every 5 s the counters so far go to
 * /data/local/tmp/mx2pgo/mx2-<pid>.profraw (the last write has the whole run). */
#include <pthread.h>
#include <unistd.h>

int __llvm_profile_write_file(void);
void __llvm_profile_set_filename(const char *name);

static void *dump_loop(void *arg)
{
   (void)arg;
   for (;;) {
      sleep(5);
      __llvm_profile_write_file();
   }
   return NULL;
}

__attribute__((constructor)) static void dump_start(void)
{
   pthread_t t;
   __llvm_profile_set_filename("/data/local/tmp/mx2pgo/mx2-%p.profraw");
   if (pthread_create(&t, NULL, dump_loop, NULL) == 0)
      pthread_detach(t);
}
