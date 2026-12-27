/* Small kernel module: tells the game where it crashed. */
#include <pspkernel.h>
#include <pspexception.h>
#include <pspsdk.h>
PSP_MODULE_INFO("fh_crash", 0x1000, 1, 0);
PSP_NO_CREATE_MAIN_THREAD();
unsigned crash_regs, crash_user;
extern void crash_entry(void);
int module_start(SceSize args, void *argp)
{
    if (args < 8)
        return 1;
    crash_regs = ((unsigned *)argp)[0];
    crash_user = ((unsigned *)argp)[1];
    sceKernelDcacheWritebackAll();
    return sceKernelRegisterDefaultExceptionHandler(
               (void *)((unsigned)crash_entry | 0x80000000u)) < 0;
}
int module_stop(SceSize args, void *argp) { (void)args; (void)argp; return 1; }
